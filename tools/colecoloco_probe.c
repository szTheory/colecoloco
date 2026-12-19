/*
 * ColecoLoco headless cold-boot probe.
 *
 * Boots the normal firmware route with a caller-supplied 8 KiB BIOS and a flat
 * or MegaCart cartridge (chosen by size alone), advances one field at a time, and reports the first refused field
 * or a no-refusal result. It prints only sizes, modes, frames and ticks; it
 * never prints a caller-supplied path, cartridge name, byte or hash.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#endif

#include "colecoloco.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(_WIN32)
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#endif

enum {
    FIELD_TICKS = 59736,
    DEFAULT_FRAMES = 900,
    CONTRACT_FRAMES = 60,
    MAX_FRAMES = 100000,
    MAX_SCAN_FRAMES = 3000,
    MAX_SCAN_ENTRIES = 4096,
    MAX_SCAN_CARTRIDGES = 256,
    PROBE_TRIAL_COUNT = 3,
    EXIT_BIOS_UNAVAILABLE = 3
};

/* Fixed bound for one captured in-process scan report. */
#define CONTRACT_SCAN_BUFFER 8192

/* Failure stage of one machine run. */
enum {
    STAGE_NONE = 0,
    STAGE_MEMORY,
    STAGE_CREATE,
    STAGE_LOAD,
    STAGE_ADVANCE,
    STAGE_STATUS,
    STAGE_FRAME,
    STAGE_INPUT,
    STAGE_AUDIO
};

typedef struct probe_result {
    int refused;
    unsigned frames_run;
    size_t cart_bytes;
    uint64_t frame;
    uint64_t tick;
    uint32_t mode;
    uint32_t reason;
    int have_first_non_black;
    int have_first_change;
    uint64_t first_non_black_frame;
    uint64_t first_change_frame;
    int final_drawn;
    int stage;
    int status;
} probe_result;

/* Audio evidence for one machine run: total samples, non-zero samples and the
 * first 1-based field that produced a non-zero sample. */
typedef struct probe_audio {
    uint64_t total;
    uint64_t nonzero;
    int have_first;
    uint64_t first_field;
} probe_audio;

/* One held-input trial: its audio evidence and its picture differences from the
 * control at the same field. */
typedef struct scan_trial {
    probe_audio audio;
    unsigned changed;
    int have_first_change;
    uint64_t first_change_frame;
    unsigned cart_changed;
    int cart_have_first_change;
    uint64_t cart_first_change_frame;
} scan_trial;

/* The no-input control plus the fire, keypad1 and keypad2 trials. */
typedef struct scan_trials {
    probe_audio control;
    scan_trial trial[PROBE_TRIAL_COUNT];
} scan_trials;

#if !defined(_WIN32)
/* One closed report input token and the controller state it applies. The
 * folder scan that uses it is POSIX-only; the Windows stub has no trials. */
typedef struct probe_trial {
    const char *name;
    uint8_t fire_buttons;
    uint16_t keypad_keys;
} probe_trial;

static const probe_trial PROBE_TRIALS[PROBE_TRIAL_COUNT] = {
    {"fire", CV_FIRE_LEFT, 0},
    {"keypad1", 0, CV_KEYPAD_1},
    {"keypad2", 0, CV_KEYPAD_2}
};
#endif

/* Optional evidence capture for one run. A NULL pointer disables that capture;
 * passing NULL for the whole options pointer preserves pair-mode behavior. */
typedef struct probe_run_options {
    const cv_controller_inputs *trial_input;
    unsigned press_after;
    probe_audio *audio;
    uint64_t *record_hashes;
    const uint64_t *control_hashes;
    unsigned *changed;
    int *have_first_change;
    uint64_t *first_change_frame;
    int *press_mismatch;
    uint8_t *record_audio;
    const uint64_t *baseline_hashes;
    unsigned handoff_field;
    unsigned *cart_changed;
    int *cart_have_first_change;
    uint64_t *cart_first_change_frame;
} probe_run_options;

static const char *video_mode_name(uint32_t mode) {
    switch (mode) {
        case CV_VIDEO_MODE_GRAPHICS_I: return "GraphicsI";
        case CV_VIDEO_MODE_GRAPHICS_II: return "GraphicsII";
        case CV_VIDEO_MODE_MULTICOLOR: return "Multicolor";
        case CV_VIDEO_MODE_TEXT: return "Text";
        case CV_VIDEO_MODE_ILLEGAL: return "IllegalMode";
        default: return "Unknown";
    }
}

static const char *video_refusal_name(uint32_t reason) {
    switch (reason) {
        case CV_VIDEO_REFUSAL_NONE: return "None";
        case CV_VIDEO_REFUSAL_TEXT: return "Text";
        case CV_VIDEO_REFUSAL_MULTICOLOR: return "Multicolor";
        case CV_VIDEO_REFUSAL_EXTERNAL_VIDEO: return "ExternalVideo";
        case CV_VIDEO_REFUSAL_ILLEGAL_MODE: return "IllegalMode";
        default: return "Unknown";
    }
}

static int megacart_cartridge_size(size_t size) {
    return size == (size_t)CV_MEGACART_SIZE_64K_BYTES ||
           size == (size_t)CV_MEGACART_SIZE_128K_BYTES ||
           size == (size_t)CV_MEGACART_SIZE_256K_BYTES ||
           size == (size_t)CV_MEGACART_SIZE_512K_BYTES ||
           size == (size_t)CV_MEGACART_SIZE_1024K_BYTES;
}

static int admitted_cartridge_size(size_t size) {
    return megacart_cartridge_size(size) ||
           (size >= 1u && size <= (size_t)CV_CARTRIDGE_SIZE_BYTES);
}

/* Palette index 0 is never drawn and index 1 is black, so only a larger index
 * is a drawn pixel. */
static int pixel_is_drawn(uint8_t index) {
    return index > 1u;
}

static int frame_has_drawn_pixel(const uint8_t *pixels, size_t size) {
    size_t index;

    for (index = 0; index < size; ++index) {
        if (pixel_is_drawn(pixels[index])) return 1;
    }
    return 0;
}

static int read_exact_file(const char *path, size_t expected, uint8_t **out) {
    FILE *file;
    long size;
    uint8_t *bytes;
    size_t count;
    int trailing;

    *out = NULL;
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size < 0 || (size_t)size != expected) {
        fclose(file);
        return 0;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0;
    }
    bytes = (uint8_t *)malloc(expected);
    if (bytes == NULL) {
        fclose(file);
        return 0;
    }
    count = fread(bytes, 1, expected, file);
    trailing = fgetc(file);
    if (count != expected || trailing != EOF || ferror(file) != 0) {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);
    *out = bytes;
    return 1;
}

static int read_admitted_cartridge(const char *path, uint8_t **out, size_t *out_size) {
    FILE *file;
    long size;
    uint8_t *bytes;
    size_t count;

    *out = NULL;
    *out_size = 0;
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size < 0 || !admitted_cartridge_size((size_t)size)) {
        fclose(file);
        return 0;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0;
    }
    bytes = (uint8_t *)malloc((size_t)size);
    if (bytes == NULL) {
        fclose(file);
        return 0;
    }
    count = fread(bytes, 1, (size_t)size, file);
    if (count != (size_t)size || ferror(file) != 0) {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);
    *out = bytes;
    *out_size = (size_t)size;
    return 1;
}

static uint64_t hash_pixels(const uint8_t *pixels, size_t size) {
    uint64_t hash = UINT64_C(1469598103934665603);
    size_t index;

    for (index = 0; index < size; ++index) {
        hash ^= (uint64_t)pixels[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static int join_path(const char *directory, const char *name, char *out, size_t capacity) {
    int written = snprintf(out, capacity, "%s/%s", directory, name);
    return written >= 0 && (size_t)written < capacity;
}

static void neutral_inputs(cv_controller_inputs *inputs) {
    unsigned int port;

    for (port = 0; port < 2; ++port) {
        inputs->ports[port].directions = 0;
        inputs->ports[port].fire_buttons = 0;
        inputs->ports[port].keypad_keys = 0;
    }
}

#if !defined(_WIN32)
static void build_trial_inputs(cv_controller_inputs *inputs, const probe_trial *trial) {
    neutral_inputs(inputs);
    inputs->ports[0].fire_buttons = trial->fire_buttons;
    inputs->ports[0].keypad_keys = trial->keypad_keys;
}
#endif

/* Copy the latest accepted advance's PCM block and count its samples. Any
 * non-OK status is a failure: AUDIO_NOT_READY after an accepted advance is an
 * error, never silence. When present is non-NULL it records whether this field
 * produced any non-zero sample. */
static int capture_audio(cv_machine *machine, unsigned field_number, probe_audio *audio,
                         uint8_t *present) {
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info info;
    uint32_t index;
    uint64_t nonzero_this_field = 0;

    if (cv_machine_copy_audio_block(machine, samples,
                                    (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &info) != CV_STATUS_OK) {
        return 0;
    }
    audio->total += info.sample_count;
    for (index = 0; index < info.sample_count; ++index) {
        if (samples[index] != 0) ++nonzero_this_field;
    }
    audio->nonzero += nonzero_this_field;
    if (present != NULL) *present = nonzero_this_field != 0 ? 1u : 0u;
    if (nonzero_this_field != 0 && !audio->have_first) {
        audio->have_first = 1;
        audio->first_field = field_number;
    }
    return 1;
}

/* Run one cold boot on already-read buffers. Returns 0 on success (a refusal or
 * a no-refusal result is still success), -1 on a machine error with out->stage
 * and out->status set. Prints nothing. track_frames records the first drawn
 * field and whether the final field drew anything. When options is non-NULL,
 * optional input, audio and picture-comparison evidence is captured; NULL
 * reproduces the pair-mode bytes exactly. */
static int run_machine(const uint8_t *bios, const uint8_t *cartridge, size_t cart_size,
                       unsigned frames, int timing, int track_frames, probe_result *out,
                       const probe_run_options *options) {
    uint8_t *pixels = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    unsigned field;
    int result = -1;
    uint64_t previous_hash = 0;
    int have_previous = 0;
    unsigned stable_run = 0;

    memset(out, 0, sizeof(*out));
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){bios, (size_t)CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        out->stage = STAGE_CREATE;
        out->status = (int)status;
        goto cleanup;
    }
    /* The host picks the loader by size; the core does not detect the board. */
    status = megacart_cartridge_size(cart_size)
                 ? cv_machine_load_megacart(machine, (cv_byte_span){cartridge, cart_size})
                 : cv_machine_load_flat_cartridge(machine, (cv_byte_span){cartridge, cart_size});
    if (status != CV_STATUS_OK) {
        out->stage = STAGE_LOAD;
        out->status = (int)status;
        goto cleanup;
    }
    out->cart_bytes = cart_size;
    if (options != NULL) {
        cv_controller_inputs neutral;

        neutral_inputs(&neutral);
        status = cv_machine_set_controller_inputs(machine, &neutral);
        if (status != CV_STATUS_OK) {
            out->stage = STAGE_INPUT;
            out->status = (int)status;
            goto cleanup;
        }
    }

    if (options != NULL || timing || track_frames) {
        pixels = (uint8_t *)malloc((size_t)CV_VIDEO_PIXEL_BYTES);
        if (pixels == NULL) {
            out->stage = STAGE_MEMORY;
            goto cleanup;
        }
    }

    for (field = 0; field < frames; ++field) {
        cv_advance_result advance;
        cv_video_status_info info;
        int last = (field + 1u == frames);

        if (options != NULL && options->trial_input != NULL &&
            field == options->press_after) {
            status = cv_machine_set_controller_inputs(machine, options->trial_input);
            if (status != CV_STATUS_OK) {
                out->stage = STAGE_INPUT;
                out->status = (int)status;
                goto cleanup;
            }
        }
        status = cv_machine_advance(machine, (uint64_t)FIELD_TICKS, &advance);
        if (status != CV_STATUS_OK) {
            out->stage = STAGE_ADVANCE;
            out->status = (int)status;
            goto cleanup;
        }
        out->frames_run = field + 1u;
        if (options != NULL && options->audio != NULL &&
            !capture_audio(machine, field + 1u, options->audio,
                           options->record_audio != NULL
                               ? &options->record_audio[field]
                               : NULL)) {
            out->stage = STAGE_AUDIO;
            goto cleanup;
        }
        status = cv_machine_get_video_status(machine, &info);
        if (status != CV_STATUS_OK) {
            out->stage = STAGE_STATUS;
            out->status = (int)status;
            goto cleanup;
        }
        out->mode = info.latched_mode;
        if (info.supported == 0) {
            out->refused = 1;
            out->frame = info.frame_number;
            out->tick = info.completed_at_tick;
            out->reason = info.refusal_reason;
            break;
        }
        if (options != NULL ||
            timing || (track_frames && (!out->have_first_non_black || last))) {
            cv_video_frame_info frame_info;
            uint64_t hash = 0;
            int drawn;

            status = cv_machine_copy_video_frame(machine, pixels,
                                                 (size_t)CV_VIDEO_PIXEL_BYTES, &frame_info);
            if (status != CV_STATUS_OK) {
                out->stage = STAGE_FRAME;
                out->status = (int)status;
                goto cleanup;
            }
            drawn = frame_has_drawn_pixel(pixels, (size_t)CV_VIDEO_PIXEL_BYTES);
            if (last) out->final_drawn = drawn;
            if (!timing) {
                if (drawn && !out->have_first_non_black) {
                    out->have_first_non_black = 1;
                    out->first_non_black_frame = frame_info.frame_number;
                }
                if (options == NULL) continue;
                hash = hash_pixels(pixels, (size_t)CV_VIDEO_PIXEL_BYTES);
                if (options->record_hashes != NULL) {
                    options->record_hashes[field] = hash;
                } else {
                    if (options->control_hashes != NULL) {
                        if (hash != options->control_hashes[field]) {
                            if (field < options->press_after) {
                                if (options->press_mismatch != NULL)
                                    *options->press_mismatch = 1;
                            } else {
                                if (options->changed != NULL) ++*options->changed;
                                if (options->have_first_change != NULL &&
                                    !*options->have_first_change) {
                                    *options->have_first_change = 1;
                                    if (options->first_change_frame != NULL)
                                        *options->first_change_frame = frame_info.frame_number;
                                }
                            }
                        }
                    }
                    /* Cartridge-attributable picture change: pressed versus
                     * the BIOS-only baseline, at or after both the press point
                     * and one field before the handoff. A cartridge with no
                     * handoff never records it. */
                    if (options->baseline_hashes != NULL &&
                        options->handoff_field > 0 &&
                        field >= options->press_after &&
                        field >= options->handoff_field - 1u &&
                        hash != options->baseline_hashes[field]) {
                        if (options->cart_changed != NULL) ++*options->cart_changed;
                        if (options->cart_have_first_change != NULL &&
                            !*options->cart_have_first_change) {
                            *options->cart_have_first_change = 1;
                            if (options->cart_first_change_frame != NULL)
                                *options->cart_first_change_frame = frame_info.frame_number;
                        }
                    }
                }
                continue;
            }
            hash = hash_pixels(pixels, (size_t)CV_VIDEO_PIXEL_BYTES);
            if (!out->have_first_non_black) {
                if (drawn) {
                    out->have_first_non_black = 1;
                    out->first_non_black_frame = frame_info.frame_number;
                    stable_run = 0;
                }
            } else if (!out->have_first_change) {
                if (have_previous && hash == previous_hash) {
                    ++stable_run;
                } else if (have_previous && hash != previous_hash && stable_run >= 1) {
                    out->have_first_change = 1;
                    out->first_change_frame = frame_info.frame_number;
                }
            }
            previous_hash = hash;
            have_previous = 1;
        }
    }
    result = 0;
cleanup:
    free(pixels);
    cv_machine_destroy(machine);
    return result;
}

/* Run one BIOS + cartridge cold boot from two files. Returns 0 on success,
 * non-zero on an input or machine error. Error messages never include the
 * caller's path. */
static int probe_run(const char *bios_path, const char *cart_path, unsigned frames,
                     int timing, probe_result *out) {
    uint8_t *bios = NULL;
    uint8_t *cartridge = NULL;
    size_t cart_size = 0;
    int result = -1;

    memset(out, 0, sizeof(*out));
    if (!read_exact_file(bios_path, (size_t)CV_FIRMWARE_SIZE_BYTES, &bios)) {
        fprintf(stderr, "probe: BIOS must be exactly %d bytes\n",
                (int)CV_FIRMWARE_SIZE_BYTES);
        goto cleanup;
    }
    if (!read_admitted_cartridge(cart_path, &cartridge, &cart_size)) {
        fprintf(stderr, "probe: cartridge must be 1 to 32768 bytes, or 65536, "
                        "131072, 262144, 524288 or 1048576 bytes\n");
        goto cleanup;
    }
    if (run_machine(bios, cartridge, cart_size, frames, timing, 0, out, NULL) != 0) {
        switch (out->stage) {
            case STAGE_CREATE:
                fprintf(stderr, "probe: machine creation failed (%d)\n", out->status);
                break;
            case STAGE_LOAD:
                fprintf(stderr, "probe: cartridge refused (%d)\n", out->status);
                break;
            case STAGE_MEMORY:
                fprintf(stderr, "probe: no memory for a frame buffer\n");
                break;
            case STAGE_STATUS:
                fprintf(stderr, "probe: video status unavailable (%d)\n", out->status);
                break;
            case STAGE_FRAME:
                fprintf(stderr, "probe: frame copy failed (%d)\n", out->status);
                break;
            default:
                fprintf(stderr, "probe: advance failed (%d)\n", out->status);
                break;
        }
        goto cleanup;
    }
    result = 0;
cleanup:
    free(cartridge);
    free(bios);
    return result;
}

static void print_result(const probe_result *result, int json, int timing) {
    if (json) {
        printf("{\"event\":\"%s\"", result->refused ? "refusal" : "no-refusal");
        if (result->refused) {
            printf(",\"frame\":%llu,\"tick\":%llu,\"mode\":\"%s\",\"reason\":\"%s\"",
                   (unsigned long long)result->frame,
                   (unsigned long long)result->tick,
                   video_mode_name(result->mode),
                   video_refusal_name(result->reason));
        } else {
            printf(",\"frames\":%u", result->frames_run);
        }
        printf(",\"cart_bytes\":%zu", result->cart_bytes);
        if (timing) {
            if (result->have_first_non_black)
                printf(",\"first_non_black\":%llu",
                       (unsigned long long)result->first_non_black_frame);
            else
                printf(",\"first_non_black\":null");
            if (result->have_first_change)
                printf(",\"first_change\":%llu",
                       (unsigned long long)result->first_change_frame);
            else
                printf(",\"first_change\":null");
        }
        printf("}\n");
        return;
    }
    if (timing) {
        if (result->have_first_non_black)
            printf("event=first-non-black frame=%llu\n",
                   (unsigned long long)result->first_non_black_frame);
        if (result->have_first_change)
            printf("event=first-change frame=%llu\n",
                   (unsigned long long)result->first_change_frame);
    }
    if (result->refused) {
        printf("event=refusal frame=%llu tick=%llu mode=%s reason=%s cart_bytes=%zu\n",
               (unsigned long long)result->frame,
               (unsigned long long)result->tick,
               video_mode_name(result->mode),
               video_refusal_name(result->reason),
               result->cart_bytes);
    } else {
        printf("event=no-refusal frames=%u cart_bytes=%zu\n",
               result->frames_run, result->cart_bytes);
    }
}

static int run_scan(const char *folder, const char *bios_path, unsigned frames,
                    unsigned press_after, int no_input, int auto_press);

#if !defined(_WIN32)
/* Capture one in-process scan report without letting it reach stdout. Returns the
 * run's exit code, or -1 when the capture could not be set up. */
static int capture_scan(const char *folder, const char *bios_path, unsigned frames,
                        unsigned press_after, int no_input, int auto_press,
                        char *buffer, size_t capacity) {
    FILE *temp;
    int saved;
    int code;
    size_t got;

    fflush(stdout);
    saved = dup(fileno(stdout));
    if (saved < 0) return -1;
    temp = tmpfile();
    if (temp == NULL) {
        close(saved);
        return -1;
    }
    if (dup2(fileno(temp), fileno(stdout)) < 0) {
        close(saved);
        fclose(temp);
        return -1;
    }
    code = run_scan(folder, bios_path, frames, press_after, no_input, auto_press);
    fflush(stdout);
    if (dup2(saved, fileno(stdout)) < 0) {
        close(saved);
        fclose(temp);
        return -1;
    }
    close(saved);
    rewind(temp);
    got = fread(buffer, 1, capacity - 1u, temp);
    buffer[got] = '\0';
    fclose(temp);
    return code;
}
#endif

/* Self-test used by the CTest probe.contract: run the synthetic external-video refusal
 * and the supported BIOS-like model against the generated fixture directory. */
static int run_contract(const char *directory) {
    char bios_path[4096];
    char cart_path[4096];
    probe_result result;
    int failures = 0;

    if (!join_path(directory, "bios-like-cart.bin", cart_path, sizeof(cart_path)) ||
        !join_path(directory, "bios-like-refused-firmware.bin", bios_path, sizeof(bios_path))) {
        fprintf(stderr, "probe contract: fixture path exceeds the fixed bound\n");
        return 2;
    }
    if (probe_run(bios_path, cart_path, (unsigned)CONTRACT_FRAMES, 0, &result) != 0) {
        fprintf(stderr, "probe contract: the external-video refusal case could not run\n");
        return 2;
    }
    if (!result.refused || result.mode != CV_VIDEO_MODE_GRAPHICS_I ||
        result.reason != CV_VIDEO_REFUSAL_EXTERNAL_VIDEO || result.frame != 1 ||
        result.tick != (uint64_t)FIELD_TICKS) {
        fprintf(stderr, "probe contract: the external-video refusal case did not refuse as ExternalVideo\n");
        ++failures;
    } else {
        print_result(&result, 0, 0);
    }

    if (!join_path(directory, "bios-like-firmware.bin", bios_path, sizeof(bios_path))) {
        fprintf(stderr, "probe contract: fixture path exceeds the fixed bound\n");
        return 2;
    }
    if (probe_run(bios_path, cart_path, (unsigned)CONTRACT_FRAMES, 0, &result) != 0) {
        fprintf(stderr, "probe contract: the supported case could not run\n");
        return 2;
    }
    if (result.refused || result.frames_run != (unsigned)CONTRACT_FRAMES) {
        fprintf(stderr, "probe contract: the supported case refused unexpectedly\n");
        ++failures;
    } else {
        print_result(&result, 0, 0);
    }

#if !defined(_WIN32)
    {
        static const char expected_scan_a[] =
            "probe dir-scan frames=8 core_version=0.8.0 behavior_revision=5 press_after=3\n"
            "bios status=found source=explicit\n"
            "baseline frames=8 drawn=1 nonzero=0 first_nonzero=none\n"
            "row ordinal=1 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=0 control_first=none fire_total=6408 fire_nonzero=0 fire_first=none keypad1_total=6408 keypad1_nonzero=0 keypad1_first=none keypad2_total=6408 keypad2_nonzero=0 keypad2_first=none\n"
            "window handoff=1 press_after=3 status=after-handoff\n"
            "press ordinal=1 input=fire changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "press ordinal=1 input=keypad1 changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "press ordinal=1 input=keypad2 changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "row ordinal=2 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=6392 control_first=1 fire_total=6408 fire_nonzero=6392 fire_first=1 keypad1_total=6408 keypad1_nonzero=6392 keypad1_first=1 keypad2_total=6408 keypad2_nonzero=6392 keypad2_first=1\n"
            "window handoff=1 press_after=3 status=after-handoff\n"
            "press ordinal=2 input=fire changed=4 first_changed=5 cart_changed=5 cart_first=4\n"
            "press ordinal=2 input=keypad1 changed=4 first_changed=5 cart_changed=5 cart_first=4\n"
            "press ordinal=2 input=keypad2 changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "row ordinal=3 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=0 control_first=none fire_total=6408 fire_nonzero=0 fire_first=none keypad1_total=6408 keypad1_nonzero=0 keypad1_first=none keypad2_total=6408 keypad2_nonzero=0 keypad2_first=none\n"
            "window handoff=1 press_after=3 status=after-handoff\n"
            "press ordinal=3 input=fire changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "press ordinal=3 input=keypad1 changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "press ordinal=3 input=keypad2 changed=0 first_changed=none cart_changed=5 cart_first=4\n"
            "summary entries=3 carts=3 run=3 ok=3 refused=0 black=0 error=0 skipped_size=0 skipped_other=0 not_run=0 nonsilent=1 responded=2 trials=9\n";
        static const char expected_scan_b[] =
            "probe dir-scan frames=8 core_version=0.8.0 behavior_revision=5 press_after=none\n"
            "bios status=found source=explicit\n"
            "baseline frames=8 drawn=1 nonzero=0 first_nonzero=none\n"
            "row ordinal=1 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=0 control_first=none\n"
            "row ordinal=2 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=6392 control_first=1\n"
            "row ordinal=3 size=32K result=ok frames=8 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=6408 control_nonzero=0 control_first=none\n"
            "summary entries=3 carts=3 run=3 ok=3 refused=0 black=0 error=0 skipped_size=0 skipped_other=0 not_run=0 nonsilent=1 responded=0 trials=0\n";
        static const char expected_scan_c[] =
            "probe dir-scan frames=2 core_version=0.8.0 behavior_revision=5 press_after=1\n"
            "bios status=found source=explicit\n"
            "baseline frames=2 drawn=1 nonzero=0 first_nonzero=none\n"
            "row ordinal=1 size=32K result=ok frames=2 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=1602 control_nonzero=0 control_first=none fire_total=1602 fire_nonzero=0 fire_first=none keypad1_total=1602 keypad1_nonzero=0 keypad1_first=none keypad2_total=1602 keypad2_nonzero=0 keypad2_first=none\n"
            "window handoff=1 press_after=1 status=after-handoff\n"
            "press ordinal=1 input=fire changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=1 input=keypad1 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=1 input=keypad2 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "row ordinal=2 size=32K result=ok frames=2 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=1602 control_nonzero=1589 control_first=1 fire_total=1602 fire_nonzero=1589 fire_first=1 keypad1_total=1602 keypad1_nonzero=1589 keypad1_first=1 keypad2_total=1602 keypad2_nonzero=1589 keypad2_first=1\n"
            "window handoff=1 press_after=1 status=after-handoff\n"
            "press ordinal=2 input=fire changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=2 input=keypad1 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=2 input=keypad2 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "row ordinal=3 size=32K result=ok frames=2 mode=GraphicsI first_drawn=1 reason=none\n"
            "audio control_total=1602 control_nonzero=0 control_first=none fire_total=1602 fire_nonzero=0 fire_first=none keypad1_total=1602 keypad1_nonzero=0 keypad1_first=none keypad2_total=1602 keypad2_nonzero=0 keypad2_first=none\n"
            "window handoff=1 press_after=1 status=after-handoff\n"
            "press ordinal=3 input=fire changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=3 input=keypad1 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "press ordinal=3 input=keypad2 changed=0 first_changed=none cart_changed=1 cart_first=2\n"
            "summary entries=3 carts=3 run=3 ok=3 refused=0 black=0 error=0 skipped_size=0 skipped_other=0 not_run=0 nonsilent=1 responded=0 trials=9\n";
        char scan_path[4096];
        char captured[CONTRACT_SCAN_BUFFER];
        struct stat info;

        if (!join_path(directory, "probe-scan", scan_path, sizeof(scan_path))) {
            fprintf(stderr, "probe contract: fixture path exceeds the fixed bound\n");
            ++failures;
        } else if (stat(scan_path, &info) == 0 && S_ISDIR(info.st_mode)) {
            int code = capture_scan(scan_path, bios_path, 8, 3, 0, 0,
                                    captured, sizeof(captured));
            if (code < 0) return 2;
            if (code != 0 || strcmp(captured, expected_scan_a) != 0) {
                fprintf(stderr, "probe contract: the scan check 8/3 did not match\n");
                ++failures;
            }
            code = capture_scan(scan_path, bios_path, 8, 0, 1, 0,
                                captured, sizeof(captured));
            if (code < 0) return 2;
            if (code != 0 || strcmp(captured, expected_scan_b) != 0) {
                fprintf(stderr, "probe contract: the scan check no-input did not match\n");
                ++failures;
            }
            code = capture_scan(scan_path, bios_path, 2, 1, 0, 0,
                                captured, sizeof(captured));
            if (code < 0) return 2;
            if (code != 0 || strcmp(captured, expected_scan_c) != 0) {
                fprintf(stderr, "probe contract: the scan check 2-field did not match\n");
                ++failures;
            }
        }
    }
#endif

    if (failures != 0) {
        printf("contract=failed\n");
        return 1;
    }
    printf("contract=passed\n");
    return 0;
}

#if defined(_WIN32)

static int run_scan(const char *folder, const char *bios_path, unsigned frames,
                    unsigned press_after, int no_input, int auto_press) {
    (void)folder;
    (void)bios_path;
    (void)frames;
    (void)press_after;
    (void)no_input;
    (void)auto_press;
    fprintf(stderr, "probe: --dir needs a POSIX system\n");
    return 2;
}

#else

/* Original one-byte HALT image: the smallest admitted flat cartridge. Run
 * alone under the scan's BIOS, it is the input-free baseline that leaves the
 * BIOS title screen in place. */
static const uint8_t BASELINE_HALT_CART[1] = {0x76};

/* Run the BIOS-only baseline with the same BIOS and frame budget as the scan.
 * It records one picture digest and one audio-presence byte per field so a
 * cartridge run can be compared against it. */
static int run_baseline(const uint8_t *bios, unsigned frames, uint64_t *hashes,
                        uint8_t *audio_presence, probe_audio *audio, probe_result *out) {
    probe_run_options options;

    options.trial_input = NULL;
    options.press_after = 0;
    options.audio = audio;
    options.record_hashes = hashes;
    options.control_hashes = NULL;
    options.changed = NULL;
    options.have_first_change = NULL;
    options.first_change_frame = NULL;
    options.press_mismatch = NULL;
    options.record_audio = audio_presence;
    options.baseline_hashes = NULL;
    options.handoff_field = 0;
    options.cart_changed = NULL;
    options.cart_have_first_change = NULL;
    options.cart_first_change_frame = NULL;
    return run_machine(bios, BASELINE_HALT_CART, sizeof(BASELINE_HALT_CART),
                       frames, 0, 1, out, &options);
}

/* First 1-based guest field where the input-free control run differs from the
 * input-free baseline in picture or audio presence; 0 means it never did. */
static unsigned find_handoff(const uint64_t *control_hashes, const uint8_t *control_audio,
                             const uint64_t *baseline_hashes, const uint8_t *baseline_audio,
                             unsigned frames) {
    unsigned field;

    for (field = 0; field < frames; ++field) {
        if (control_hashes[field] != baseline_hashes[field] ||
            control_audio[field] != baseline_audio[field])
            return field + 1u;
    }
    return 0;
}

/* Auto press point: handoff + 2 when it fits the budget, else no window. */
static int resolve_auto_press(unsigned handoff, unsigned frames, unsigned *press_after) {
    if (handoff == 0 || handoff + 2u >= frames) return 0;
    *press_after = handoff + 2u;
    return 1;
}

static void print_scan_baseline(const probe_result *result, const probe_audio *audio) {
    printf("baseline frames=%u drawn=", result->frames_run);
    if (result->have_first_non_black)
        printf("%llu", (unsigned long long)result->first_non_black_frame);
    else
        printf("none");
    printf(" nonzero=%llu first_nonzero=", (unsigned long long)audio->nonzero);
    if (audio->have_first)
        printf("%llu", (unsigned long long)audio->first_field);
    else
        printf("none");
    printf("\n");
    fflush(stdout);
}

/* Folder scan. Entry names are used only to open the entry and are never
 * printed: a report row carries an ordinal and a size class, nothing else. */

enum { KIND_OTHER = 0, KIND_SIZE, KIND_CANDIDATE };

#define SCAN_STAT_FLAGS AT_SYMLINK_NOFOLLOW

typedef struct scan_entry {
    char *name;
    int kind;
    size_t size;
    dev_t dev;
    ino_t ino;
    int is_cart;
} scan_entry;

typedef struct scan_row {
    unsigned ordinal;
    unsigned size_kib;
    const char *result;
    unsigned frames;
    const char *mode;
    int have_first_drawn;
    uint64_t first_drawn;
    const char *reason;
    const char *stage;
} scan_row;

typedef struct scan_counts {
    unsigned entries, carts, run, ok, refused, black, error;
    unsigned skipped_size, skipped_other, not_run;
    unsigned nonsilent, responded, trials;
} scan_counts;

static int compare_entries(const void *left, const void *right) {
    const scan_entry *a = (const scan_entry *)left;
    const scan_entry *b = (const scan_entry *)right;
    return strcmp(a->name, b->name);
}

static void print_scan_row(const scan_row *row) {
    if (strcmp(row->result, "error") == 0) {
        printf("row ordinal=%u size=%uK result=error stage=%s\n",
               row->ordinal, row->size_kib, row->stage);
    } else {
        printf("row ordinal=%u size=%uK result=%s frames=%u mode=%s first_drawn=",
               row->ordinal, row->size_kib, row->result, row->frames, row->mode);
        if (row->have_first_drawn)
            printf("%llu", (unsigned long long)row->first_drawn);
        else
            printf("none");
        printf(" reason=%s\n", row->reason);
    }
    fflush(stdout);
}

static void print_scan_audio(const scan_trials *trials, int include_trials) {
    unsigned trial;

    printf("audio control_total=%llu control_nonzero=%llu control_first=",
           (unsigned long long)trials->control.total,
           (unsigned long long)trials->control.nonzero);
    if (trials->control.have_first)
        printf("%llu", (unsigned long long)trials->control.first_field);
    else
        printf("none");
    if (include_trials) {
        for (trial = 0; trial < PROBE_TRIAL_COUNT; ++trial) {
            const probe_audio *audio = &trials->trial[trial].audio;

            printf(" %s_total=%llu %s_nonzero=%llu %s_first=",
                   PROBE_TRIALS[trial].name,
                   (unsigned long long)audio->total,
                   PROBE_TRIALS[trial].name,
                   (unsigned long long)audio->nonzero,
                   PROBE_TRIALS[trial].name);
            if (audio->have_first)
                printf("%llu", (unsigned long long)audio->first_field);
            else
                printf("none");
        }
    }
    printf("\n");
    fflush(stdout);
}

static void print_scan_press(unsigned ordinal, const char *input, unsigned changed,
                             int have_first, uint64_t first_change,
                             unsigned cart_changed, int cart_have_first,
                             uint64_t cart_first) {
    printf("press ordinal=%u input=%s changed=%u first_changed=", ordinal, input, changed);
    if (have_first)
        printf("%llu", (unsigned long long)first_change);
    else
        printf("none");
    printf(" cart_changed=%u cart_first=", cart_changed);
    if (cart_have_first)
        printf("%llu", (unsigned long long)cart_first);
    else
        printf("none");
    printf("\n");
    fflush(stdout);
}

static void print_scan_window(unsigned handoff, unsigned press_after, int have_window) {
    int after_handoff = have_window && handoff > 0 && press_after + 1u >= handoff;

    printf("window handoff=");
    if (handoff > 0)
        printf("%u", handoff);
    else
        printf("none");
    printf(" press_after=");
    if (have_window)
        printf("%u", press_after);
    else
        printf("none");
    printf(" status=%s\n", after_handoff ? "after-handoff" : "ended-before-handoff");
    fflush(stdout);
}

static void print_scan_summary(const scan_counts *counts) {
    printf("summary entries=%u carts=%u run=%u ok=%u refused=%u black=%u error=%u "
           "skipped_size=%u skipped_other=%u not_run=%u "
           "nonsilent=%u responded=%u trials=%u\n",
           counts->entries, counts->carts, counts->run, counts->ok, counts->refused,
           counts->black, counts->error, counts->skipped_size, counts->skipped_other,
           counts->not_run, counts->nonsilent, counts->responded, counts->trials);
    fflush(stdout);
}

/* Read exactly `expected` bytes of a regular file opened relative to the
 * folder descriptor, refusing links, special files and size drift. */
static int read_candidate(int dirfd, const char *name, size_t expected, uint8_t **out) {
    struct stat info;
    uint8_t *bytes;
    size_t total = 0;
    int fd;

    *out = NULL;
    fd = openat(dirfd, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return 0;
    if (fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        (size_t)info.st_size != expected) {
        close(fd);
        return 0;
    }
    bytes = (uint8_t *)malloc(expected + 1u);
    if (bytes == NULL) {
        close(fd);
        return 0;
    }
    while (total < expected + 1u) {
        ssize_t got = read(fd, bytes + total, expected + 1u - total);
        if (got < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (got == 0) break;
        total += (size_t)got;
    }
    close(fd);
    if (total != expected) {
        free(bytes);
        return 0;
    }
    *out = bytes;
    return 1;
}

static void free_entries(scan_entry *entries, size_t count) {
    size_t index;

    for (index = 0; index < count; ++index) free(entries[index].name);
    free(entries);
}

static int run_scan(const char *folder, const char *bios_path, unsigned frames,
                    unsigned press_after, int no_input, int auto_press) {
    int dirfd;
    int listfd;
    DIR *directory;
    struct dirent *item;
    scan_entry *entries = NULL;
    size_t count = 0;
    size_t index;
    size_t bios_candidates = 0;
    size_t bios_index = 0;
    uint8_t *bios = NULL;
    uint64_t *control_hashes = NULL;
    uint8_t *control_audio = NULL;
    uint64_t *baseline_hashes = NULL;
    uint8_t *baseline_audio = NULL;
    dev_t explicit_dev = 0;
    ino_t explicit_ino = 0;
    int have_explicit_id = 0;
    int baseline_trustworthy = 0;
    scan_counts counts;
    int exit_code = 0;

    memset(&counts, 0, sizeof(counts));
    dirfd = open(folder, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0) {
        fprintf(stderr, "probe: cannot open the folder\n");
        return 1;
    }
    if (bios_path != NULL) {
        struct stat info;

        if (!read_exact_file(bios_path, (size_t)CV_FIRMWARE_SIZE_BYTES, &bios)) {
            fprintf(stderr, "probe: BIOS must be exactly %d bytes\n",
                    (int)CV_FIRMWARE_SIZE_BYTES);
            close(dirfd);
            return 1;
        }
        if (stat(bios_path, &info) == 0) {
            explicit_dev = info.st_dev;
            explicit_ino = info.st_ino;
            have_explicit_id = 1;
        }
    }

    listfd = dup(dirfd);
    directory = listfd >= 0 ? fdopendir(listfd) : NULL;
    if (directory == NULL) {
        if (listfd >= 0) close(listfd);
        fprintf(stderr, "probe: cannot read the folder\n");
        free(bios);
        close(dirfd);
        return 1;
    }
    entries = (scan_entry *)calloc((size_t)MAX_SCAN_ENTRIES, sizeof(*entries));
    if (entries == NULL) {
        fprintf(stderr, "probe: no memory for the folder listing\n");
        closedir(directory);
        free(bios);
        close(dirfd);
        return 1;
    }
    errno = 0;
    while ((item = readdir(directory)) != NULL) {
        if (strcmp(item->d_name, ".") == 0 || strcmp(item->d_name, "..") == 0) continue;
        if (count >= (size_t)MAX_SCAN_ENTRIES) {
            fprintf(stderr, "probe: the folder has more than %d entries; name a smaller folder\n",
                    (int)MAX_SCAN_ENTRIES);
            closedir(directory);
            free_entries(entries, count);
            free(bios);
            close(dirfd);
            return 1;
        }
        entries[count].name = strdup(item->d_name);
        if (entries[count].name == NULL) {
            fprintf(stderr, "probe: no memory for the folder listing\n");
            closedir(directory);
            free_entries(entries, count);
            free(bios);
            close(dirfd);
            return 1;
        }
        ++count;
        errno = 0;
    }
    if (errno != 0) {
        fprintf(stderr, "probe: cannot read the folder\n");
        closedir(directory);
        free_entries(entries, count);
        free(bios);
        close(dirfd);
        return 1;
    }
    closedir(directory);
    qsort(entries, count, sizeof(*entries), compare_entries);

    for (index = 0; index < count; ++index) {
        struct stat info;
        scan_entry *entry = &entries[index];

        entry->kind = KIND_OTHER;
        /* Hidden metadata (.DS_Store, ._name) is never run; it keeps its ordinal. */
        if (entry->name[0] == '.' ||
            fstatat(dirfd, entry->name, &info, SCAN_STAT_FLAGS) != 0 || !S_ISREG(info.st_mode)) {
            ++counts.skipped_other;
            continue;
        }
        entry->size = info.st_size < 0 ? 0u : (size_t)info.st_size;
        entry->dev = info.st_dev;
        entry->ino = info.st_ino;
        if (info.st_size > 0 && (entry->size == (size_t)CV_FIRMWARE_SIZE_BYTES ||
                                 admitted_cartridge_size(entry->size))) {
            entry->kind = KIND_CANDIDATE;
            if (entry->size == (size_t)CV_FIRMWARE_SIZE_BYTES) {
                bios_index = index;
                ++bios_candidates;
            }
        } else {
            entry->kind = KIND_SIZE;
            ++counts.skipped_size;
        }
    }
    counts.entries = (unsigned)count;

    printf("probe dir-scan frames=%u core_version=%s behavior_revision=%u",
           frames, CV_VERSION_STRING, (unsigned int)CV_BEHAVIOR_REVISION);
    if (no_input)
        printf(" press_after=none\n");
    else if (auto_press)
        printf(" press_after=auto\n");
    else
        printf(" press_after=%u\n", press_after);
    fflush(stdout);
    if (bios == NULL) {
        if (bios_candidates == 1) {
            if (!read_candidate(dirfd, entries[bios_index].name, (size_t)CV_FIRMWARE_SIZE_BYTES,
                                &bios)) {
                printf("bios status=unreadable\n");
                exit_code = EXIT_BIOS_UNAVAILABLE;
            }
        } else if (bios_candidates == 0) {
            printf("bios status=missing\n");
            exit_code = EXIT_BIOS_UNAVAILABLE;
        } else {
            printf("bios status=ambiguous candidates=%u\n", (unsigned)bios_candidates);
            exit_code = EXIT_BIOS_UNAVAILABLE;
        }
    }
    for (index = 0; index < count; ++index) {
        scan_entry *entry = &entries[index];

        if (entry->kind != KIND_CANDIDATE) continue;
        if (bios_path != NULL) {
            entry->is_cart = !(have_explicit_id && entry->dev == explicit_dev &&
                               entry->ino == explicit_ino);
        } else if (entry->size == (size_t)CV_FIRMWARE_SIZE_BYTES) {
            entry->is_cart = 0;
        } else {
            entry->is_cart = 1;
        }
        if (entry->is_cart) ++counts.carts;
    }
    if (bios == NULL) {
        print_scan_summary(&counts);
        free_entries(entries, count);
        close(dirfd);
        return exit_code;
    }
    printf("bios status=found source=%s\n", bios_path == NULL ? "folder" : "explicit");
    fflush(stdout);

    /* The baseline depends only on the BIOS and the frame budget, so it runs
     * once per scan. A refused baseline still prints its frame count and
     * zero/none counts; the rows carry the refusal detail. Its fingerprints are
     * never trusted: a refusal leaves the tail fields unwritten, so the handoff
     * is forced to none rather than compared against uninitialized entries. */
    baseline_hashes = (uint64_t *)malloc((size_t)frames * sizeof(*baseline_hashes));
    baseline_audio = (uint8_t *)malloc((size_t)frames * sizeof(*baseline_audio));
    if (baseline_hashes == NULL || baseline_audio == NULL) {
        fprintf(stderr, "probe: no memory for the baseline fingerprints\n");
        free(baseline_hashes);
        free(baseline_audio);
        free(bios);
        free_entries(entries, count);
        close(dirfd);
        return 1;
    }
    {
        probe_audio baseline_probe_audio;
        probe_result baseline_result;

        memset(&baseline_probe_audio, 0, sizeof(baseline_probe_audio));
        memset(baseline_hashes, 0, (size_t)frames * sizeof(*baseline_hashes));
        memset(baseline_audio, 0, (size_t)frames * sizeof(*baseline_audio));
        if (run_baseline(bios, frames, baseline_hashes, baseline_audio,
                         &baseline_probe_audio, &baseline_result) != 0) {
            fprintf(stderr, "probe: the baseline run failed\n");
            free(baseline_hashes);
            free(baseline_audio);
            free(bios);
            free_entries(entries, count);
            close(dirfd);
            return 1;
        }
        baseline_trustworthy = !baseline_result.refused;
        print_scan_baseline(&baseline_result, &baseline_probe_audio);
    }

    if (!no_input) {
        control_hashes = (uint64_t *)malloc((size_t)frames * sizeof(*control_hashes));
        control_audio = (uint8_t *)malloc((size_t)frames * sizeof(*control_audio));
        if (control_hashes == NULL || control_audio == NULL) {
            fprintf(stderr, "probe: no memory for the control fingerprints\n");
            free(control_hashes);
            free(control_audio);
            free(baseline_hashes);
            free(baseline_audio);
            free(bios);
            free_entries(entries, count);
            close(dirfd);
            return 1;
        }
        memset(control_audio, 0, (size_t)frames * sizeof(*control_audio));
    }

    for (index = 0; index < count; ++index) {
        scan_entry *entry = &entries[index];
        scan_row row;
        probe_result control;
        scan_trials trials;
        uint8_t *cartridge = NULL;
        unsigned trial_index;
        int trial_failed = 0;
        int nonsilent = 0;
        unsigned handoff = 0;
        int have_window = 0;
        unsigned window_press = 0;

        if (!entry->is_cart) continue;
        if (counts.run >= (unsigned)MAX_SCAN_CARTRIDGES) {
            ++counts.not_run;
            continue;
        }
        ++counts.run;
        memset(&row, 0, sizeof(row));
        memset(&trials, 0, sizeof(trials));
        row.ordinal = (unsigned)index + 1u;
        row.size_kib = (unsigned)((entry->size + 1023u) / 1024u);
        row.result = "error";
        if (!read_candidate(dirfd, entry->name, entry->size, &cartridge)) {
            row.stage = "read";
            ++counts.error;
            print_scan_row(&row);
            continue;
        }

        /* The control run: no input, audio evidence, and (when trials follow)
         * one picture digest per field for the same-field comparison. */
        {
            probe_run_options options;

            options.trial_input = NULL;
            options.press_after = press_after;
            options.audio = &trials.control;
            options.record_hashes = no_input ? NULL : control_hashes;
            options.control_hashes = NULL;
            options.changed = NULL;
            options.have_first_change = NULL;
            options.first_change_frame = NULL;
            options.press_mismatch = NULL;
            options.record_audio = no_input ? NULL : control_audio;
            options.baseline_hashes = NULL;
            options.handoff_field = 0;
            options.cart_changed = NULL;
            options.cart_have_first_change = NULL;
            options.cart_first_change_frame = NULL;
            if (run_machine(bios, cartridge, entry->size, frames, 0, 1, &control,
                            &options) != 0) {
                row.stage = control.stage == STAGE_CREATE ? "create"
                          : control.stage == STAGE_LOAD ? "load" : "advance";
                ++counts.error;
                free(cartridge);
                print_scan_row(&row);
                continue;
            }
        }
        if (control.refused) {
            row.frames = control.frames_run;
            row.mode = video_mode_name(control.mode);
            row.have_first_drawn = control.have_first_non_black;
            row.first_drawn = control.first_non_black_frame;
            row.reason = video_refusal_name(control.reason);
            row.result = "refused";
            ++counts.refused;
            free(cartridge);
            print_scan_row(&row);
            continue;
        }
        row.frames = control.frames_run;
        row.mode = video_mode_name(control.mode);
        row.have_first_drawn = control.have_first_non_black;
        row.first_drawn = control.first_non_black_frame;
        row.reason = "none";

        /* Resolve the press window per cartridge. The handoff is the first
         * field where the input-free control run differs from the input-free
         * baseline; a refused baseline has no trustworthy fingerprints, so it
         * yields no handoff. The default press point sits two fields after the
         * handoff, and a window that cannot fit the budget is reported as
         * none. With no handoff the trial gate below also keeps
         * cart_changed/cart_first at zero. */
        if (!no_input) {
            handoff = baseline_trustworthy
                          ? find_handoff(control_hashes, control_audio,
                                         baseline_hashes, baseline_audio, frames)
                          : 0u;
            if (auto_press) {
                have_window = resolve_auto_press(handoff, frames, &window_press);
            } else {
                have_window = 1;
                window_press = press_after;
            }
        }

        if (!no_input && have_window) {
            for (trial_index = 0; trial_index < PROBE_TRIAL_COUNT; ++trial_index) {
                cv_controller_inputs inputs;
                probe_run_options options;
                probe_result trial_result;
                scan_trial *trial = &trials.trial[trial_index];
                int press_mismatch = 0;

                build_trial_inputs(&inputs, &PROBE_TRIALS[trial_index]);
                options.trial_input = &inputs;
                options.press_after = window_press;
                options.audio = &trial->audio;
                options.record_hashes = NULL;
                options.control_hashes = control_hashes;
                options.changed = &trial->changed;
                options.have_first_change = &trial->have_first_change;
                options.first_change_frame = &trial->first_change_frame;
                options.press_mismatch = &press_mismatch;
                options.record_audio = NULL;
                options.baseline_hashes = baseline_hashes;
                options.handoff_field = handoff;
                options.cart_changed = &trial->cart_changed;
                options.cart_have_first_change = &trial->cart_have_first_change;
                options.cart_first_change_frame = &trial->cart_first_change_frame;
                /* A successful run always consumes the full frame budget, so
                 * the control and trial lengths already agree here. */
                if (run_machine(bios, cartridge, entry->size, frames, 0, 1,
                                &trial_result, &options) != 0 ||
                    trial_result.refused ||
                    press_mismatch) {
                    trial_failed = 1;
                    break;
                }
            }
        }
        free(cartridge);
        if (trial_failed) {
            row.result = "error";
            row.stage = "press";
            ++counts.error;
            print_scan_row(&row);
            continue;
        }

        if (!control.final_drawn) {
            row.result = "black";
            ++counts.black;
        } else {
            row.result = "ok";
            ++counts.ok;
        }
        print_scan_row(&row);
        print_scan_audio(&trials, (!no_input && have_window) ? 1 : 0);
        if (!no_input) {
            print_scan_window(handoff, window_press, have_window);
            if (have_window) {
                for (trial_index = 0; trial_index < PROBE_TRIAL_COUNT; ++trial_index) {
                    const scan_trial *trial = &trials.trial[trial_index];

                    print_scan_press(row.ordinal, PROBE_TRIALS[trial_index].name,
                                     trial->changed, trial->have_first_change,
                                     trial->first_change_frame,
                                     trial->cart_changed, trial->cart_have_first_change,
                                     trial->cart_first_change_frame);
                    if (trial->changed > 0 && trial->cart_changed > 0)
                        ++counts.responded;
                }
                counts.trials += (unsigned)PROBE_TRIAL_COUNT;
            }
        }
        nonsilent = trials.control.nonzero != 0;
        if (!no_input && have_window) {
            for (trial_index = 0; trial_index < PROBE_TRIAL_COUNT; ++trial_index) {
                if (trials.trial[trial_index].audio.nonzero != 0) nonsilent = 1;
            }
        }
        if (nonsilent) ++counts.nonsilent;
    }
    print_scan_summary(&counts);
    free(control_hashes);
    free(control_audio);
    free(baseline_hashes);
    free(baseline_audio);
    free(bios);
    free_entries(entries, count);
    close(dirfd);
    return 0;
}

#endif

static void usage(void) {
    fprintf(stderr,
            "usage: colecoloco_probe --bios <path> --cart <path> "
            "[--frames N] [--json] [--timing]\n"
            "       colecoloco_probe --dir <folder> [--bios <path>] [--frames N] "
            "[--press-after N] [--no-input]\n"
            "       colecoloco_probe --contract <fixture-dir>\n");
}

int main(int argc, char **argv) {
    const char *bios_path = NULL;
    const char *cart_path = NULL;
    const char *contract_dir = NULL;
    const char *scan_dir = NULL;
    unsigned frames = (unsigned)DEFAULT_FRAMES;
    unsigned press_after = 0;
    int have_press_after = 0;
    int no_input = 0;
    int json = 0;
    int timing = 0;
    int index;

    for (index = 1; index < argc; ++index) {
        if (strcmp(argv[index], "--bios") == 0 && index + 1 < argc) {
            bios_path = argv[++index];
        } else if (strcmp(argv[index], "--cart") == 0 && index + 1 < argc) {
            cart_path = argv[++index];
        } else if (strcmp(argv[index], "--frames") == 0 && index + 1 < argc) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++index], &end, 10);
            if (end == argv[index] || *end != '\0' || value == 0 || value > MAX_FRAMES) {
                usage();
                return 2;
            }
            frames = (unsigned)value;
        } else if (strcmp(argv[index], "--press-after") == 0 && index + 1 < argc) {
            char *end = NULL;
            unsigned long value = strtoul(argv[++index], &end, 10);
            if (end == argv[index] || *end != '\0' || value == 0 || value > MAX_FRAMES) {
                usage();
                return 2;
            }
            press_after = (unsigned)value;
            have_press_after = 1;
        } else if (strcmp(argv[index], "--no-input") == 0) {
            no_input = 1;
        } else if (strcmp(argv[index], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[index], "--timing") == 0) {
            timing = 1;
        } else if (strcmp(argv[index], "--contract") == 0 && index + 1 < argc) {
            contract_dir = argv[++index];
        } else if (strcmp(argv[index], "--dir") == 0 && index + 1 < argc) {
            scan_dir = argv[++index];
        } else {
            usage();
            return 2;
        }
    }

    if (scan_dir == NULL && (have_press_after || no_input)) {
        usage();
        return 2;
    }
    if (scan_dir != NULL) {
        unsigned resolved_press_after;
        int auto_press = 0;

        if (cart_path != NULL || json || timing || contract_dir != NULL ||
            frames > (unsigned)MAX_SCAN_FRAMES) {
            usage();
            return 2;
        }
        if (no_input && have_press_after) {
            usage();
            return 2;
        }
        if (have_press_after && press_after >= frames) {
            usage();
            return 2;
        }
        if (no_input) {
            resolved_press_after = 0;
        } else if (have_press_after) {
            resolved_press_after = press_after;
        } else {
            /* The default press point is per cartridge: it is resolved from
             * each cartridge's handoff inside the scan. */
            auto_press = 1;
            resolved_press_after = 0;
        }
        return run_scan(scan_dir, bios_path, frames, resolved_press_after, no_input,
                        auto_press);
    }
    if (contract_dir != NULL) {
        return run_contract(contract_dir);
    }
    if (bios_path == NULL || cart_path == NULL) {
        usage();
        return 2;
    }
    {
        probe_result result;
        if (probe_run(bios_path, cart_path, frames, timing, &result) != 0)
            return 1;
        print_result(&result, json, timing);
    }
    return 0;
}

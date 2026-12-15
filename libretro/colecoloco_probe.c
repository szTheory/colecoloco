/*
 * ColecoLoco headless cold-boot probe.
 *
 * Boots the normal firmware route with a caller-supplied 8 KiB BIOS and a flat
 * cartridge, advances one field at a time, and reports the first refused field
 * or a no-refusal result. It prints only sizes, modes, frames and ticks; it
 * never prints a caller-supplied path, cartridge name, byte or hash.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "colecoloco.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FIELD_TICKS = 59736,
    DEFAULT_FRAMES = 900,
    CONTRACT_FRAMES = 60,
    MAX_FRAMES = 100000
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
} probe_result;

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

static int admitted_cartridge_size(size_t size) {
    return size == (size_t)CV_CARTRIDGE_SIZE_8K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_16K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_24K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_BYTES;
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

/* Run one BIOS + cartridge cold boot. Returns 0 on success (a refusal or a
 * no-refusal result is still success), non-zero on an input or machine error.
 * Error messages never include the caller's path. */
static int probe_run(const char *bios_path, const char *cart_path, unsigned frames,
                     int timing, probe_result *out) {
    uint8_t *bios = NULL;
    uint8_t *cartridge = NULL;
    uint8_t *pixels = NULL;
    size_t cart_size = 0;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    unsigned field;
    int result = -1;
    uint64_t previous_hash = 0;
    int have_previous = 0;
    unsigned stable_run = 0;

    memset(out, 0, sizeof(*out));
    if (!read_exact_file(bios_path, (size_t)CV_FIRMWARE_SIZE_BYTES, &bios)) {
        fprintf(stderr, "probe: BIOS must be exactly %d bytes\n",
                (int)CV_FIRMWARE_SIZE_BYTES);
        goto cleanup;
    }
    if (!read_admitted_cartridge(cart_path, &cartridge, &cart_size)) {
        fprintf(stderr, "probe: cartridge must be 8192, 16384, 24576 or 32768 bytes\n");
        goto cleanup;
    }
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){bios, (size_t)CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fprintf(stderr, "probe: machine creation failed (%d)\n", (int)status);
        goto cleanup;
    }
    status = cv_machine_load_flat_cartridge(machine, (cv_byte_span){cartridge, cart_size});
    if (status != CV_STATUS_OK) {
        fprintf(stderr, "probe: cartridge refused (%d)\n", (int)status);
        goto cleanup;
    }
    out->cart_bytes = cart_size;

    if (timing) {
        pixels = (uint8_t *)malloc((size_t)CV_VIDEO_PIXEL_BYTES);
        if (pixels == NULL) {
            fprintf(stderr, "probe: no memory for a frame buffer\n");
            goto cleanup;
        }
    }

    for (field = 0; field < frames; ++field) {
        cv_advance_result advance;
        cv_video_status_info info;

        status = cv_machine_advance(machine, (uint64_t)FIELD_TICKS, &advance);
        if (status != CV_STATUS_OK) {
            fprintf(stderr, "probe: advance failed (%d)\n", (int)status);
            goto cleanup;
        }
        out->frames_run = field + 1u;
        status = cv_machine_get_video_status(machine, &info);
        if (status != CV_STATUS_OK) {
            fprintf(stderr, "probe: video status unavailable (%d)\n", (int)status);
            goto cleanup;
        }
        if (info.supported == 0) {
            out->refused = 1;
            out->frame = info.frame_number;
            out->tick = info.completed_at_tick;
            out->mode = info.latched_mode;
            out->reason = info.refusal_reason;
            break;
        }
        if (timing) {
            cv_video_frame_info frame_info;
            uint64_t hash;
            size_t index;
            int nonzero = 0;

            status = cv_machine_copy_video_frame(machine, pixels,
                                                 (size_t)CV_VIDEO_PIXEL_BYTES, &frame_info);
            if (status != CV_STATUS_OK) {
                fprintf(stderr, "probe: frame copy failed (%d)\n", (int)status);
                goto cleanup;
            }
            hash = hash_pixels(pixels, (size_t)CV_VIDEO_PIXEL_BYTES);
            for (index = 0; index < (size_t)CV_VIDEO_PIXEL_BYTES; ++index) {
                if (pixels[index] != 0) {
                    nonzero = 1;
                    break;
                }
            }
            if (!out->have_first_non_black) {
                if (nonzero) {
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
    free(cartridge);
    free(bios);
    cv_machine_destroy(machine);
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

    if (failures != 0) {
        printf("contract=failed\n");
        return 1;
    }
    printf("contract=passed\n");
    return 0;
}

static void usage(void) {
    fprintf(stderr,
            "usage: colecoloco_probe --bios <path> --cart <path> "
            "[--frames N] [--json] [--timing]\n"
            "       colecoloco_probe --contract <fixture-dir>\n");
}

int main(int argc, char **argv) {
    const char *bios_path = NULL;
    const char *cart_path = NULL;
    const char *contract_dir = NULL;
    unsigned frames = (unsigned)DEFAULT_FRAMES;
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
        } else if (strcmp(argv[index], "--json") == 0) {
            json = 1;
        } else if (strcmp(argv[index], "--timing") == 0) {
            timing = 1;
        } else if (strcmp(argv[index], "--contract") == 0 && index + 1 < argc) {
            contract_dir = argv[++index];
        } else {
            usage();
            return 2;
        }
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

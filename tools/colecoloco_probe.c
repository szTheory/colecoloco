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
    EXIT_BIOS_UNAVAILABLE = 3
};

/* Failure stage of one machine run. */
enum {
    STAGE_NONE = 0,
    STAGE_MEMORY,
    STAGE_CREATE,
    STAGE_LOAD,
    STAGE_ADVANCE,
    STAGE_STATUS,
    STAGE_FRAME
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
           size == (size_t)CV_CARTRIDGE_SIZE_8K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_16K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_24K_BYTES ||
           size == (size_t)CV_CARTRIDGE_SIZE_BYTES;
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

/* Run one cold boot on already-read buffers. Returns 0 on success (a refusal or
 * a no-refusal result is still success), -1 on a machine error with out->stage
 * and out->status set. Prints nothing. track_frames records the first drawn
 * field and whether the final field drew anything. */
static int run_machine(const uint8_t *bios, const uint8_t *cartridge, size_t cart_size,
                       unsigned frames, int timing, int track_frames, probe_result *out) {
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

    if (timing || track_frames) {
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

        status = cv_machine_advance(machine, (uint64_t)FIELD_TICKS, &advance);
        if (status != CV_STATUS_OK) {
            out->stage = STAGE_ADVANCE;
            out->status = (int)status;
            goto cleanup;
        }
        out->frames_run = field + 1u;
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
        if (timing || (track_frames && (!out->have_first_non_black || last))) {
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
        fprintf(stderr, "probe: cartridge must be 8192, 16384, 24576, 32768, 65536, "
                        "131072, 262144, 524288 or 1048576 bytes\n");
        goto cleanup;
    }
    if (run_machine(bios, cartridge, cart_size, frames, timing, 0, out) != 0) {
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

#if defined(_WIN32)

static int run_scan(const char *folder, const char *bios_path, unsigned frames) {
    (void)folder;
    (void)bios_path;
    (void)frames;
    fprintf(stderr, "probe: --dir needs a POSIX system\n");
    return 2;
}

#else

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
    const char *size_class;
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
} scan_counts;

static const char *size_class_name(size_t size) {
    switch (size) {
        case CV_CARTRIDGE_SIZE_8K_BYTES: return "8K";
        case CV_CARTRIDGE_SIZE_16K_BYTES: return "16K";
        case CV_CARTRIDGE_SIZE_24K_BYTES: return "24K";
        case CV_MEGACART_SIZE_64K_BYTES: return "64K";
        case CV_MEGACART_SIZE_128K_BYTES: return "128K";
        case CV_MEGACART_SIZE_256K_BYTES: return "256K";
        case CV_MEGACART_SIZE_512K_BYTES: return "512K";
        case CV_MEGACART_SIZE_1024K_BYTES: return "1024K";
        default: return "32K";
    }
}

static int compare_entries(const void *left, const void *right) {
    const scan_entry *a = (const scan_entry *)left;
    const scan_entry *b = (const scan_entry *)right;
    return strcmp(a->name, b->name);
}

static void print_scan_row(const scan_row *row) {
    if (strcmp(row->result, "error") == 0) {
        printf("row ordinal=%u size=%s result=error stage=%s\n",
               row->ordinal, row->size_class, row->stage);
    } else {
        printf("row ordinal=%u size=%s result=%s frames=%u mode=%s first_drawn=",
               row->ordinal, row->size_class, row->result, row->frames, row->mode);
        if (row->have_first_drawn)
            printf("%llu", (unsigned long long)row->first_drawn);
        else
            printf("none");
        printf(" reason=%s\n", row->reason);
    }
    fflush(stdout);
}

static void print_scan_summary(const scan_counts *counts) {
    printf("summary entries=%u carts=%u run=%u ok=%u refused=%u black=%u error=%u "
           "skipped_size=%u skipped_other=%u not_run=%u\n",
           counts->entries, counts->carts, counts->run, counts->ok, counts->refused,
           counts->black, counts->error, counts->skipped_size, counts->skipped_other,
           counts->not_run);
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

static int run_scan(const char *folder, const char *bios_path, unsigned frames) {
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
    dev_t explicit_dev = 0;
    ino_t explicit_ino = 0;
    int have_explicit_id = 0;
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
        if (fstatat(dirfd, entry->name, &info, SCAN_STAT_FLAGS) != 0 || !S_ISREG(info.st_mode)) {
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

    printf("probe dir-scan frames=%u core_version=%s behavior_revision=%u\n",
           frames, CV_VERSION_STRING, (unsigned int)CV_BEHAVIOR_REVISION);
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

    for (index = 0; index < count; ++index) {
        scan_entry *entry = &entries[index];
        scan_row row;
        probe_result result;
        uint8_t *cartridge = NULL;

        if (!entry->is_cart) continue;
        if (counts.run >= (unsigned)MAX_SCAN_CARTRIDGES) {
            ++counts.not_run;
            continue;
        }
        ++counts.run;
        memset(&row, 0, sizeof(row));
        row.ordinal = (unsigned)index + 1u;
        row.size_class = size_class_name(entry->size);
        row.result = "error";
        if (!read_candidate(dirfd, entry->name, entry->size, &cartridge)) {
            row.stage = "read";
            ++counts.error;
            print_scan_row(&row);
            continue;
        }
        if (run_machine(bios, cartridge, entry->size, frames, 0, 1, &result) != 0) {
            row.stage = result.stage == STAGE_CREATE ? "create"
                      : result.stage == STAGE_LOAD ? "load" : "advance";
            ++counts.error;
        } else {
            row.frames = result.frames_run;
            row.mode = video_mode_name(result.mode);
            row.have_first_drawn = result.have_first_non_black;
            row.first_drawn = result.first_non_black_frame;
            row.reason = result.refused ? video_refusal_name(result.reason) : "none";
            if (result.refused) {
                row.result = "refused";
                ++counts.refused;
            } else if (!result.final_drawn) {
                row.result = "black";
                ++counts.black;
            } else {
                row.result = "ok";
                ++counts.ok;
            }
        }
        free(cartridge);
        print_scan_row(&row);
    }
    print_scan_summary(&counts);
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
            "       colecoloco_probe --dir <folder> [--bios <path>] [--frames N]\n"
            "       colecoloco_probe --contract <fixture-dir>\n");
}

int main(int argc, char **argv) {
    const char *bios_path = NULL;
    const char *cart_path = NULL;
    const char *contract_dir = NULL;
    const char *scan_dir = NULL;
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
        } else if (strcmp(argv[index], "--dir") == 0 && index + 1 < argc) {
            scan_dir = argv[++index];
        } else {
            usage();
            return 2;
        }
    }

    if (scan_dir != NULL) {
        if (cart_path != NULL || json || timing || contract_dir != NULL ||
            frames > (unsigned)MAX_SCAN_FRAMES) {
            usage();
            return 2;
        }
        return run_scan(scan_dir, bios_path, frames);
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

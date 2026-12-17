#include <colecoloco.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    VIDEO_NMI_COUNT_ADDRESS = 0x6080,
    VIDEO_EXTRA_CAPACITY = 16,
    FIXTURE_PATH_BYTES = 4096
};

static void report_failure(const char *message) {
    fprintf(stderr, "video consumer assertion failed: %s\n", message);
}

static int fail_status(const char *operation, cv_status status) {
    fprintf(stderr, "video consumer assertion failed: %s returned status %d\n",
            operation, (int)status);
    return 0;
}

static const char *status_name(cv_status status) {
    switch (status) {
        case CV_STATUS_OK: return "OK";
        case CV_STATUS_INVALID_ARGUMENT: return "INVALID_ARGUMENT";
        case CV_STATUS_UNSUPPORTED_PROFILE: return "UNSUPPORTED_PROFILE";
        case CV_STATUS_FIRMWARE_REQUIRED: return "FIRMWARE_REQUIRED";
        case CV_STATUS_UNSUPPORTED_BOOT_ROUTE: return "UNSUPPORTED_BOOT_ROUTE";
        case CV_STATUS_CONTENT_INVALID: return "CONTENT_INVALID";
        case CV_STATUS_CONTENT_TOO_LARGE: return "CONTENT_TOO_LARGE";
        case CV_STATUS_CARTRIDGE_REQUIRED: return "CARTRIDGE_REQUIRED";
        case CV_STATUS_NOT_RAM: return "NOT_RAM";
        case CV_STATUS_TIME_OVERFLOW: return "TIME_OVERFLOW";
        case CV_STATUS_NO_MEMORY: return "NO_MEMORY";
        case CV_STATUS_VIDEO_NOT_READY: return "VIDEO_NOT_READY";
        case CV_STATUS_BUFFER_TOO_SMALL: return "BUFFER_TOO_SMALL";
        case CV_STATUS_VIDEO_UNSUPPORTED: return "VIDEO_UNSUPPORTED";
        default: return "UNKNOWN_STATUS";
    }
}

static int advance_exact(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    cv_status status;
    if (ticks == 0 || ticks > CV_MAX_ADVANCE_TICKS) {
        report_failure("advance request exceeded the public per-call tick bound");
        return 0;
    }
    status = cv_machine_advance(machine, ticks, &result);
    if (status != CV_STATUS_OK || result.ticks_advanced != ticks ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        fprintf(stderr,
                "video consumer assertion failed: advance of %llu ticks returned status %d and %llu ticks\n",
                (unsigned long long)ticks, (int)status,
                (unsigned long long)(status == CV_STATUS_OK ? result.ticks_advanced : 0));
        return 0;
    }
    return 1;
}

static int join_fixture(char *path, size_t capacity, const char *directory, const char *name) {
    int written = snprintf(path, capacity, "%s/%s", directory, name);
    if (written < 0 || (size_t)written >= capacity) {
        report_failure("video fixture path exceeded its bound");
        return 0;
    }
    return 1;
}

static int read_exact_fixture(const char *path, uint8_t **out_bytes) {
    FILE *file = NULL;
    uint8_t *bytes = NULL;
    size_t count;
    int trailing;
    int close_status;

    *out_bytes = NULL;
    file = fopen(path, "rb");
    if (file == NULL) {
        report_failure("could not open video fixture");
        return 0;
    }
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate video fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        report_failure("video fixture must contain exactly 32768 bytes");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int all_bytes_equal(const uint8_t *bytes, size_t count, uint8_t expected) {
    size_t index;
    for (index = 0; index < count; ++index) {
        if (bytes[index] != expected) return 0;
    }
    return 1;
}

static int expect_not_ready(cv_machine *machine, uint8_t *pixels,
                             cv_video_frame_info *info, const char *when) {
    uint8_t pixel_snapshot[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info_snapshot;
    cv_status status;

    memset(pixels, 0xA7, CV_VIDEO_PIXEL_BYTES);
    memset(info, 0x5C, sizeof(*info));
    memcpy(pixel_snapshot, pixels, sizeof(pixel_snapshot));
    memcpy(&info_snapshot, info, sizeof(info_snapshot));
    status = cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, info);
    if (status != CV_STATUS_VIDEO_NOT_READY) {
        fprintf(stderr,
                "video consumer assertion failed: frame must be unavailable %s, got status %d (%s; VIDEO_NOT_READY means the frame is missing)\n",
                when, (int)status, status_name(status));
        return 0;
    }
    if (memcmp(pixel_snapshot, pixels, sizeof(pixel_snapshot)) != 0 ||
        memcmp(&info_snapshot, info, sizeof(info_snapshot)) != 0) {
        fprintf(stderr,
                "video consumer assertion failed: VIDEO_NOT_READY changed caller output %s\n",
                when);
        return 0;
    }
    return 1;
}

static int frame_metadata_is(const cv_video_frame_info *info, uint64_t number,
                             uint64_t tick) {
    if (info->width != CV_VIDEO_WIDTH || info->height != CV_VIDEO_HEIGHT ||
        info->row_bytes != CV_VIDEO_ROW_BYTES ||
        info->pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info->format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info->frame_number != number || info->completed_at_tick != tick) {
        fprintf(stderr,
                "video consumer assertion failed: frame metadata expected %ux%u stride %u bytes %u format %u frame %llu tick %llu; got %ux%u stride %u bytes %u format %u frame %llu tick %llu\n",
                (unsigned int)CV_VIDEO_WIDTH, (unsigned int)CV_VIDEO_HEIGHT,
                (unsigned int)CV_VIDEO_ROW_BYTES, (unsigned int)CV_VIDEO_PIXEL_BYTES,
                (unsigned int)CV_VIDEO_FORMAT_PALETTE_INDEX8,
                (unsigned long long)number, (unsigned long long)tick,
                (unsigned int)info->width, (unsigned int)info->height,
                (unsigned int)info->row_bytes, (unsigned int)info->pixel_bytes,
                (unsigned int)info->format,
                (unsigned long long)info->frame_number,
                (unsigned long long)info->completed_at_tick);
        return 0;
    }
    return 1;
}

static int pixels_match_literal_oracle(const uint8_t *pixels) {
    unsigned int y;
    unsigned int x;

    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            const uint8_t expected = (x % 8u) < 4u ? UINT8_C(2) : UINT8_C(4);
            const uint8_t actual = pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x];
            if (actual != expected) {
                fprintf(stderr,
                        "video pixel (%u,%u) expected %u got %u\n",
                        x, y, (unsigned int)expected, (unsigned int)actual);
                return 0;
            }
        }
    }
    return 1;
}

static int output_refusals_preserve_buffers(cv_machine *machine) {
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    uint8_t snapshot[sizeof(pixels)];
    cv_video_frame_info info;
    cv_video_frame_info info_snapshot;
    cv_status status;
    size_t index;

    memset(pixels, 0xB6, sizeof(pixels));
    memset(&info, 0x4D, sizeof(info));
    memcpy(snapshot, pixels, sizeof(pixels));
    memcpy(&info_snapshot, &info, sizeof(info));
    status = cv_machine_copy_video_frame(machine, pixels,
                                         CV_VIDEO_PIXEL_BYTES - 1u, &info);
    if (status != CV_STATUS_BUFFER_TOO_SMALL ||
        memcmp(snapshot, pixels, sizeof(pixels)) != 0 ||
        memcmp(&info_snapshot, &info, sizeof(info)) != 0) {
        report_failure("short frame capacity did not refuse transactionally");
        return 0;
    }

    status = cv_machine_copy_video_frame(NULL, pixels, CV_VIDEO_PIXEL_BYTES, &info);
    if (status != CV_STATUS_INVALID_ARGUMENT ||
        memcmp(snapshot, pixels, sizeof(pixels)) != 0 ||
        memcmp(&info_snapshot, &info, sizeof(info)) != 0) {
        report_failure("null machine did not refuse transactionally");
        return 0;
    }
    status = cv_machine_copy_video_frame(machine, NULL, CV_VIDEO_PIXEL_BYTES, &info);
    if (status != CV_STATUS_INVALID_ARGUMENT ||
        memcmp(&info_snapshot, &info, sizeof(info)) != 0) {
        report_failure("null pixel output did not refuse transactionally");
        return 0;
    }
    status = cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, NULL);
    if (status != CV_STATUS_INVALID_ARGUMENT ||
        memcmp(snapshot, pixels, sizeof(pixels)) != 0) {
        report_failure("null metadata output did not refuse transactionally");
        return 0;
    }

    {
        union overlap_storage {
            max_align_t align;
            uint8_t bytes[CV_VIDEO_PIXEL_BYTES + sizeof(cv_video_frame_info)];
        } overlap;
        uint8_t before[sizeof(overlap)];
        cv_video_frame_info *overlap_info = (cv_video_frame_info *)(void *)(
            overlap.bytes + CV_VIDEO_PIXEL_BYTES - sizeof(cv_video_frame_info));

        memset(&overlap, 0xD3, sizeof(overlap));
        memcpy(before, &overlap, sizeof(overlap));
        status = cv_machine_copy_video_frame(machine, overlap.bytes,
                                             CV_VIDEO_PIXEL_BYTES, overlap_info);
        if (status != CV_STATUS_INVALID_ARGUMENT ||
            memcmp(before, &overlap, sizeof(overlap)) != 0) {
            report_failure("overlapping frame outputs did not refuse transactionally");
            return 0;
        }
    }

    for (index = CV_VIDEO_PIXEL_BYTES; index < sizeof(pixels); ++index) {
        if (pixels[index] != UINT8_C(0xB6)) {
            report_failure("failed frame request modified excess pixel capacity");
            return 0;
        }
    }
    return 1;
}

static int copy_and_check_frame(cv_machine *machine, uint8_t *pixels,
                                cv_video_frame_info *info, uint64_t number,
                                uint64_t tick, int check_pixels) {
    cv_status status;
    status = cv_machine_copy_video_frame(machine, pixels,
                                         CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY, info);
    if (status != CV_STATUS_OK) return fail_status("copy completed video frame", status);
    if (!frame_metadata_is(info, number, tick)) return 0;
    if (check_pixels && !pixels_match_literal_oracle(pixels)) return 0;
    return 1;
}

static int make_machine_with_cartridge(const uint8_t *cartridge, cv_machine **out_machine) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;

    *out_machine = NULL;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        return fail_status("create video machine", status);
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        cv_machine_destroy(machine);
        return fail_status("load video cartridge", status);
    }
    *out_machine = machine;
    return 1;
}

enum {
    VDP_CONTROL_GUEST_CHECKPOINT = 0x6100,
    VDP_CONTROL_GUEST_RESULT = 0x6101,
    VDP_CONTROL_GUEST_DONE = 0x611F,
    VDP_CONTROL_GUEST_TICK_LIMIT = 10000
};

static int guest_emit(uint8_t *cartridge, size_t *position, uint8_t value) {
    if (*position >= CV_CARTRIDGE_SIZE_BYTES) return 0;
    cartridge[(*position)++] = value;
    return 1;
}

static int guest_ld_a(uint8_t *cartridge, size_t *position, uint8_t value) {
    return guest_emit(cartridge, position, UINT8_C(0x3E)) &&
           guest_emit(cartridge, position, value);
}

static int guest_out(uint8_t *cartridge, size_t *position, uint8_t port) {
    return guest_emit(cartridge, position, UINT8_C(0xD3)) &&
           guest_emit(cartridge, position, port);
}

static int guest_in(uint8_t *cartridge, size_t *position, uint8_t port) {
    return guest_emit(cartridge, position, UINT8_C(0xDB)) &&
           guest_emit(cartridge, position, port);
}

static int guest_store_a(uint8_t *cartridge, size_t *position, uint16_t address) {
    return guest_emit(cartridge, position, UINT8_C(0x32)) &&
           guest_emit(cartridge, position, (uint8_t)(address & UINT16_C(0x00FF))) &&
           guest_emit(cartridge, position, (uint8_t)(address >> 8));
}

static int guest_vdp_address(uint8_t *cartridge, size_t *position,
                             uint16_t address, int write) {
    const uint8_t high = (uint8_t)(((address >> 8) & UINT16_C(0x3F)) |
                                   (write ? UINT16_C(0x40) : UINT16_C(0)));
    return guest_ld_a(cartridge, position, (uint8_t)address) &&
           guest_out(cartridge, position, UINT8_C(0xA1)) &&
           guest_ld_a(cartridge, position, high) &&
           guest_out(cartridge, position, UINT8_C(0xA1));
}

static int guest_vdp_write(uint8_t *cartridge, size_t *position,
                           uint16_t address, uint8_t value) {
    return guest_vdp_address(cartridge, position, address, 1) &&
           guest_ld_a(cartridge, position, value) &&
           guest_out(cartridge, position, UINT8_C(0xA0));
}

static int guest_vdp_read_to_ram(uint8_t *cartridge, size_t *position,
                                 uint16_t address, uint16_t destination) {
    return guest_vdp_address(cartridge, position, address, 0) &&
           guest_in(cartridge, position, UINT8_C(0xA0)) &&
           guest_store_a(cartridge, position, destination);
}

static int make_vdp_control_guest(uint8_t **out_cartridge) {
    static const struct { uint16_t address; uint8_t value; } seeds[] = {
        {UINT16_C(0x2A10), UINT8_C(0xA6)},
        {UINT16_C(0x2A11), UINT8_C(0x39)},
        {UINT16_C(0x2AC3), UINT8_C(0xD7)},
        {UINT16_C(0x2AC4), UINT8_C(0xE2)},
        {UINT16_C(0x00C3), UINT8_C(0x51)},
        {UINT16_C(0x2B6D), UINT8_C(0x4E)},
        {UINT16_C(0x0774), UINT8_C(0x6C)}
    };
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;
    size_t index;

    *out_cartridge = NULL;
    if (cartridge == NULL) return 0;
    for (index = 0; index < sizeof(seeds) / sizeof(seeds[0]); ++index) {
        if (!guest_vdp_write(cartridge, &position,
                             seeds[index].address, seeds[index].value)) goto failed;
    }

    /* A completed read prefetches $A6 and leaves $2A11. The host saves here,
       after the single $C3 write and before either observed data read. */
    if (!guest_vdp_address(cartridge, &position, UINT16_C(0x2A10), 0) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0xC3)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0x71)) ||
        !guest_store_a(cartridge, &position, VDP_CONTROL_GUEST_CHECKPOINT) ||
        !guest_in(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_store_a(cartridge, &position, UINT16_C(0x6101)) ||
        !guest_in(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_store_a(cartridge, &position, UINT16_C(0x6102))) goto failed;

    /* Each open pair is interrupted by exactly one public guest I/O operation,
       then followed by a fresh complete read command for $2B6D. */
    if (!guest_vdp_address(cartridge, &position, UINT16_C(0x2A10), 0) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0xC3)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_in(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_vdp_read_to_ram(cartridge, &position, UINT16_C(0x2B6D),
                               UINT16_C(0x6103))) goto failed;

    if (!guest_vdp_address(cartridge, &position, UINT16_C(0x2A10), 0) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0xC3)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0x8B)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_vdp_read_to_ram(cartridge, &position, UINT16_C(0x2B6D),
                               UINT16_C(0x6104)) ||
        !guest_vdp_read_to_ram(cartridge, &position, UINT16_C(0x2AC3),
                               UINT16_C(0x6106)) ||
        !guest_vdp_read_to_ram(cartridge, &position, UINT16_C(0x2A11),
                               UINT16_C(0x6107))) goto failed;

    if (!guest_vdp_address(cartridge, &position, UINT16_C(0x2A10), 0) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0xC3)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_in(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_vdp_read_to_ram(cartridge, &position, UINT16_C(0x2B6D),
                               UINT16_C(0x6105))) goto failed;

    /* A completed register command keeps the prior read-ahead byte, then reads
       the value at the address assembled from $74/$87. */
    if (!guest_vdp_address(cartridge, &position, UINT16_C(0x2A10), 0) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0x74)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0x87)) ||
        !guest_out(cartridge, &position, UINT8_C(0xA1)) ||
        !guest_in(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_store_a(cartridge, &position, UINT16_C(0x6108)) ||
        !guest_in(cartridge, &position, UINT8_C(0xA0)) ||
        !guest_store_a(cartridge, &position, UINT16_C(0x6109)) ||
        !guest_ld_a(cartridge, &position, UINT8_C(0xD5)) ||
        !guest_store_a(cartridge, &position, VDP_CONTROL_GUEST_DONE) ||
        !guest_emit(cartridge, &position, UINT8_C(0x76))) goto failed;

    *out_cartridge = cartridge;
    return 1;

failed:
    free(cartridge);
    return 0;
}

static int vdp_guest_ram(const cv_machine *machine, uint16_t address, uint8_t *value) {
    cv_status status = cv_machine_peek_ram(machine, address, value);
    if (status != CV_STATUS_OK) {
        fprintf(stderr,
                "video consumer assertion failed: guest RAM $%04X peek returned status %d\n",
                (unsigned int)address, (int)status);
        return 0;
    }
    return 1;
}

static int verify_vdp_control_guest(void) {
    static const uint8_t expected[] = {
        UINT8_C(0xA6), UINT8_C(0xD7), UINT8_C(0x4E), UINT8_C(0x4E),
        UINT8_C(0x4E), UINT8_C(0x8B), UINT8_C(0x39), UINT8_C(0xA6),
        UINT8_C(0x6C), UINT8_C(0xD5)
    };
    cv_machine *machine = NULL;
    cv_machine *restored = NULL;
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t state_written = 0;
    uint8_t checkpoint = 0;
    uint8_t actual[sizeof(expected)];
    uint8_t restored_actual[sizeof(expected)];
    uint64_t elapsed = 0;
    size_t index;
    int result = 0;

    if (!make_vdp_control_guest(&cartridge)) {
        report_failure("could not assemble the original VDP control guest");
        goto cleanup;
    }
    if (!make_machine_with_cartridge(cartridge, &machine)) goto cleanup;
    for (; elapsed < VDP_CONTROL_GUEST_TICK_LIMIT; ++elapsed) {
        if (!advance_exact(machine, 1) ||
            !vdp_guest_ram(machine, VDP_CONTROL_GUEST_CHECKPOINT, &checkpoint)) goto cleanup;
        if (checkpoint == UINT8_C(0x71)) break;
    }
    if (checkpoint != UINT8_C(0x71) || elapsed >= VDP_CONTROL_GUEST_TICK_LIMIT) {
        report_failure("original VDP guest did not reach the pre-read checkpoint within 10000 T-states");
        goto cleanup;
    }
    if (!vdp_guest_ram(machine, VDP_CONTROL_GUEST_RESULT, &actual[0]) ||
        !vdp_guest_ram(machine, UINT16_C(0x6102), &actual[1]) ||
        actual[0] != 0 || actual[1] != 0) {
        report_failure("VDP checkpoint was reached after result stores");
        goto cleanup;
    }
    if (cv_machine_get_state_size(machine, &state_size) != CV_STATUS_OK || state_size == 0) {
        report_failure("could not query the public state size at the VDP checkpoint");
        goto cleanup;
    }
    state = (uint8_t *)malloc(state_size);
    if (state == NULL ||
        cv_machine_save_state(machine, state, state_size, &state_written) != CV_STATUS_OK ||
        state_written != state_size) {
        report_failure("could not save the pending VDP checkpoint through the public API");
        goto cleanup;
    }
    if (!make_machine_with_cartridge(cartridge, &restored) ||
        cv_machine_load_state(restored, state, state_size) != CV_STATUS_OK) {
        report_failure("could not restore the pending VDP checkpoint through the public API");
        goto cleanup;
    }
    if (elapsed + 1u > VDP_CONTROL_GUEST_TICK_LIMIT) {
        report_failure("VDP guest checkpoint exceeded its bounded execution window");
        goto cleanup;
    }
    if (!advance_exact(machine, VDP_CONTROL_GUEST_TICK_LIMIT - elapsed - 1u) ||
        !advance_exact(restored, VDP_CONTROL_GUEST_TICK_LIMIT - elapsed - 1u)) goto cleanup;

    if (!vdp_guest_ram(machine, VDP_CONTROL_GUEST_DONE, &actual[9]) ||
        actual[9] != UINT8_C(0xD5)) {
        report_failure("original VDP guest did not complete before observation checks");
        goto cleanup;
    }
    if (!vdp_guest_ram(machine, VDP_CONTROL_GUEST_RESULT, &actual[0])) goto cleanup;
    if (actual[0] != expected[0]) {
        fprintf(stderr,
                "video consumer assertion failed: VDP read-ahead expected $%02X got $%02X after guest completion\n",
                (unsigned int)expected[0], (unsigned int)actual[0]);
        goto cleanup;
    }
    if (!vdp_guest_ram(machine, UINT16_C(0x6102), &actual[1])) goto cleanup;
    if (actual[1] != expected[1]) {
        fprintf(stderr,
                "video consumer assertion failed: VDP destination $2AC3 expected $%02X got $%02X after guest completion\n",
                (unsigned int)expected[1], (unsigned int)actual[1]);
        goto cleanup;
    }
    for (index = 2; index < 9; ++index) {
        if (!vdp_guest_ram(machine, (uint16_t)(VDP_CONTROL_GUEST_RESULT + index), &actual[index])) {
            goto cleanup;
        }
    }
    if (actual[9] != expected[9]) {
        report_failure("VDP completion marker changed during observation reads");
        goto cleanup;
    }
    for (index = 0; index < sizeof(expected); ++index) {
        const uint16_t address = index == 9u ? VDP_CONTROL_GUEST_DONE :
                                 (uint16_t)(VDP_CONTROL_GUEST_RESULT + index);
        if (!vdp_guest_ram(restored, address, &restored_actual[index]) ||
            actual[index] != expected[index] || restored_actual[index] != expected[index]) {
            fprintf(stderr,
                    "video consumer assertion failed: VDP guest observation $%04X expected $%02X got uninterrupted $%02X restored $%02X\n",
                    (unsigned int)address,
                    (unsigned int)expected[index], (unsigned int)actual[index],
                    (unsigned int)restored_actual[index]);
            goto cleanup;
        }
    }

    printf("VDP_CONTROL_RESULT revision=%u buffer=$%02X destination=$%02X cancel_data_in=$%02X cancel_data_out=$%02X cancel_status_in=$%02X write_target=$%02X write_prior=$%02X register_buffer=$%02X register_target=$%02X restore=equal\n",
           (unsigned int)CV_BEHAVIOR_REVISION,
           (unsigned int)actual[0], (unsigned int)actual[1],
           (unsigned int)actual[2], (unsigned int)actual[3],
           (unsigned int)actual[4], (unsigned int)actual[5],
           (unsigned int)actual[6], (unsigned int)actual[7],
           (unsigned int)actual[8]);
    result = 1;

cleanup:
    free(state);
    free(cartridge);
    cv_machine_destroy(machine);
    cv_machine_destroy(restored);
    return result;
}

static int advance_pair_exact(cv_machine *left, cv_machine *right, uint64_t ticks) {
    cv_advance_result left_result;
    cv_advance_result right_result;
    cv_status left_status;
    cv_status right_status;

    if (ticks == 0 || ticks > CV_MAX_ADVANCE_TICKS) {
        report_failure("paired advance request exceeded the public per-call tick bound");
        return 0;
    }
    left_status = cv_machine_advance(left, ticks, &left_result);
    if (left_status != CV_STATUS_OK || left_result.ticks_advanced != ticks ||
        left_result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        fprintf(stderr,
                "video consumer assertion failed: split handle advance of %llu ticks returned status %d\n",
                (unsigned long long)ticks, (int)left_status);
        return 0;
    }
    right_status = cv_machine_advance(right, ticks, &right_result);
    if (right_status != CV_STATUS_OK || right_result.ticks_advanced != ticks ||
        right_result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED ||
        left_result.cpu_state != right_result.cpu_state) {
        fprintf(stderr,
                "video consumer assertion failed: control handle did not match the %llu-tick split advance\n",
                (unsigned long long)ticks);
        return 0;
    }
    return 1;
}

static int nmi_count_is(const cv_machine *machine, uint8_t expected, const char *when) {
    uint8_t actual = 0;
    if (cv_machine_peek_ram(machine, VIDEO_NMI_COUNT_ADDRESS, &actual) != CV_STATUS_OK ||
        actual != expected) {
        fprintf(stderr,
                "video consumer assertion failed: VDP NMI count expected %u %s, got %u\n",
                (unsigned int)expected, when, (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int all_ram_is_zero(const cv_machine *machine) {
    unsigned int offset;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t actual = UINT8_C(0xFF);
        const uint16_t address = (uint16_t)(UINT16_C(0x6000) + offset);
        if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK || actual != 0) {
            fprintf(stderr,
                    "video consumer assertion failed: replacement RAM offset $%03X expected $00, got $%02X\n",
                    offset, (unsigned int)actual);
            return 0;
        }
    }
    return 1;
}

static int pixels_match_uniform(const uint8_t *pixels, uint8_t expected) {
    size_t index;
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        if (pixels[index] != expected) {
            fprintf(stderr,
                    "video pixel %zu expected %u got %u\n",
                    index, (unsigned int)expected, (unsigned int)pixels[index]);
            return 0;
        }
    }
    return 1;
}

static int make_unsupported_video_cartridge(const uint8_t *fixture, uint8_t **out_cartridge) {
    static const uint8_t mode_guest[] = {
        UINT8_C(0x76),                         /* HALT */
        UINT8_C(0x3A), UINT8_C(0x80), UINT8_C(0x60), /* LD A,($6080) */
        UINT8_C(0xFE), UINT8_C(0x02),           /* CP $02 */
        UINT8_C(0x28), UINT8_C(0x07),           /* JR Z,set_mode */
        UINT8_C(0xFE), UINT8_C(0x03),           /* CP $03 */
        UINT8_C(0x28), UINT8_C(0x0E),           /* JR Z,restore_mode */
        UINT8_C(0xC3), UINT8_C(0x00), UINT8_C(0x90), /* JP $9000 */
        UINT8_C(0x3E), UINT8_C(0x01),           /* set_mode: LD A,$01 */
        UINT8_C(0xD3), UINT8_C(0xA1),           /* OUT ($A1),A */
        UINT8_C(0x3E), UINT8_C(0x80),
        UINT8_C(0xD3), UINT8_C(0xA1),           /* OUT ($A1),A */
        UINT8_C(0xC3), UINT8_C(0x00), UINT8_C(0x90), /* JP $9000 */
        UINT8_C(0x3E), UINT8_C(0x00),           /* restore_mode: LD A,$00 */
        UINT8_C(0xD3), UINT8_C(0xA1),
        UINT8_C(0x3E), UINT8_C(0x80),
        UINT8_C(0xD3), UINT8_C(0xA1),
        UINT8_C(0xC3), UINT8_C(0x00), UINT8_C(0x90)  /* JP $9000 */
    };
    uint8_t *cartridge;
    size_t index;
    size_t anchor = 0;
    unsigned int anchors = 0;

    *out_cartridge = NULL;
    for (index = 0; index + 2 < 0x1000u; ++index) {
        if (fixture[index] == UINT8_C(0x76) &&
            fixture[index + 1] == UINT8_C(0x18) &&
            fixture[index + 2] == UINT8_C(0xFD)) {
            anchor = index;
            ++anchors;
        }
    }
    if (anchors != 1u) {
        fprintf(stderr,
                "video consumer assertion failed: expected exactly one 76 18 FD wait-loop anchor below $9000, found %u\n",
                anchors);
        return 0;
    }
    cartridge = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (cartridge == NULL) {
        report_failure("could not allocate derived unsupported-mode cartridge");
        return 0;
    }
    memcpy(cartridge, fixture, CV_CARTRIDGE_SIZE_BYTES);
    cartridge[anchor] = UINT8_C(0xC3);     /* JP $9000 after VDP setup. */
    cartridge[anchor + 1] = UINT8_C(0x00);
    cartridge[anchor + 2] = UINT8_C(0x90);
    memcpy(cartridge + 0x1000u, mode_guest, sizeof(mode_guest));
    *out_cartridge = cartridge;
    return 1;
}

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            report_failure(message); \
            goto cleanup; \
        } \
    } while (0)

static int expect_unsupported_without_output(cv_machine *machine, uint8_t *pixels,
                                             cv_video_frame_info *info) {
    uint8_t pixel_snapshot[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info_snapshot;
    cv_status status;

    memset(pixels, 0x9B, CV_VIDEO_PIXEL_BYTES);
    memset(info, 0x67, sizeof(*info));
    memcpy(pixel_snapshot, pixels, sizeof(pixel_snapshot));
    memcpy(&info_snapshot, info, sizeof(info_snapshot));
    status = cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, info);
    if (status != CV_STATUS_VIDEO_UNSUPPORTED) {
        fprintf(stderr,
                "video consumer assertion failed: completed unsupported field must refuse as VIDEO_UNSUPPORTED, got %d\n",
                (int)status);
        return 0;
    }
    if (memcmp(pixel_snapshot, pixels, sizeof(pixel_snapshot)) != 0 ||
        memcmp(&info_snapshot, info, sizeof(info_snapshot)) != 0) {
        report_failure("VIDEO_UNSUPPORTED changed caller output");
        return 0;
    }
    return 1;
}

static int verify_reset_and_replacement(cv_machine *machine, const uint8_t *video_fixture,
                                        uint8_t *pixels, cv_video_frame_info *info) {
    static const uint8_t blank_cartridge[CV_CARTRIDGE_SIZE_BYTES] = {0};
    uint8_t frame1_snapshot[CV_VIDEO_PIXEL_BYTES];
    cv_status status;
    int result = 0;

    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK,
            "public reset failed while a video frame was available");
    REQUIRE(expect_not_ready(machine, pixels, info, "after public reset"),
            "public reset did not invalidate video availability");
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "reset guest could not complete its first field");
    REQUIRE(copy_and_check_frame(machine, pixels, info, UINT64_C(1), UINT64_C(59736), 0),
            "public reset did not restart frame numbering and guest-time metadata");
    memcpy(frame1_snapshot, pixels, sizeof(frame1_snapshot));

    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){video_fixture, CV_CARTRIDGE_SIZE_BYTES - 1u});
    if (status != CV_STATUS_CONTENT_INVALID) {
        fprintf(stderr,
                "video consumer assertion failed: short replacement should return CONTENT_INVALID, got %d\n",
                (int)status);
        goto cleanup;
    }
    REQUIRE(copy_and_check_frame(machine, pixels, info, UINT64_C(1), UINT64_C(59736), 0),
            "refused cartridge replacement changed the current completed video frame");
    REQUIRE(memcmp(frame1_snapshot, pixels, sizeof(frame1_snapshot)) == 0,
            "refused cartridge replacement changed caller pixels for the current frame");

    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){blank_cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        fail_status("replace video guest with blank guest", status);
        goto cleanup;
    }
    REQUIRE(all_ram_is_zero(machine),
            "successful cartridge replacement did not begin with zero RAM");
    REQUIRE(expect_not_ready(machine, pixels, info, "after successful replacement"),
            "successful replacement did not invalidate prior video output");
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "blank replacement guest could not advance to its first completed field");
    REQUIRE(copy_and_check_frame(machine, pixels, info, UINT64_C(1), UINT64_C(59736), 0),
            "replacement did not start a new frame-number and guest-time session");
    REQUIRE(pixels_match_uniform(pixels, UINT8_C(1)),
            "display-off replacement field was not the black palette index");
    result = 1;

cleanup:
    return result;
}

static int verify_unsupported_field_lifecycle(const uint8_t *fixture,
                                              const uint8_t *reference_frame2) {
    uint8_t *derived = NULL;
    cv_machine *machine = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    uint8_t owned_frame2[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    int result = 0;

    memset(pixels, 0xA7, sizeof(pixels));
    REQUIRE(make_unsupported_video_cartridge(fixture, &derived),
            "could not build the original derived unsupported-mode guest");
    REQUIRE(make_machine_with_cartridge(derived, &machine),
            "could not create the derived unsupported-mode machine");
    free(derived);
    derived = NULL;

    REQUIRE(advance_exact(machine, UINT64_C(119472)),
            "derived guest did not reach its second field boundary");
    REQUIRE(copy_and_check_frame(machine, pixels, &info, UINT64_C(2), UINT64_C(119472), 1),
            "derived guest did not first publish the supported second field");
    REQUIRE(memcmp(reference_frame2, pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "derived mode-control instructions changed the supported second field");
    memcpy(owned_frame2, pixels, sizeof(owned_frame2));

    REQUIRE(advance_exact(machine, UINT64_C(50000)),
            "derived guest did not advance through third-field NMI mode restoration");
    REQUIRE(nmi_count_is(machine, UINT8_C(3), "after field-three mode restoration"),
            "derived guest did not observe the third VDP interrupt");
    REQUIRE(copy_and_check_frame(machine, pixels, &info, UINT64_C(2), UINT64_C(119472), 1),
            "partial unsupported field did not retain the previous supported frame");
    REQUIRE(memcmp(owned_frame2, pixels, sizeof(owned_frame2)) == 0 &&
                memcmp(reference_frame2, owned_frame2, sizeof(owned_frame2)) == 0,
            "caller-owned frame-two pixels changed during later guest progress");

    REQUIRE(advance_exact(machine, UINT64_C(9736)),
            "derived guest did not reach third field completion at tick 179208");
    REQUIRE(nmi_count_is(machine, UINT8_C(3), "after restored mode field-three completion"),
            "derived guest's mode restoration was not stable through field completion");
    REQUIRE(expect_unsupported_without_output(machine, pixels, &info),
            "restored current mode incorrectly qualified the previously unsupported field");

    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "derived guest did not advance to the next qualified field");
    REQUIRE(copy_and_check_frame(machine, pixels, &info, UINT64_C(4), UINT64_C(238944), 1),
            "supported mode restoration did not qualify the fourth field");
    REQUIRE(nmi_count_is(machine, UINT8_C(4), "after field-four completion"),
            "fourth VDP interrupt was not observed by the guest handler");
    result = 1;

cleanup:
    free(derived);
    cv_machine_destroy(machine);
    return result;
}

static int verify_sprite_status_scene(const char *path) {
    uint8_t *fixture = NULL;
    cv_machine *machine = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    cv_video_frame_info info;
    uint8_t first_status = 0;
    uint8_t second_status = 0;
    unsigned int x;
    int result = 0;

    if (!read_exact_fixture(path, &fixture)) return 0;
    if (!make_machine_with_cartridge(fixture, &machine)) goto cleanup;
    if (!advance_exact(machine, UINT64_C(119472))) goto cleanup;
    if (!copy_and_check_frame(machine, pixels, &info, UINT64_C(2), UINT64_C(119472), 0)) {
        goto cleanup;
    }
    if (cv_machine_peek_ram(machine, UINT16_C(0x6081), &first_status) != CV_STATUS_OK ||
        first_status != UINT8_C(0x64)) {
        fprintf(stderr,
                "video consumer assertion failed: sprite first status expected $64, got $%02X\n",
                (unsigned int)first_status);
        goto cleanup;
    }
    if (cv_machine_peek_ram(machine, UINT16_C(0x6082), &second_status) != CV_STATUS_OK ||
        second_status != UINT8_C(0x04)) {
        fprintf(stderr,
                "video consumer assertion failed: sprite second status expected $04, got $%02X\n",
                (unsigned int)second_status);
        goto cleanup;
    }
    for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
        uint8_t expected;
        uint8_t actual;
        if (x < 8u) {
            expected = UINT8_C(10);
        } else if (x < 12u) {
            expected = UINT8_C(12);
        } else if (x < 16u) {
            expected = UINT8_C(4);
        } else if (x < 24u) {
            expected = UINT8_C(13);
        } else if (x < 32u) {
            expected = UINT8_C(14);
        } else {
            expected = UINT8_C(4);
        }
        actual = pixels[(size_t)32 * CV_VIDEO_ROW_BYTES + x];
        if (actual != expected) {
            fprintf(stderr,
                    "video sprite row 32 pixel %u expected %u got %u\n",
                    x, (unsigned int)expected, (unsigned int)actual);
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(fixture);
    return result;
}

static int verify_graphics_ii_scene(const char *path) {
    uint8_t *fixture = NULL;
    cv_machine *machine = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    cv_video_frame_info info;
    unsigned int x;
    int result = 0;

    if (!read_exact_fixture(path, &fixture)) return 0;
    if (!make_machine_with_cartridge(fixture, &machine)) goto cleanup;
    if (!advance_exact(machine, UINT64_C(119472))) goto cleanup;
    if (!copy_and_check_frame(machine, pixels, &info, UINT64_C(2), UINT64_C(119472), 0)) {
        goto cleanup;
    }
    for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
        struct {
            unsigned int row;
            uint8_t expected;
        } checks[3];
        unsigned int index;
        checks[0].row = 0u;
        checks[0].expected = UINT8_C(2);
        checks[1].row = 63u;
        checks[1].expected = UINT8_C(10);
        checks[2].row = 127u;
        checks[2].expected = UINT8_C(7);
        for (index = 0; index < 3u; ++index) {
            const uint8_t actual = pixels[(size_t)checks[index].row * CV_VIDEO_ROW_BYTES + x];
            if (actual != checks[index].expected) {
                fprintf(stderr,
                        "video Graphics II row %u pixel %u expected %u got %u\n",
                        checks[index].row, x, (unsigned int)checks[index].expected,
                        (unsigned int)actual);
                goto cleanup;
            }
        }
        {
            const uint8_t row64 = pixels[(size_t)64u * CV_VIDEO_ROW_BYTES + x];
            const uint8_t expected64 = (x % 8u) < 4u ? UINT8_C(3) : UINT8_C(4);
            if (row64 != expected64) {
                fprintf(stderr,
                        "video Graphics II row 64 pixel %u expected %u got %u\n",
                        x, (unsigned int)expected64, (unsigned int)row64);
                goto cleanup;
            }
        }
        {
            const uint8_t row128 = pixels[(size_t)128u * CV_VIDEO_ROW_BYTES + x];
            const uint8_t expected128 = (x % 8u) < 4u ? UINT8_C(6) : UINT8_C(5);
            if (row128 != expected128) {
                fprintf(stderr,
                        "video Graphics II row 128 pixel %u expected %u got %u\n",
                        x, (unsigned int)expected128, (unsigned int)row128);
                goto cleanup;
            }
        }
        {
            const uint8_t row191 = pixels[(size_t)191u * CV_VIDEO_ROW_BYTES + x];
            if (row191 != UINT8_C(11)) {
                fprintf(stderr,
                        "video Graphics II row 191 pixel %u expected 11 got %u\n",
                        x, (unsigned int)row191);
                goto cleanup;
            }
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(fixture);
    return result;
}

int main(int argc, char **argv) {
    char path[FIXTURE_PATH_BYTES];
    const char *data_dir;
    uint8_t *fixture = NULL;
    uint8_t *fixture_snapshot = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    uint8_t control_pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    uint8_t single_pixels[CV_VIDEO_PIXEL_BYTES + VIDEO_EXTRA_CAPACITY];
    uint8_t frame2_snapshot[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    cv_video_frame_info control_info;
    cv_video_frame_info single_info;
    cv_machine *split_machine = NULL;
    cv_machine *control_machine = NULL;
    cv_machine *single_machine = NULL;
    cv_capability_mask capabilities = 0;
    int exit_status = EXIT_FAILURE;

    /* Split schedule totals 129472 ticks; the comparison schedule is one 119472-tick call. */

    memset(pixels, 0xA7, sizeof(pixels));
    memset(control_pixels, 0xA7, sizeof(control_pixels));
    memset(single_pixels, 0xA7, sizeof(single_pixels));
    if (argc != 2) {
        report_failure("expected one diagnostic data directory path");
        return EXIT_FAILURE;
    }
    data_dir = argv[1];
    if (!join_fixture(path, sizeof(path), data_dir, "video.bin")) {
        return EXIT_FAILURE;
    }
    REQUIRE(read_exact_fixture(path, &fixture),
            "could not read exact-size video fixture");
    REQUIRE(verify_vdp_control_guest(),
            "installed VDP control guest proof failed");
    fixture_snapshot = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    REQUIRE(fixture_snapshot != NULL, "could not allocate original fixture sentinel");
    memcpy(fixture_snapshot, fixture, CV_CARTRIDGE_SIZE_BYTES);

    REQUIRE(make_machine_with_cartridge(fixture, &split_machine),
            "could not create split-advance video machine");
    REQUIRE(make_machine_with_cartridge(fixture, &control_machine),
            "could not create no-copy control machine");
    REQUIRE(make_machine_with_cartridge(fixture, &single_machine),
            "could not create single-budget video machine");
    REQUIRE(cv_machine_get_capabilities(split_machine, &capabilities) == CV_STATUS_OK &&
                (capabilities & CV_CAP_VIDEO_INDEXED_FRAME) != 0,
            "installed package does not advertise copied indexed frames");
    REQUIRE((capabilities & (CV_CAP_VIDEO_TEXT | CV_CAP_VIDEO_MULTICOLOR)) ==
                    (CV_CAP_VIDEO_TEXT | CV_CAP_VIDEO_MULTICOLOR) &&
                CV_BEHAVIOR_REVISION == 4,
            "installed package does not advertise Text and Multicolor at behavior revision 4");
    REQUIRE(expect_not_ready(split_machine, pixels, &info, "before guest progress"),
            "video must not be available before the first completed field");

    REQUIRE(advance_pair_exact(split_machine, control_machine, UINT64_C(59735)),
            "paired guests could not reach one tick before first field completion");
    REQUIRE(expect_not_ready(split_machine, pixels, &info, "at tick 59735"),
            "video became available before full-field completion");
    REQUIRE(advance_pair_exact(split_machine, control_machine, 1),
            "paired guests could not cross first field completion");
    REQUIRE(copy_and_check_frame(split_machine, pixels, &info,
                                 UINT64_C(1), UINT64_C(59736), 0),
            "first completed field metadata did not match its guest-time boundary");
    REQUIRE(nmi_count_is(split_machine, UINT8_C(1), "at first field completion") &&
                nmi_count_is(control_machine, UINT8_C(1), "at first field completion"),
            "split copies changed first-field VDP NMI progress");

    REQUIRE(advance_pair_exact(split_machine, control_machine, UINT64_C(59736)),
            "paired guests could not advance through the second complete field");
    REQUIRE(copy_and_check_frame(split_machine, pixels, &info,
                                 UINT64_C(2), UINT64_C(119472), 1),
            "second completed field did not match the independent full-frame oracle");
    memcpy(frame2_snapshot, pixels, sizeof(frame2_snapshot));
    REQUIRE(nmi_count_is(split_machine, UINT8_C(2), "at second field completion") &&
                nmi_count_is(control_machine, UINT8_C(2), "at second field completion"),
            "split copy/refusal calls changed second-field VDP NMI progress");
    REQUIRE(all_bytes_equal(pixels + CV_VIDEO_PIXEL_BYTES, VIDEO_EXTRA_CAPACITY, 0xA7),
            "successful frame copy modified caller capacity beyond 49152 pixels");
    REQUIRE(output_refusals_preserve_buffers(split_machine),
            "public output refusals changed caller storage");

    REQUIRE(advance_exact(single_machine, UINT64_C(119472)),
            "single-budget guest could not advance exactly 119472 ticks");
    REQUIRE(copy_and_check_frame(single_machine, single_pixels, &single_info,
                                 UINT64_C(2), UINT64_C(119472), 1),
            "single-budget run did not produce frame two at tick 119472");
    REQUIRE(memcmp(frame2_snapshot, single_pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "single-budget and split-advance frame-two images differ");
    REQUIRE(nmi_count_is(single_machine, UINT8_C(2), "after one 119472-tick advance"),
            "single-budget run did not execute both real NMI acknowledgements");

    REQUIRE(copy_and_check_frame(control_machine, control_pixels, &control_info,
                                 UINT64_C(2), UINT64_C(119472), 1),
            "no-copy control handle did not retain the same second field");
    REQUIRE(memcmp(frame2_snapshot, control_pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "copy/refusal calls changed output compared with the no-copy control handle");
    REQUIRE(advance_pair_exact(split_machine, control_machine, UINT64_C(10000)),
            "paired handles diverged during partial field-three progress");
    REQUIRE(nmi_count_is(split_machine, UINT8_C(2), "during partial field three") &&
                nmi_count_is(control_machine, UINT8_C(2), "during partial field three"),
            "copy/refusal calls changed guest IRQ progress during a partial field");
    REQUIRE(memcmp(frame2_snapshot, single_pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "caller-owned frame-two pixels changed after later guest progress");
    REQUIRE(copy_and_check_frame(split_machine, pixels, &info,
                                 UINT64_C(2), UINT64_C(119472), 1) &&
                copy_and_check_frame(control_machine, control_pixels, &control_info,
                                     UINT64_C(2), UINT64_C(119472), 1),
            "partial field progress changed the latest complete frame metadata");
    REQUIRE(memcmp(pixels, frame2_snapshot, CV_VIDEO_PIXEL_BYTES) == 0 &&
                memcmp(control_pixels, frame2_snapshot, CV_VIDEO_PIXEL_BYTES) == 0,
            "partial field progress changed the previous completed frame output");

    REQUIRE(verify_reset_and_replacement(control_machine, fixture, control_pixels,
                                         &control_info),
            "reset and cartridge-replacement lifecycle did not preserve frame ownership");
    REQUIRE(nmi_count_is(split_machine, UINT8_C(2), "while a second handle resets and replaces") &&
                copy_and_check_frame(split_machine, pixels, &info,
                                     UINT64_C(2), UINT64_C(119472), 1) &&
                memcmp(frame2_snapshot, pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "resetting/replacing a second live handle changed the first handle");
    REQUIRE(copy_and_check_frame(single_machine, single_pixels, &single_info,
                                 UINT64_C(2), UINT64_C(119472), 1) &&
                memcmp(frame2_snapshot, single_pixels, CV_VIDEO_PIXEL_BYTES) == 0,
            "other handle lifecycle operations changed the single-budget machine");

    REQUIRE(verify_unsupported_field_lifecycle(fixture, frame2_snapshot),
            "unsupported completion, restored mode, or later recovery was incorrect");
    REQUIRE(memcmp(fixture, fixture_snapshot, CV_CARTRIDGE_SIZE_BYTES) == 0,
            "derived unsupported-mode test modified generated video.bin bytes");

    if (!join_fixture(path, sizeof(path), data_dir, "video-sprites.bin")) {
        goto cleanup;
    }
    REQUIRE(verify_sprite_status_scene(path), "sprite status scene proof failed");
    if (!join_fixture(path, sizeof(path), data_dir, "video-graphics-ii.bin")) {
        goto cleanup;
    }
    REQUIRE(verify_graphics_ii_scene(path), "Graphics II scene proof failed");

    printf("VIDEO_RESULT frame_number=%llu completed_at_tick=%llu nmi_count=%u pixel_bytes=%u\n",
           (unsigned long long)info.frame_number,
           (unsigned long long)info.completed_at_tick,
           (unsigned int)UINT8_C(2), (unsigned int)info.pixel_bytes);
    puts("VIDEO_PROOF palette-frame-and-vdp-nmi:passed");
    puts("VIDEO_MODES_RESULT sprite_status_first=100 sprite_status_second=4 sprite_row=32 graphics_ii_rows=6");
    puts("VIDEO_MODES_PROOF sprite-status-and-graphics-ii:passed");
    exit_status = EXIT_SUCCESS;

cleanup:
    free(fixture_snapshot);
    free(fixture);
    cv_machine_destroy(split_machine);
    cv_machine_destroy(control_machine);
    cv_machine_destroy(single_machine);
    return exit_status;
}

#include <colecoloco.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    BOOT_TICK_LIMIT = 8192,
    BOOT_FRAME_ADVANCE = 119472,
    BOOT_CONTROL_SLICE = 256,
    BOOT_FAILURE_COUNT = 4
};

typedef struct boot_failure_case {
    const char *name;
    const char *cartridge;
    uint8_t error_marker;
    int loops_in_firmware;
} boot_failure_case;

static const boot_failure_case BOOT_FAILURES[BOOT_FAILURE_COUNT] = {
    {"bad_signature", "boot-bad-signature.bin", UINT8_C(0xE1), 0},
    {"bad_pointer", "boot-bad-pointer.bin", UINT8_C(0xE2), 0},
    {"looping_entry", "boot-loop-entry.bin", 0, 0},
    {"looping_firmware", "boot-a.bin", 0, 1}
};

static void report_failure(const char *message) {
    fprintf(stderr, "boot consumer failure: %s\n", message);
}

static int read_exact_file(const char *directory, const char *name, size_t expected_size,
                           uint8_t **out_bytes) {
    char path[4096];
    FILE *file;
    uint8_t *bytes;
    size_t count;
    int trailing;
    int read_error;
    int close_status;
    int path_size = snprintf(path, sizeof(path), "%s/%s", directory, name);
    *out_bytes = NULL;
    if (path_size < 0 || (size_t)path_size >= sizeof(path)) {
        report_failure("fixture path exceeds the consumer's fixed path bound");
        return 0;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        report_failure("could not open an installed firmware or cartridge fixture");
        return 0;
    }
    bytes = (uint8_t *)malloc(expected_size);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate an installed fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, expected_size, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != expected_size || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        report_failure("installed fixture does not have its exact admitted extent");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int peek_value(const cv_machine *machine, uint16_t address, uint8_t *out) {
    if (cv_machine_peek_ram(machine, address, out) != CV_STATUS_OK) {
        fprintf(stderr, "could not inspect guest RAM $%04X\n", address);
        return 0;
    }
    return 1;
}

static int peek_equals(const cv_machine *machine, uint16_t address, uint8_t expected) {
    uint8_t actual = 0;
    if (!peek_value(machine, address, &actual) || actual != expected) {
        fprintf(stderr, "RAM $%04X expected $%02X, got $%02X\n", address, expected, actual);
        return 0;
    }
    return 1;
}

static int zero_ram(const cv_machine *machine) {
    size_t index;
    for (index = 0; index < CV_RAM_SIZE_BYTES; ++index) {
        if (!peek_equals(machine, (uint16_t)(UINT16_C(0x6000) + index), 0)) return 0;
    }
    return 1;
}

static int check_machine_contract(const cv_machine *machine, cv_boot_route route,
                                  cv_cartridge_kind cartridge) {
    const uint64_t expected_capabilities = CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK |
        CV_CAP_VIDEO_INDEXED_FRAME | CV_CAP_STANDARD_CONTROLLER_INPUT |
        CV_CAP_AUDIO_PCM_S16_MONO;
    const uint32_t expected_devices = CV_DEVICE_Z80A | CV_DEVICE_BASE_RAM | CV_DEVICE_VDP |
        CV_DEVICE_PSG | CV_DEVICE_CONTROLLER_PORT_1 | CV_DEVICE_CONTROLLER_PORT_2;
    cv_profile_info info;
    cv_capability_mask capabilities = 0;
    if (cv_machine_get_profile_info(machine, &info) != CV_STATUS_OK ||
        info.profile != CV_PROFILE_BASE_NTSC || info.boot_route != route ||
        info.cartridge != cartridge || info.guest_time_unit != CV_TIME_UNIT_CPU_T_STATE ||
        info.ticks_per_second_numerator != UINT64_C(3579545) ||
        info.ticks_per_second_denominator != UINT64_C(1) ||
        info.max_advance_ticks != CV_MAX_ADVANCE_TICKS ||
        info.hardware_devices != expected_devices ||
        cv_machine_get_capabilities(machine, &capabilities) != CV_STATUS_OK ||
        (capabilities & expected_capabilities) != expected_capabilities) {
        report_failure("normal firmware route, profile metadata or public capabilities differ");
        return 0;
    }
    return 1;
}

static int create_boot_machine(const char *directory, const char *firmware_name,
                               const char *cartridge_name, cv_machine **out_machine) {
    int result = 0;
    uint8_t *firmware = NULL;
    uint8_t *cartridge = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    *out_machine = NULL;
    if (!read_exact_file(directory, firmware_name, CV_FIRMWARE_SIZE_BYTES, &firmware) ||
        !read_exact_file(directory, cartridge_name, CV_CARTRIDGE_SIZE_BYTES, &cartridge)) {
        goto cleanup;
    }

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){firmware, CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        report_failure("exact copied firmware did not create a normal-route machine");
        goto cleanup;
    }
    memset(firmware, UINT8_C(0x5A), CV_FIRMWARE_SIZE_BYTES);
    free(firmware);
    firmware = NULL;

    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        report_failure("could not load the exact-size installed header cartridge");
        goto cleanup;
    }
    memset(cartridge, UINT8_C(0xA5), CV_CARTRIDGE_SIZE_BYTES);
    free(cartridge);
    cartridge = NULL;
    if (!check_machine_contract(machine, CV_BOOT_NORMAL_FIRMWARE,
                                CV_CARTRIDGE_FLAT_ROM)) {
        goto cleanup;
    }

    *out_machine = machine;
    machine = NULL;
    result = 1;
cleanup:
    free(firmware);
    free(cartridge);
    cv_machine_destroy(machine);
    return result;
}

static int replace_cartridge(const char *directory, const char *name, cv_machine *machine) {
    uint8_t *cartridge = NULL;
    cv_status status;
    if (!read_exact_file(directory, name, CV_CARTRIDGE_SIZE_BYTES, &cartridge)) return 0;
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    memset(cartridge, UINT8_C(0x3C), CV_CARTRIDGE_SIZE_BYTES);
    free(cartridge);
    if (status != CV_STATUS_OK) {
        report_failure("replacement cartridge was not copied into the live machine");
        return 0;
    }
    return check_machine_contract(machine, CV_BOOT_NORMAL_FIRMWARE,
                                  CV_CARTRIDGE_FLAT_ROM);
}

static int check_guest_literals(const cv_machine *machine, uint8_t firmware_marker,
                                uint8_t startup_count, uint8_t entry_marker) {
    return peek_equals(machine, UINT16_C(0x6000), firmware_marker) &&
           peek_equals(machine, UINT16_C(0x6001), startup_count) &&
           peek_equals(machine, UINT16_C(0x6002), entry_marker) &&
           peek_equals(machine, UINT16_C(0x6003), UINT8_C(0xC3)) &&
           peek_equals(machine, UINT16_C(0x6004), 0) &&
           peek_equals(machine, UINT16_C(0x6006), UINT8_C(0xF0)) &&
           peek_equals(machine, UINT16_C(0x6007), UINT8_C(0x73)) &&
           peek_equals(machine, UINT16_C(0x60FF), UINT8_C(0xA5));
}

static int advance_boot_slice(cv_machine *machine, uint8_t expected_startup_count,
                              uint64_t *elapsed, int *halted) {
    cv_advance_result result;
    uint8_t completion = 0;
    uint8_t startup_count = 0;
    uint64_t budget;
    uint64_t remaining;
    if (*halted) return 1;
    if (!peek_value(machine, UINT16_C(0x60FF), &completion) ||
        !peek_value(machine, UINT16_C(0x6001), &startup_count)) return 0;
    if (*elapsed >= BOOT_TICK_LIMIT) {
        report_failure("normal firmware boot exceeded its 8192 T-state bound");
        return 0;
    }
    remaining = BOOT_TICK_LIMIT - *elapsed;
    budget = completion == UINT8_C(0xA5) && startup_count == expected_startup_count
        ? UINT64_C(1) : UINT64_C(127);
    if (budget > remaining) budget = remaining;
    if (cv_machine_advance(machine, budget, &result) != CV_STATUS_OK ||
        result.ticks_advanced != budget ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        report_failure("bounded normal firmware guest advance failed");
        return 0;
    }
    *elapsed += budget;
    if (result.cpu_state == CV_CPU_HALTED) {
        if (!peek_equals(machine, UINT16_C(0x60FF), UINT8_C(0xA5)) ||
            !peek_equals(machine, UINT16_C(0x6001), expected_startup_count)) {
            report_failure("guest halted without the expected new startup and completion markers");
            return 0;
        }
        *halted = 1;
    }
    return 1;
}

static int boot_to_halt(cv_machine *machine, uint8_t expected_startup_count) {
    uint64_t elapsed = 0;
    int halted = 0;
    while (!halted) {
        if (!advance_boot_slice(machine, expected_startup_count, &elapsed, &halted)) return 0;
    }
    return 1;
}

static int boot_pair_to_halt(cv_machine *first, cv_machine *second,
                             uint8_t expected_startup_count) {
    uint64_t first_elapsed = 0;
    uint64_t second_elapsed = 0;
    int first_halted = 0;
    int second_halted = 0;
    while (!first_halted || !second_halted) {
        if (!advance_boot_slice(first, expected_startup_count,
                                &first_elapsed, &first_halted) ||
            !advance_boot_slice(second, expected_startup_count,
                                &second_elapsed, &second_halted)) return 0;
    }
    return 1;
}

static int check_failure_literals(const cv_machine *machine,
                                  const boot_failure_case *failure,
                                  uint8_t expected_startup_count) {
    if (failure->loops_in_firmware) {
        return peek_equals(machine, UINT16_C(0x6000), 0) &&
               peek_equals(machine, UINT16_C(0x6001), 0) &&
               peek_equals(machine, UINT16_C(0x6002), 0) &&
               peek_equals(machine, UINT16_C(0x6003), 0) &&
               peek_equals(machine, UINT16_C(0x6004), 0) &&
               peek_equals(machine, UINT16_C(0x6006), 0) &&
               peek_equals(machine, UINT16_C(0x6007), 0) &&
               peek_equals(machine, UINT16_C(0x60FF), 0);
    }
    return peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xA1)) &&
           peek_equals(machine, UINT16_C(0x6001), expected_startup_count) &&
           peek_equals(machine, UINT16_C(0x6002), 0) &&
           peek_equals(machine, UINT16_C(0x6003), UINT8_C(0xC3)) &&
           /* The admitted firmware's existing independent error literal is at $6004. */
           peek_equals(machine, UINT16_C(0x6004), failure->error_marker) &&
           peek_equals(machine, UINT16_C(0x6006), UINT8_C(0xF0)) &&
           peek_equals(machine, UINT16_C(0x6007), UINT8_C(0x73)) &&
           peek_equals(machine, UINT16_C(0x60FF), 0);
}

static int advance_failure_budget(cv_machine *machine, const boot_failure_case *failure,
                                  uint8_t expected_startup_count, cv_machine *positive_peer,
                                  uint64_t *out_ticks) {
    uint64_t elapsed = 0;
    uint64_t peer_elapsed = 0;
    int peer_halted = 0;
    while (elapsed < BOOT_TICK_LIMIT) {
        cv_advance_result result;
        uint64_t remaining = BOOT_TICK_LIMIT - elapsed;
        uint64_t budget = remaining < BOOT_CONTROL_SLICE
            ? remaining : BOOT_CONTROL_SLICE;
        if (cv_machine_advance(machine, budget, &result) != CV_STATUS_OK ||
            result.ticks_advanced != budget ||
            result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED ||
            result.cpu_state == CV_CPU_HALTED) {
            report_failure("accepted negative guest work did not exhaust its exact bounded slice");
            return 0;
        }
        elapsed += result.ticks_advanced;
        if (positive_peer != NULL) {
            if (!advance_boot_slice(positive_peer, UINT8_C(1), &peer_elapsed, &peer_halted) ||
                (peer_halted &&
                 !check_guest_literals(positive_peer, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62)))) {
                report_failure("bounded negative control changed or stalled its positive peer");
                return 0;
            }
        }
    }
    if (elapsed != BOOT_TICK_LIMIT ||
        !check_failure_literals(machine, failure, expected_startup_count) ||
        (positive_peer != NULL &&
         (!peer_halted ||
          !check_guest_literals(positive_peer, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62))))) {
        report_failure("bounded negative route produced false completion or wrong intermediate literals");
        return 0;
    }
    *out_ticks = elapsed;
    return 1;
}

static int run_failure_control(const char *directory, const boot_failure_case *failure,
                               uint64_t tick_cases[4]) {
    cv_machine *machine = NULL;
    cv_machine *positive = NULL;
    cv_machine *peer = NULL;
    const char *firmware = failure->loops_in_firmware
        ? "firmware-loop.bin" : "firmware.bin";
    uint8_t first_startup_count = failure->loops_in_firmware ? 0 : 1;
    uint8_t second_startup_count = failure->loops_in_firmware ? 0 : 2;
    int success = 0;

    if (!create_boot_machine(directory, firmware, failure->cartridge, &machine) ||
        !zero_ram(machine) ||
        !advance_failure_budget(machine, failure, first_startup_count, NULL, &tick_cases[0])) {
        report_failure("fresh negative boot control did not remain distinct from guest completion");
        goto cleanup;
    }

    if (cv_machine_reset(machine) != CV_STATUS_OK ||
        !check_failure_literals(machine, failure, first_startup_count) ||
        !advance_failure_budget(machine, failure, second_startup_count, NULL, &tick_cases[1])) {
        report_failure("reset negative boot control accepted stale RAM or lost its new startup epoch");
        goto cleanup;
    }

    if (failure->loops_in_firmware) {
        if (!replace_cartridge(directory, "boot-b.bin", machine) || !zero_ram(machine) ||
            !advance_failure_budget(machine, failure, 0, NULL, &tick_cases[2])) {
            report_failure("looping firmware produced progress after a cartridge replacement epoch");
            goto cleanup;
        }
    } else {
        if (!create_boot_machine(directory, "firmware.bin", "boot-a.bin", &positive) ||
            !boot_to_halt(positive, UINT8_C(1)) ||
            !check_guest_literals(positive, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x31)) ||
            !replace_cartridge(directory, failure->cartridge, positive) ||
            !zero_ram(positive) ||
            !advance_failure_budget(positive, failure, UINT8_C(1), NULL, &tick_cases[2])) {
            report_failure("negative replacement failed to erase prior completion or expose its own oracle");
            goto cleanup;
        }
    }

    cv_machine_destroy(machine);
    machine = NULL;
    cv_machine_destroy(positive);
    positive = NULL;

    if (!create_boot_machine(directory, firmware, failure->cartridge, &machine) ||
        !zero_ram(machine) ||
        !create_boot_machine(directory, "firmware-alt.bin", "boot-b.bin", &peer) ||
        !advance_failure_budget(machine, failure, first_startup_count,
                                peer, &tick_cases[3])) {
        report_failure("interleaved stalled control did not preserve the peer's independent boot");
        goto cleanup;
    }
    success = 1;

cleanup:
    cv_machine_destroy(machine);
    cv_machine_destroy(positive);
    cv_machine_destroy(peer);
    return success;
}

static int set_non_neutral_inputs(cv_machine *machine) {
    cv_controller_inputs inputs = {{{0, 0, 0}, {0, 0, 0}}};
    inputs.ports[0].directions = CV_DIRECTION_NORTH;
    inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
    inputs.ports[0].keypad_keys = CV_KEYPAD_1;
    inputs.ports[1].directions = CV_DIRECTION_WEST;
    inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
    inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) {
        report_failure("could not establish non-neutral controller state before lifecycle operation");
        return 0;
    }
    return 1;
}

static int prepare_ready_outputs(cv_machine *machine) {
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_video_frame_info frame;
    cv_audio_block_info audio;
    cv_advance_result advanced;
    if (!set_non_neutral_inputs(machine) ||
        cv_machine_advance(machine, BOOT_FRAME_ADVANCE, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != BOOT_FRAME_ADVANCE ||
        cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) != CV_STATUS_OK ||
        frame.width != CV_VIDEO_WIDTH || frame.height != CV_VIDEO_HEIGHT ||
        frame.row_bytes != CV_VIDEO_ROW_BYTES || frame.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        frame.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 || frame.frame_number == 0 ||
        frame.completed_at_tick == 0 ||
        cv_machine_copy_audio_block(machine, samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &audio) != CV_STATUS_OK ||
        audio.sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
        audio.format != CV_AUDIO_FORMAT_S16_MONO || audio.sample_count == 0 ||
        audio.sample_count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        audio.guest_tick_end <= audio.guest_tick_begin) {
        report_failure("ready video/audio output or its metadata was not available before reset/replacement");
        return 0;
    }
    return 1;
}

static int outputs_are_not_ready(const cv_machine *machine) {
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_video_frame_info frame;
    cv_video_frame_info frame_before;
    cv_audio_block_info audio;
    cv_audio_block_info audio_before;
    memset(pixels, UINT8_C(0xA6), sizeof(pixels));
    memset(samples, UINT8_C(0x6C), sizeof(samples));
    memset(&frame, UINT8_C(0x5B), sizeof(frame));
    memset(&audio, UINT8_C(0x3D), sizeof(audio));
    memcpy(&frame_before, &frame, sizeof(frame));
    memcpy(&audio_before, &audio, sizeof(audio));
    if (cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) !=
            CV_STATUS_VIDEO_NOT_READY ||
        cv_machine_copy_audio_block(machine, samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &audio) != CV_STATUS_AUDIO_NOT_READY ||
        pixels[0] != UINT8_C(0xA6) || pixels[CV_VIDEO_PIXEL_BYTES - 1] != UINT8_C(0xA6) ||
        memcmp(&frame, &frame_before, sizeof(frame)) != 0 ||
        samples[0] != (int16_t)UINT16_C(0x6C6C) ||
        samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE - 1] != (int16_t)UINT16_C(0x6C6C) ||
        memcmp(&audio, &audio_before, sizeof(audio)) != 0) {
        report_failure("reset or replacement left stale video/audio output available");
        return 0;
    }
    return 1;
}

static int refused_replacements_preserve_session(cv_machine *machine, cv_machine *control,
                                                  uint8_t firmware_marker,
                                                  uint8_t entry_marker) {
    uint8_t short_image[CV_CARTRIDGE_SIZE_BYTES] = {0};
    uint8_t oversized_image[CV_CARTRIDGE_SIZE_BYTES + 1] = {0};
    const struct replacement_case {
        cv_byte_span span;
        cv_status expected;
    } cases[] = {
        {{short_image, CV_CARTRIDGE_SIZE_BYTES - 1}, CV_STATUS_CONTENT_INVALID},
        {{oversized_image, CV_CARTRIDGE_SIZE_BYTES + 1}, CV_STATUS_CONTENT_TOO_LARGE},
        {{NULL, 1}, CV_STATUS_INVALID_ARGUMENT}
    };
    size_t index;
    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        cv_advance_result machine_advance;
        cv_advance_result control_advance;
        cv_status actual = cv_machine_load_flat_cartridge(machine, cases[index].span);
        if (actual != cases[index].expected ||
            !check_guest_literals(machine, firmware_marker, UINT8_C(1), entry_marker) ||
            !check_guest_literals(control, firmware_marker, UINT8_C(1), entry_marker) ||
            cv_machine_advance(machine, 1, &machine_advance) != CV_STATUS_OK ||
            cv_machine_advance(control, 1, &control_advance) != CV_STATUS_OK ||
            machine_advance.ticks_advanced != control_advance.ticks_advanced ||
            machine_advance.stop_reason != control_advance.stop_reason ||
            machine_advance.cpu_state != control_advance.cpu_state ||
            !check_guest_literals(machine, firmware_marker, UINT8_C(1), entry_marker) ||
            !check_guest_literals(control, firmware_marker, UINT8_C(1), entry_marker)) {
            report_failure("refused short, oversized or inconsistent cartridge changed firmware session continuation");
            return 0;
        }
    }
    return 1;
}

int main(int argc, char **argv) {
    int exit_status = EXIT_FAILURE;
    int normal_copy = 0;
    int reset_header_a = 0;
    int reset_header_b = 0;
    int source_copy = 0;
    int two_handles = 0;
    int reset_retention = 0;
    int replacement_retention = 0;
    int destroy_survivor = 0;
    int failure_results[BOOT_FAILURE_COUNT] = {0};
    uint64_t failure_ticks[BOOT_FAILURE_COUNT][4] = {{0}};
    size_t failure_index;
    cv_machine *machine_a = NULL;
    cv_machine *machine_b = NULL;
    cv_machine *control_b = NULL;
    cv_machine *fresh_a = NULL;
    cv_machine *fresh_b = NULL;

    if (argc != 2) {
        report_failure("expected one installed diagnostic data directory");
        return EXIT_FAILURE;
    }
    if (!create_boot_machine(argv[1], "firmware.bin", "boot-a.bin", &machine_a) ||
        !create_boot_machine(argv[1], "firmware-alt.bin", "boot-b.bin", &machine_b) ||
        !boot_pair_to_halt(machine_a, machine_b, UINT8_C(1)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x31)) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62))) {
        report_failure("two copied firmware images did not reach their distinct header targets");
        goto cleanup;
    }
    normal_copy = 1;
    reset_header_a = 1;
    reset_header_b = 1;
    source_copy = 1;
    two_handles = 1;

    if (!prepare_ready_outputs(machine_a) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62)) ||
        cv_machine_reset(machine_a) != CV_STATUS_OK ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x31)) ||
        !outputs_are_not_ready(machine_a) ||
        !boot_to_halt(machine_a, UINT8_C(2)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(2), UINT8_C(0x31)) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62)) ||
        cv_machine_reset(machine_a) != CV_STATUS_OK ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(2), UINT8_C(0x31)) ||
        !outputs_are_not_ready(machine_a) ||
        !boot_to_halt(machine_a, UINT8_C(3)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(3), UINT8_C(0x31))) {
        report_failure("normal firmware reset did not preserve RAM or execute a new startup epoch");
        goto cleanup;
    }
    reset_retention = 1;

    if (!prepare_ready_outputs(machine_a) ||
        !replace_cartridge(argv[1], "boot-b.bin", machine_a) ||
        !zero_ram(machine_a) || !outputs_are_not_ready(machine_a) ||
        !boot_to_halt(machine_a, UINT8_C(1)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x62)) ||
        !prepare_ready_outputs(machine_b) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x62)) ||
        !replace_cartridge(argv[1], "boot-a.bin", machine_b) ||
        !zero_ram(machine_b) || !outputs_are_not_ready(machine_b) ||
        !boot_to_halt(machine_b, UINT8_C(1)) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x31)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x62)) ||
        !create_boot_machine(argv[1], "firmware-alt.bin", "boot-a.bin", &control_b) ||
        !boot_to_halt(control_b, UINT8_C(1)) ||
        !check_guest_literals(control_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x31)) ||
        !refused_replacements_preserve_session(machine_b, control_b,
                                                UINT8_C(0xB2), UINT8_C(0x31))) {
        report_failure("opposite-header replacement or refused replacement changed copied firmware");
        goto cleanup;
    }

    if (cv_machine_reset(machine_b) != CV_STATUS_OK ||
        cv_machine_reset(control_b) != CV_STATUS_OK ||
        !boot_to_halt(machine_b, UINT8_C(2)) ||
        !boot_to_halt(control_b, UINT8_C(2)) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(2), UINT8_C(0x31)) ||
        !check_guest_literals(control_b, UINT8_C(0xB2), UINT8_C(2), UINT8_C(0x31)) ||
        !check_guest_literals(machine_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x62))) {
        report_failure("refused replacement did not preserve the normal firmware/cart session");
        goto cleanup;
    }
    cv_machine_destroy(control_b);
    control_b = NULL;
    replacement_retention = 1;

    cv_machine_destroy(machine_a);
    machine_a = NULL;
    if (cv_machine_reset(machine_b) != CV_STATUS_OK ||
        !boot_to_halt(machine_b, UINT8_C(3)) ||
        !check_guest_literals(machine_b, UINT8_C(0xB2), UINT8_C(3), UINT8_C(0x31))) {
        report_failure("surviving second handle could not reset and boot after first destruction");
        goto cleanup;
    }
    cv_machine_destroy(machine_b);
    machine_b = NULL;

    if (!create_boot_machine(argv[1], "firmware.bin", "boot-a.bin", &fresh_a) ||
        !create_boot_machine(argv[1], "firmware-alt.bin", "boot-b.bin", &fresh_b) ||
        !boot_pair_to_halt(fresh_a, fresh_b, UINT8_C(1)) ||
        !check_guest_literals(fresh_a, UINT8_C(0xA1), UINT8_C(1), UINT8_C(0x31)) ||
        !check_guest_literals(fresh_b, UINT8_C(0xB2), UINT8_C(1), UINT8_C(0x62))) {
        report_failure("fresh handles did not re-establish both copied firmware routes");
        goto cleanup;
    }
    cv_machine_destroy(fresh_b);
    fresh_b = NULL;
    if (cv_machine_reset(fresh_a) != CV_STATUS_OK ||
        !boot_to_halt(fresh_a, UINT8_C(2)) ||
        !check_guest_literals(fresh_a, UINT8_C(0xA1), UINT8_C(2), UINT8_C(0x31))) {
        report_failure("surviving first handle changed after opposite-order peer destruction");
        goto cleanup;
    }
    cv_machine_destroy(fresh_a);
    fresh_a = NULL;
    destroy_survivor = 1;

    for (failure_index = 0; failure_index < BOOT_FAILURE_COUNT; ++failure_index) {
        if (!run_failure_control(argv[1], &BOOT_FAILURES[failure_index],
                                 failure_ticks[failure_index])) {
            goto cleanup;
        }
        failure_results[failure_index] = 1;
    }

    if (!(normal_copy && reset_header_a && reset_header_b && source_copy && two_handles &&
          reset_retention && replacement_retention && destroy_survivor &&
          failure_results[0] && failure_results[1] && failure_results[2] &&
          failure_results[3])) {
        report_failure("one or more named normal-firmware lifecycle groups were incomplete");
        goto cleanup;
    }
    puts("BOOT_PROOF normal-firmware:passed");
    puts("BOOT_RESULT normal_copy:passed");
    puts("BOOT_RESULT reset_header_a:passed");
    puts("BOOT_RESULT reset_header_b:passed");
    puts("BOOT_RESULT source_copy:passed");
    puts("BOOT_RESULT two_handles:passed");
    puts("BOOT_RESULT reset_retention:passed");
    puts("BOOT_RESULT replacement_retention:passed");
    puts("BOOT_RESULT destroy_survivor:passed");
    puts("BOOT_RESULT bad_signature:passed");
    puts("BOOT_RESULT bad_pointer:passed");
    puts("BOOT_RESULT looping_entry:passed");
    puts("BOOT_RESULT looping_firmware:passed");
    puts("BOOT_RESULT control_isolation:passed");
    for (failure_index = 0; failure_index < BOOT_FAILURE_COUNT; ++failure_index) {
        static const char *const epochs[] = {"fresh", "reset", "replacement", "isolated"};
        size_t epoch_index;
        for (epoch_index = 0; epoch_index < sizeof(epochs) / sizeof(epochs[0]); ++epoch_index) {
            printf("BOOT_TICKS %s_%s:%llu\n", BOOT_FAILURES[failure_index].name,
                   epochs[epoch_index],
                   (unsigned long long)failure_ticks[failure_index][epoch_index]);
        }
    }
    exit_status = EXIT_SUCCESS;

cleanup:
    cv_machine_destroy(machine_a);
    cv_machine_destroy(machine_b);
    cv_machine_destroy(control_b);
    cv_machine_destroy(fresh_a);
    cv_machine_destroy(fresh_b);
    return exit_status;
}

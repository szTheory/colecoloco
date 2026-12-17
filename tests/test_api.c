#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *message) {
    fprintf(stderr, "api contract failure: %s\n", message);
    return 0;
}

#define REQUIRE(condition, message) do { if (!(condition)) return fail(message); } while (0)
#define API_CHECK(condition, message) \
    do { \
        if (!(condition)) { \
            fail(message); \
            result = 0; \
            goto cleanup; \
        } \
    } while (0)

static int run_ticks(cv_machine *machine, uint64_t ticks);

static cv_machine_config synthetic_config(void) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    return config;
}

static int read_fixture(const char *path, uint8_t **out) {
    FILE *file = fopen(path, "rb");
    uint8_t *bytes;
    size_t count;
    if (file == NULL) return fail("could not open generated cartridge fixture");
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        fclose(file);
        return fail("could not allocate cartridge fixture buffer");
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || fgetc(file) != EOF || fclose(file) != 0) {
        free(bytes);
        return fail("generated cartridge fixture has the wrong extent");
    }
    *out = bytes;
    return 1;
}

static int read_sibling_fixture(const char *anchor, const char *name, size_t extent,
                                uint8_t **out) {
    char path[4096];
    const char *slash = strrchr(anchor, '/');
    size_t directory_size;
    int path_size;
    FILE *file;
    uint8_t *bytes;
    size_t count;
    int trailing;
    int read_error;
    int close_status;
    *out = NULL;
    if (slash == NULL) return fail("fixture anchor did not include its directory");
    directory_size = (size_t)(slash - anchor);
    path_size = snprintf(path, sizeof(path), "%.*s/%s", (int)directory_size, anchor, name);
    if (path_size < 0 || (size_t)path_size >= sizeof(path)) {
        return fail("sibling fixture path exceeded the test path bound");
    }
    file = fopen(path, "rb");
    if (file == NULL) return fail("could not open a generated sibling fixture");
    bytes = (uint8_t *)malloc(extent);
    if (bytes == NULL) {
        fclose(file);
        return fail("could not allocate a generated sibling fixture");
    }
    count = fread(bytes, 1, extent, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != extent || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        return fail("generated sibling fixture did not have its exact extent");
    }
    *out = bytes;
    return 1;
}

static int load_fixture(cv_machine *machine, const char *path) {
    uint8_t *bytes = NULL;
    cv_status status;
    if (!read_fixture(path, &bytes)) return 0;
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){bytes, CV_CARTRIDGE_SIZE_BYTES});
    free(bytes);
    return status == CV_STATUS_OK || fail("could not load generated cartridge");
}

static int ram_byte(const cv_machine *machine, uint16_t address, uint8_t expected) {
    uint8_t actual = 0;
    if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK || actual != expected) {
        fprintf(stderr, "RAM $%04X expected $%02X, got $%02X\n", address, expected, actual);
        return 0;
    }
    return 1;
}

static int run_to_marker(cv_machine *machine) {
    unsigned int attempt;
    for (attempt = 0; attempt < 64; ++attempt) {
        uint8_t marker = 0;
        cv_advance_result result;
        if (cv_machine_peek_ram(machine, UINT16_C(0x60FF), &marker) != CV_STATUS_OK) {
            return fail("completion RAM query failed");
        }
        if (marker == UINT8_C(0xA5)) return 1;
        if (cv_machine_advance(machine, 127, &result) != CV_STATUS_OK ||
            result.ticks_advanced != 127 ||
            result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
            return fail("guest did not make bounded progress toward its marker");
        }
        if (result.cpu_state == CV_CPU_HALTED) {
            if (cv_machine_peek_ram(machine, UINT16_C(0x60FF), &marker) != CV_STATUS_OK ||
                marker != UINT8_C(0xA5)) {
                return fail("guest halted before writing its completion marker");
            }
            return 1;
        }
    }
    return fail("guest did not complete within the test's fixed tick bound");
}

static int zero_ram(const cv_machine *machine) {
    unsigned int offset;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t value = 0xFF;
        if (cv_machine_peek_ram(machine, (uint16_t)(0x6000 + offset), &value) != CV_STATUS_OK ||
            value != 0) {
            fprintf(stderr, "fresh RAM offset $%03X was not zero\n", offset);
            return 0;
        }
    }
    return 1;
}

static int same_ram(const cv_machine *left, const cv_machine *right) {
    unsigned int offset;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t a = 0;
        uint8_t b = 0;
        uint16_t address = (uint16_t)(0x6000 + offset);
        if (cv_machine_peek_ram(left, address, &a) != CV_STATUS_OK ||
            cv_machine_peek_ram(right, address, &b) != CV_STATUS_OK || a != b) {
            fprintf(stderr, "machines differ at RAM offset $%03X\n", offset);
            return 0;
        }
    }
    return 1;
}

static int profile_padding_is_zero(const cv_profile_info *info) {
    bool occupied[sizeof(*info)] = {false};
    size_t index;

#define MARK_PROFILE_MEMBER(member) \
    do { \
        const size_t offset = offsetof(cv_profile_info, member); \
        const size_t extent = sizeof(info->member); \
        for (index = offset; index < offset + extent; ++index) occupied[index] = true; \
    } while (0)
    MARK_PROFILE_MEMBER(profile);
    MARK_PROFILE_MEMBER(boot_route);
    MARK_PROFILE_MEMBER(cartridge);
    MARK_PROFILE_MEMBER(guest_time_unit);
    MARK_PROFILE_MEMBER(ticks_per_second_numerator);
    MARK_PROFILE_MEMBER(ticks_per_second_denominator);
    MARK_PROFILE_MEMBER(max_advance_ticks);
    MARK_PROFILE_MEMBER(hardware_devices);
    MARK_PROFILE_MEMBER(cartridge_size_bytes);
#undef MARK_PROFILE_MEMBER

    for (index = 0; index < sizeof(*info); ++index) {
        if (!occupied[index] && ((const unsigned char *)info)[index] != 0) {
            fprintf(stderr, "profile metadata padding byte %zu was not zeroed\n", index);
            return 0;
        }
    }
    return 1;
}

static int same_cpu_continuation(const cv_machine *left, const cv_machine *right) {
    const z80_t *a = &left->cpu;
    const z80_t *b = &right->cpu;
    return a->pc == b->pc && a->step == b->step && a->addr == b->addr &&
           a->pins == b->pins && a->int_bits == b->int_bits && a->af == b->af &&
           a->bc == b->bc && a->de == b->de && a->hl == b->hl && a->ix == b->ix &&
           a->iy == b->iy && a->wz == b->wz && a->sp == b->sp && a->ir == b->ir &&
           a->af2 == b->af2 && a->bc2 == b->bc2 && a->de2 == b->de2 && a->hl2 == b->hl2 &&
           a->im == b->im && a->iff1 == b->iff1 && a->iff2 == b->iff2 &&
           left->pins == right->pins && left->guest_ticks == right->guest_ticks;
}

static int advance_normal_boot(cv_machine *machine, uint8_t expected_counter) {
    cv_advance_result result;
    REQUIRE(cv_machine_advance(machine, UINT64_C(8192), &result) == CV_STATUS_OK &&
                result.ticks_advanced == UINT64_C(8192) &&
                result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
                result.cpu_state == CV_CPU_HALTED,
            "normal firmware guest did not halt within one bounded boot interval");
    REQUIRE(ram_byte(machine, UINT16_C(0x6000), UINT8_C(0xA1)) &&
                ram_byte(machine, UINT16_C(0x6001), expected_counter) &&
                ram_byte(machine, UINT16_C(0x6002), UINT8_C(0x31)) &&
                ram_byte(machine, UINT16_C(0x6003), UINT8_C(0xC3)) &&
                ram_byte(machine, UINT16_C(0x6004), 0) &&
                ram_byte(machine, UINT16_C(0x6006), UINT8_C(0xF0)) &&
                ram_byte(machine, UINT16_C(0x6007), UINT8_C(0x73)) &&
                ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5)),
            "normal firmware reset/header literal contract changed");
    return 1;
}

static int reset_outputs_are_not_ready(cv_machine *machine) {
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
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                CV_STATUS_VIDEO_NOT_READY && pixels[0] == UINT8_C(0xA6) &&
                memcmp(&frame, &frame_before, sizeof(frame)) == 0,
            "reset or replacement left a stale video frame available");
    REQUIRE(cv_machine_copy_audio_block(machine, samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &audio) ==
                CV_STATUS_AUDIO_NOT_READY &&
                memcmp(&audio, &audio_before, sizeof(audio)) == 0,
            "reset or replacement left stale audio output available");
    return 1;
}

static int test_normal_firmware_lifecycle(const char *fixture) {
    int result = 1;
    cv_machine_config config = {CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE, {NULL, 0}};
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    uint8_t *firmware = NULL;
    uint8_t *control_firmware = NULL;
    uint8_t *cartridge = NULL;
    uint8_t *control_cartridge = NULL;
    uint8_t *replacement = NULL;
    cv_profile_info profile;
    cv_controller_inputs inputs = {0};
    cv_video_frame_info frame;
    cv_audio_block_info audio;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_advance_result advanced;

    API_CHECK(read_sibling_fixture(fixture, "firmware.bin", CV_FIRMWARE_SIZE_BYTES,
                                   &firmware) &&
                  read_sibling_fixture(fixture, "firmware.bin", CV_FIRMWARE_SIZE_BYTES,
                                       &control_firmware) &&
                  read_sibling_fixture(fixture, "boot-a.bin", CV_CARTRIDGE_SIZE_BYTES,
                                       &cartridge) &&
                  read_sibling_fixture(fixture, "boot-a.bin", CV_CARTRIDGE_SIZE_BYTES,
                                       &control_cartridge),
              "could not read normal firmware lifecycle fixtures");
    config.firmware = (cv_byte_span){firmware, CV_FIRMWARE_SIZE_BYTES};
    API_CHECK(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
              "normal firmware lifecycle machine create failed");
    memset(firmware, UINT8_C(0x5A), CV_FIRMWARE_SIZE_BYTES);
    free(firmware);
    firmware = NULL;
    config.firmware = (cv_byte_span){control_firmware, CV_FIRMWARE_SIZE_BYTES};
    API_CHECK(cv_machine_create(&config, &control) == CV_STATUS_OK && control != NULL,
              "normal firmware lifecycle control create failed");
    memset(control_firmware, UINT8_C(0xA5), CV_FIRMWARE_SIZE_BYTES);
    free(control_firmware);
    control_firmware = NULL;

    API_CHECK(cv_machine_load_flat_cartridge(
                  machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                  cv_machine_load_flat_cartridge(
                      control, (cv_byte_span){control_cartridge, CV_CARTRIDGE_SIZE_BYTES}) ==
                      CV_STATUS_OK,
              "normal firmware lifecycle cartridges did not load");
    memset(cartridge, UINT8_C(0x3C), CV_CARTRIDGE_SIZE_BYTES);
    memset(control_cartridge, UINT8_C(0xC3), CV_CARTRIDGE_SIZE_BYTES);
    free(cartridge);
    free(control_cartridge);
    cartridge = NULL;
    control_cartridge = NULL;

    API_CHECK(cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                  profile.profile == CV_PROFILE_BASE_NTSC &&
                  profile.boot_route == CV_BOOT_NORMAL_FIRMWARE &&
                  profile.cartridge == CV_CARTRIDGE_FLAT_ROM,
              "normal firmware lifecycle lost its selected route or cartridge identity");
    API_CHECK(advance_normal_boot(machine, UINT8_C(1)) &&
                  advance_normal_boot(control, UINT8_C(1)) &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "independent copied firmware instances did not boot equally from their own source bytes");

    {
        uint8_t short_image[CV_CARTRIDGE_SIZE_BYTES] = {0};
        uint8_t oversized_image[CV_CARTRIDGE_SIZE_BYTES + 1] = {0};
        const struct refusal_case {
            cv_byte_span image;
            cv_status status;
        } cases[] = {
            {{short_image, CV_CARTRIDGE_SIZE_BYTES - 1}, CV_STATUS_CONTENT_INVALID},
            {{oversized_image, CV_CARTRIDGE_SIZE_BYTES + 1}, CV_STATUS_CONTENT_TOO_LARGE},
            {{NULL, 1}, CV_STATUS_INVALID_ARGUMENT}
        };
        size_t index;
        for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
            API_CHECK(cv_machine_load_flat_cartridge(machine, cases[index].image) ==
                          cases[index].status &&
                          same_cpu_continuation(machine, control) && same_ram(machine, control),
                      "refused normal-route cartridge replacement changed the live session");
            API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                          same_cpu_continuation(machine, control) && same_ram(machine, control),
                      "normal-route session diverged after a refused replacement");
        }
    }

    inputs.ports[0].directions = CV_DIRECTION_NORTH;
    inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
    inputs.ports[0].keypad_keys = CV_KEYPAD_1;
    inputs.ports[1].directions = CV_DIRECTION_WEST;
    inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
    inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;
    API_CHECK(cv_machine_set_controller_inputs(machine, &inputs) == CV_STATUS_OK &&
                  cv_machine_set_controller_inputs(control, &inputs) == CV_STATUS_OK &&
                  machine->controller_ports[0].directions == CV_DIRECTION_NORTH &&
                  machine->controller_ports[1].keypad_keys == CV_KEYPAD_HASH &&
                  run_ticks(machine, UINT64_C(119472)) &&
                  run_ticks(control, UINT64_C(119472)) &&
                  cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                      CV_STATUS_OK && frame.frame_number > 0 &&
                  frame.width == CV_VIDEO_WIDTH && frame.height == CV_VIDEO_HEIGHT &&
                  cv_machine_copy_audio_block(machine, samples,
                                               CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &audio) ==
                      CV_STATUS_OK && audio.sample_count > 0,
              "normal firmware route did not establish controller and ready-output state");

    API_CHECK(cv_machine_reset(machine) == CV_STATUS_OK && machine->guest_ticks == 0 &&
                  machine->pins == 0 && ram_byte(machine, UINT16_C(0x6000), UINT8_C(0xA1)) &&
                  ram_byte(machine, UINT16_C(0x6001), UINT8_C(1)) &&
                  ram_byte(machine, UINT16_C(0x6002), UINT8_C(0x31)) &&
                  ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5)) &&
                  machine->controller_ports[0].directions == 0 &&
                  machine->controller_ports[0].fire_buttons == 0 &&
                  machine->controller_ports[0].keypad_keys == 0 &&
                  machine->controller_ports[1].directions == 0 &&
                  machine->vdp.completed_frame_number == 0 &&
                  !machine->vdp.has_completed_field && !machine->psg.block_available &&
                  reset_outputs_are_not_ready(machine),
              "normal firmware reset did not retain guest RAM while clearing device/output epochs");
    API_CHECK(advance_normal_boot(machine, UINT8_C(2)),
              "normal firmware did not perform a fresh startup after its first reset");
    API_CHECK(cv_machine_reset(machine) == CV_STATUS_OK &&
                  ram_byte(machine, UINT16_C(0x6001), UINT8_C(2)) &&
                  ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5)) &&
                  reset_outputs_are_not_ready(machine) &&
                  advance_normal_boot(machine, UINT8_C(3)),
              "repeated normal firmware reset was not idempotent or restarted from retained RAM");

    API_CHECK(cv_machine_set_controller_inputs(machine, &inputs) == CV_STATUS_OK &&
                  run_ticks(machine, UINT64_C(119472)) &&
                  cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                      CV_STATUS_OK &&
                  cv_machine_copy_audio_block(machine, samples,
                                               CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &audio) ==
                      CV_STATUS_OK,
              "normal firmware replacement precondition did not establish ready output state");
    API_CHECK(read_sibling_fixture(fixture, "boot-b.bin", CV_CARTRIDGE_SIZE_BYTES,
                                   &replacement) &&
                  cv_machine_load_flat_cartridge(
                      machine, (cv_byte_span){replacement, CV_CARTRIDGE_SIZE_BYTES}) ==
                      CV_STATUS_OK,
              "opposite header cartridge replacement failed on the normal route");
    memset(replacement, UINT8_C(0x96), CV_CARTRIDGE_SIZE_BYTES);
    free(replacement);
    replacement = NULL;
    API_CHECK(zero_ram(machine) && machine->guest_ticks == 0 && machine->pins == 0 &&
                  machine->controller_ports[0].directions == 0 &&
                  machine->vdp.completed_frame_number == 0 &&
                  !machine->psg.block_available && reset_outputs_are_not_ready(machine) &&
                  cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                  profile.profile == CV_PROFILE_BASE_NTSC &&
                  profile.boot_route == CV_BOOT_NORMAL_FIRMWARE &&
                  profile.cartridge == CV_CARTRIDGE_FLAT_ROM,
              "normal-route replacement did not clear RAM/devices while retaining firmware identity");
    {
        cv_advance_result result_after_replacement;
        API_CHECK(cv_machine_advance(machine, UINT64_C(8192), &result_after_replacement) ==
                      CV_STATUS_OK && result_after_replacement.ticks_advanced == UINT64_C(8192) &&
                      result_after_replacement.cpu_state == CV_CPU_HALTED &&
                      ram_byte(machine, UINT16_C(0x6000), UINT8_C(0xA1)) &&
                      ram_byte(machine, UINT16_C(0x6001), UINT8_C(1)) &&
                      ram_byte(machine, UINT16_C(0x6002), UINT8_C(0x62)) &&
                      ram_byte(machine, UINT16_C(0x6003), UINT8_C(0xC3)) &&
                      ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5)),
                  "normal firmware replacement changed firmware identity or ignored the new header");
    }

cleanup:
    free(firmware);
    free(control_firmware);
    free(cartridge);
    free(control_cartridge);
    free(replacement);
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return result;
}

static int test_lifecycle_and_refused_outputs(const char *fixture) {
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *refused;
    cv_advance_result result = {91, (cv_advance_stop)92, (cv_cpu_state)93};
    uint8_t byte = UINT8_C(0x5A);

    cv_machine_destroy(NULL);
    REQUIRE(cv_machine_reset(NULL) == CV_STATUS_INVALID_ARGUMENT, "reset(NULL) must be refused");
    REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
            "valid create must return an owned machine");
    refused = machine;
    REQUIRE(cv_machine_create(NULL, &refused) == CV_STATUS_INVALID_ARGUMENT && refused == NULL,
            "refused create must clear only its output handle");
    REQUIRE(cv_machine_advance(machine, 127, &result) == CV_STATUS_CARTRIDGE_REQUIRED,
            "advance without content must be refused");
    REQUIRE(result.ticks_advanced == 91 && (int)result.stop_reason == 92 &&
                (int)result.cpu_state == 93,
            "refused advance must leave its result untouched");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x2000), &byte) == CV_STATUS_NOT_RAM &&
                byte == UINT8_C(0x5A),
            "refused RAM peek must leave its output untouched");
    REQUIRE(load_fixture(machine, fixture), "fixture load failed");
    REQUIRE(cv_machine_advance(machine, 0, &result) == CV_STATUS_INVALID_ARGUMENT,
            "zero tick budget must be refused");
    REQUIRE(result.ticks_advanced == 91, "invalid budget changed a refused output");
    cv_machine_destroy(machine);
    return 1;
}

static int test_identities_and_independent_fresh_ram(const char *fixture) {
    cv_machine_config config = synthetic_config();
    cv_machine *left = NULL;
    cv_machine *right = NULL;
    cv_profile_info info;
    cv_capability_mask capabilities = 0;
    cv_mutable_byte_span span;
    cv_mutable_byte_span again;
    cv_advance_result progress;
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t state_written = 0;
    uint8_t byte = 0;
    const cv_capability_mask prior_capabilities =
        CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK | CV_CAP_VIDEO_INDEXED_FRAME |
        CV_CAP_STANDARD_CONTROLLER_INPUT | CV_CAP_AUDIO_PCM_S16_MONO |
        CV_CAP_VIDEO_SPRITES | CV_CAP_VIDEO_COLLISION_STATUS |
        CV_CAP_VIDEO_GRAPHICS_II | CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE |
        CV_CAP_SAVE_STATE;
    const cv_capability_mask appended_capabilities =
        CV_CAP_RAM_WRITE | CV_CAP_VIDEO_TEXT | CV_CAP_VIDEO_MULTICOLOR | CV_CAP_MEGACART;
    cv_capability_mask without_cartridge = 0;
    const uint32_t expected_devices = CV_DEVICE_Z80A | CV_DEVICE_BASE_RAM | CV_DEVICE_VDP |
                                      CV_DEVICE_PSG | CV_DEVICE_CONTROLLER_PORT_1 |
                                      CV_DEVICE_CONTROLLER_PORT_2;

    REQUIRE(cv_machine_create(&config, &left) == CV_STATUS_OK, "left machine create failed");
    REQUIRE(cv_machine_create(&config, &right) == CV_STATUS_OK, "right machine create failed");
    REQUIRE(zero_ram(left) && zero_ram(right), "fresh instances must each start with zero RAM");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &span) == CV_STATUS_OK &&
                span.data != NULL && span.size == CV_RAM_SIZE_BYTES,
            "the system-RAM span must be the exact 1 KiB machine RAM");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &again) == CV_STATUS_OK &&
                again.data == span.data && again.size == span.size,
            "consecutive span queries must report the same borrowed pointer");
    memset(&info, 0xA5, sizeof(info));
    REQUIRE(cv_machine_get_profile_info(left, &info) == CV_STATUS_OK,
            "profile query failed");
    REQUIRE(profile_padding_is_zero(&info),
            "successful profile query left structure padding uninitialized");
    REQUIRE(info.profile == CV_PROFILE_BASE_NTSC &&
                info.boot_route == CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM &&
                info.cartridge == CV_CARTRIDGE_NONE &&
                info.guest_time_unit == CV_TIME_UNIT_CPU_T_STATE &&
                info.ticks_per_second_numerator == UINT64_C(3579545) &&
                info.ticks_per_second_denominator == UINT64_C(1) &&
                info.max_advance_ticks == UINT64_C(1000000) &&
                info.hardware_devices == expected_devices &&
                info.cartridge_size_bytes == 0,
            "profile query must identify only the selected model and its physical inventory");
    REQUIRE(cv_machine_get_capabilities(left, &capabilities) == CV_STATUS_OK &&
                (capabilities & prior_capabilities) == prior_capabilities &&
                (capabilities & appended_capabilities) == appended_capabilities,
            "capabilities must include the known contracts and every appended bit");
    REQUIRE((capabilities & ~appended_capabilities) == prior_capabilities,
            "appended capabilities must not change the prior capability bits");
    REQUIRE(CV_CAP_VIDEO_TEXT == UINT64_C(2048) && CV_CAP_VIDEO_MULTICOLOR == UINT64_C(4096),
            "Text and Multicolor capabilities must be bits 11 and 12");
    REQUIRE(CV_BEHAVIOR_REVISION == 4, "behavior revision must be 4");
    without_cartridge = capabilities;
    REQUIRE(load_fixture(left, fixture) && run_to_marker(left),
            "left guest failed to run independently");
    REQUIRE(cv_machine_get_capabilities(left, &capabilities) == CV_STATUS_OK &&
                capabilities == without_cartridge,
            "a loaded cartridge must not change the capability mask");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &again) == CV_STATUS_OK &&
                again.data == span.data,
            "advance, load and run must not move the borrowed RAM span");
    span.data[0] = UINT8_C(0x5A);
    span.data[CV_RAM_SIZE_BYTES - 1] = UINT8_C(0xA5);
    REQUIRE(cv_machine_peek_ram(left, UINT16_C(0x6000), &byte) == CV_STATUS_OK &&
                byte == UINT8_C(0x5A) &&
                cv_machine_peek_ram(left, UINT16_C(0x63FF), &byte) == CV_STATUS_OK &&
                byte == UINT8_C(0xA5),
            "a span write must be visible through the guest RAM window");
    REQUIRE(cv_machine_get_state_size(left, &state_size) == CV_STATUS_OK && state_size > 0,
            "state size query failed");
    state = (uint8_t *)malloc(state_size);
    REQUIRE(state != NULL, "could not allocate a state buffer");
    REQUIRE(cv_machine_save_state(left, state, state_size, &state_written) == CV_STATUS_OK &&
                state_written == state_size,
            "state save failed");
    span.data[0] = UINT8_C(0x11);
    span.data[CV_RAM_SIZE_BYTES - 1] = UINT8_C(0x22);
    REQUIRE(cv_machine_load_state(left, state, state_size) == CV_STATUS_OK,
            "state load failed");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &again) == CV_STATUS_OK &&
                again.data == span.data,
            "a state load must not move the borrowed RAM span");
    REQUIRE(cv_machine_peek_ram(left, UINT16_C(0x6000), &byte) == CV_STATUS_OK &&
                byte == UINT8_C(0x5A) &&
                cv_machine_peek_ram(left, UINT16_C(0x63FF), &byte) == CV_STATUS_OK &&
                byte == UINT8_C(0xA5),
            "a state save must capture a span write");
    free(state);
    state = NULL;
    REQUIRE(cv_machine_reset(left) == CV_STATUS_OK, "reset failed");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &again) == CV_STATUS_OK &&
                again.data == span.data,
            "reset must not move the borrowed RAM span");
    REQUIRE(load_fixture(left, fixture), "cartridge replacement failed");
    REQUIRE(cv_machine_get_memory_span(left, CV_MEMORY_SYSTEM_RAM, &again) == CV_STATUS_OK &&
                again.data == span.data,
            "cartridge replacement must not move the borrowed RAM span");
    REQUIRE(zero_ram(right), "guest execution on one machine changed another machine's RAM");
    cv_machine_destroy(left);
    cv_machine_destroy(right);
    return 1;
}

static int test_copy_reset_and_replacement(const char *fixture) {
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    uint8_t *caller_bytes = NULL;
    uint8_t *replacement = NULL;
    unsigned int ticks;
    uint8_t marker = 0;
    cv_profile_info info;
    cv_advance_result result;

    REQUIRE(read_fixture(fixture, &caller_bytes), "fixture read failed");
    REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK, "machine create failed");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){caller_bytes, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "cartridge load failed");
    memset(caller_bytes, 0, CV_CARTRIDGE_SIZE_BYTES);
    free(caller_bytes);
    caller_bytes = NULL;

    for (ticks = 0; ticks < 512; ++ticks) {
        REQUIRE(cv_machine_advance(machine, 1, &result) == CV_STATUS_OK &&
                    result.ticks_advanced == 1,
                "one-tick execution did not progress exactly once");
        REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6080), &marker) == CV_STATUS_OK,
                "RAM query failed while locating reset point");
        if (marker == UINT8_C(0x37)) break;
    }
    REQUIRE(marker == UINT8_C(0x37), "machine did not execute copied cartridge bytes");
    REQUIRE(ram_byte(machine, UINT16_C(0x60FF), 0), "test reset point was past completion");
    REQUIRE(machine->guest_ticks > 0, "test did not advance guest time before reset");
    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK, "machine reset failed");
    REQUIRE(machine->guest_ticks == 0 && machine->pins == 0,
            "reset must clear elapsed guest ticks and pending bus state");
    REQUIRE(cv_machine_advance(machine, 1, &result) == CV_STATUS_OK &&
                result.ticks_advanced == 1 && machine->guest_ticks == 1 &&
                Z80_GET_ADDR(machine->pins) == 0 &&
                (machine->pins & (Z80_M1 | Z80_MREQ | Z80_RD)) ==
                    (Z80_M1 | Z80_MREQ | Z80_RD),
            "first tick after reset must fetch the shim reset vector at address zero");
    REQUIRE(ram_byte(machine, UINT16_C(0x6080), UINT8_C(0x37)) &&
                ram_byte(machine, UINT16_C(0x60FF), 0),
            "reset must preserve RAM without completing the old session");
    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.cartridge == CV_CARTRIDGE_FLAT_ROM,
            "reset must preserve accepted content");
    REQUIRE(run_to_marker(machine), "reset did not restart through the selected route");
    REQUIRE(ram_byte(machine, UINT16_C(0x6080), UINT8_C(0x37)) &&
                ram_byte(machine, UINT16_C(0x7C81), UINT8_C(0xC4)) &&
                ram_byte(machine, UINT16_C(0x6082), UINT8_C(0x6D)) &&
                ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5)),
            "reset run did not reproduce instruction-derived RAM values");

    replacement = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    REQUIRE(replacement != NULL, "replacement allocation failed");
    replacement[0] = UINT8_C(0x76); /* New guest halts before writing old markers. */
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){replacement, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "replacement cartridge load failed");
    free(replacement);
    REQUIRE(zero_ram(machine) && machine->guest_ticks == 0 && machine->pins == 0,
            "successful replacement must begin a zero-RAM, reset-time session");
    REQUIRE(cv_machine_advance(machine, 1, &result) == CV_STATUS_OK &&
                result.ticks_advanced == 1 && Z80_GET_ADDR(machine->pins) == 0 &&
                (machine->pins & (Z80_M1 | Z80_MREQ | Z80_RD)) ==
                    (Z80_M1 | Z80_MREQ | Z80_RD),
            "replacement must restart by fetching the shim at address zero");
    REQUIRE(cv_machine_advance(machine, 127, &result) == CV_STATUS_OK &&
                result.ticks_advanced == 127 && result.cpu_state == CV_CPU_HALTED,
            "replacement content did not start at the reset route");
    REQUIRE(ram_byte(machine, UINT16_C(0x60FF), 0),
            "old content marker leaked into the replacement session");
    cv_machine_destroy(machine);
    return 1;
}

static int run_ticks(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    return cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK &&
           result.ticks_advanced == ticks && result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED;
}

static int same_cpu_without_time(const cv_machine *left, const cv_machine *right) {
    const z80_t *a = &left->cpu;
    const z80_t *b = &right->cpu;
    return a->pc == b->pc && a->step == b->step && a->addr == b->addr &&
           a->pins == b->pins && a->int_bits == b->int_bits && a->af == b->af &&
           a->bc == b->bc && a->de == b->de && a->hl == b->hl && a->ix == b->ix &&
           a->iy == b->iy && a->wz == b->wz && a->sp == b->sp && a->ir == b->ir &&
           a->af2 == b->af2 && a->bc2 == b->bc2 && a->de2 == b->de2 && a->hl2 == b->hl2 &&
           a->im == b->im && a->iff1 == b->iff1 && a->iff2 == b->iff2 &&
           left->pins == right->pins && same_ram(left, right);
}

static uint64_t api_service_io(cv_machine *machine, uint16_t port, uint8_t value) {
    const uint64_t control = Z80_IORQ | Z80_WR;
    uint64_t serviced;
    (void)cv_bus_service(machine, 0);
    serviced = cv_bus_service(machine, Z80_MAKE_PINS(control, port, value));
    (void)cv_bus_service(machine, 0);
    return serviced;
}

static void api_write_vdp_register(cv_machine *machine, uint8_t index, uint8_t value) {
    (void)api_service_io(machine, UINT16_C(0x00A1), value);
    (void)api_service_io(machine, UINT16_C(0x00A1),
                         (uint8_t)(UINT8_C(0x80) | (index & UINT8_C(0x07))));
}

static int test_video_status_query(const char *fixture) {
    int result = 1;
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    cv_video_status_info info;
    cv_video_status_info second;
    cv_video_status_info canary;
    cv_video_status_info canary_before;
    cv_video_frame_info frame;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];

    API_CHECK(cv_machine_create(&config, &machine) == CV_STATUS_OK &&
                  cv_machine_create(&config, &control) == CV_STATUS_OK,
              "could not create video-status machines");
    API_CHECK(load_fixture(machine, fixture) && load_fixture(control, fixture),
              "could not load the video-status fixture");

    memset(&canary, 0xA5, sizeof(canary));
    memcpy(&canary_before, &canary, sizeof(canary));
    API_CHECK(cv_machine_get_video_status(NULL, &canary) == CV_STATUS_INVALID_ARGUMENT &&
                  memcmp(&canary, &canary_before, sizeof(canary)) == 0,
              "NULL machine query changed its caller output");
    API_CHECK(cv_machine_get_video_status(machine, NULL) == CV_STATUS_INVALID_ARGUMENT,
              "query with no output pointer must be refused");
    API_CHECK(cv_machine_get_video_status(machine, &canary) == CV_STATUS_VIDEO_NOT_READY &&
                  memcmp(&canary, &canary_before, sizeof(canary)) == 0,
              "not-ready query changed its caller output");

    API_CHECK(run_ticks(machine, 59736) && run_ticks(control, 59736),
              "could not complete the first field");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 1 &&
                  info.latched_mode == CV_VIDEO_MODE_GRAPHICS_I &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_NONE &&
                  info.frame_number == 1 && info.completed_at_tick == 59736,
              "first supported field status is wrong");
    API_CHECK(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                  CV_STATUS_OK &&
                  frame.frame_number == info.frame_number &&
                  frame.completed_at_tick == info.completed_at_tick,
              "query and frame metadata disagree for the supported field");
    API_CHECK(cv_machine_get_video_status(machine, &second) == CV_STATUS_OK &&
                  memcmp(&info, &second, sizeof(info)) == 0,
              "consecutive query calls disagree");
    API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "querying changed the machine continuation");
    cv_machine_destroy(control);
    control = NULL;

    api_write_vdp_register(machine, 1, UINT8_C(0x50)); /* Text plus display on. */
    API_CHECK(run_ticks(machine, 59735), "Text field did not complete");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 1 &&
                  info.latched_mode == CV_VIDEO_MODE_TEXT &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_NONE &&
                  info.frame_number == 2 && info.completed_at_tick == 119472,
              "Text field status is wrong");
    API_CHECK(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                  CV_STATUS_OK &&
                  frame.frame_number == 2,
              "Text field must publish a frame");

    api_write_vdp_register(machine, 1, UINT8_C(0x48)); /* Multicolor plus display on. */
    API_CHECK(run_ticks(machine, 59736), "Multicolor field did not complete");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 1 &&
                  info.latched_mode == CV_VIDEO_MODE_MULTICOLOR &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_NONE,
              "Multicolor field status is wrong");
    API_CHECK(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) ==
                  CV_STATUS_OK &&
                  frame.frame_number == info.frame_number,
              "Multicolor field must publish a frame");

    api_write_vdp_register(machine, 1, UINT8_C(0x00)); /* Graphics I, display off. */
    api_write_vdp_register(machine, 0, UINT8_C(0x01)); /* External video. */
    API_CHECK(run_ticks(machine, 59736), "external-video field did not complete");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 0 &&
                  info.latched_mode == CV_VIDEO_MODE_GRAPHICS_I &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_EXTERNAL_VIDEO,
              "external-video refusal status is wrong");

    api_write_vdp_register(machine, 0, UINT8_C(0x00));
    api_write_vdp_register(machine, 1, UINT8_C(0x18)); /* R1 bits 3 and 4: illegal. */
    API_CHECK(run_ticks(machine, 59736), "illegal-mode field did not complete");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 0 &&
                  info.latched_mode == CV_VIDEO_MODE_ILLEGAL &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_ILLEGAL_MODE,
              "illegal-mode refusal status is wrong");

    api_write_vdp_register(machine, 0, UINT8_C(0x01));
    api_write_vdp_register(machine, 1, UINT8_C(0x50)); /* Text plus external video. */
    API_CHECK(run_ticks(machine, 59736), "mixed-mode field did not complete");
    API_CHECK(cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
                  info.supported == 0 &&
                  info.latched_mode == CV_VIDEO_MODE_TEXT &&
                  info.refusal_reason == CV_VIDEO_REFUSAL_EXTERNAL_VIDEO,
              "Text plus external video must report external video");
    API_CHECK(cv_machine_get_video_status(machine, &second) == CV_STATUS_OK &&
                  memcmp(&info, &second, sizeof(info)) == 0,
              "consecutive refusal queries disagree");

cleanup:
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return result;
}

static int test_refusal_transactionality(const char *fixture) {
    int result = 1;
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    uint8_t tiny[2] = {UINT8_C(0xA1), UINT8_C(0xB2)};
    static const size_t extents[] = {
        0, 1, 32767, 32769, SIZE_MAX
    };
    cv_profile_info profile;
    uint8_t profile_before[sizeof(profile)];
    cv_capability_mask capabilities = UINT64_C(0x12345678);
    uint8_t byte = UINT8_C(0x5A);
    size_t index;

    API_CHECK(cv_machine_create(&config, &machine) == CV_STATUS_OK &&
                  cv_machine_create(&config, &control) == CV_STATUS_OK,
              "could not create paired refusal test machines");
    API_CHECK(load_fixture(machine, fixture) && load_fixture(control, fixture) &&
                  run_ticks(machine, 37) && run_ticks(control, 37),
              "could not prepare equal live sessions for refusal checks");

    for (index = 0; index < sizeof(extents) / sizeof(extents[0]); ++index) {
        const cv_byte_span span = {tiny, extents[index]};
        const cv_status expected = extents[index] > CV_CARTRIDGE_SIZE_BYTES
                                       ? CV_STATUS_CONTENT_TOO_LARGE
                                       : CV_STATUS_CONTENT_INVALID;
        cv_status actual = cv_machine_load_flat_cartridge(machine, span);
        API_CHECK(actual == expected,
                  "cartridge extent refusal returned the wrong documented status");
        API_CHECK(same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "refused cartridge extent changed the live session");
        API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                      same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "session continuation diverged after a refused cartridge extent");
    }
    API_CHECK(cv_machine_load_flat_cartridge(machine, (cv_byte_span){NULL, 0}) ==
                  CV_STATUS_CONTENT_INVALID &&
                  cv_machine_load_flat_cartridge(machine, (cv_byte_span){NULL, 32768}) ==
                      CV_STATUS_INVALID_ARGUMENT &&
                  cv_machine_load_flat_cartridge(NULL,
                                                  (cv_byte_span){tiny, CV_CARTRIDGE_SIZE_BYTES}) ==
                      CV_STATUS_INVALID_ARGUMENT,
              "empty spans, exact-size null data and null-machine loads returned wrong statuses");
    API_CHECK(same_cpu_continuation(machine, control) && same_ram(machine, control),
              "null/span mismatch refusals changed the live session");
    API_CHECK(cv_machine_load_flat_cartridge(machine, (cv_byte_span){NULL, 1}) ==
                  CV_STATUS_INVALID_ARGUMENT,
              "nonempty span with NULL data must be refused as invalid argument");
    API_CHECK(load_fixture(machine, fixture),
              "successful exact-size replacement must remain available after refusals");
    API_CHECK(zero_ram(machine) && machine->guest_ticks == 0,
              "successful replacement did not start a fresh zero-RAM session");

    memset(&profile, 0xA5, sizeof(profile));
    memcpy(profile_before, &profile, sizeof(profile));
    API_CHECK(cv_machine_get_profile_info(NULL, &profile) == CV_STATUS_INVALID_ARGUMENT &&
                  memcmp(&profile, profile_before, sizeof(profile)) == 0,
              "refused profile query changed its caller output");
    API_CHECK(cv_machine_get_profile_info(machine, NULL) == CV_STATUS_INVALID_ARGUMENT,
              "profile query with no output pointer must be refused");
    API_CHECK(cv_machine_get_capabilities(NULL, &capabilities) == CV_STATUS_INVALID_ARGUMENT &&
                  capabilities == UINT64_C(0x12345678),
              "refused capability query changed its caller output");
    API_CHECK(cv_machine_get_capabilities(machine, NULL) == CV_STATUS_INVALID_ARGUMENT,
              "capability query with no output pointer must be refused");
    {
        uint8_t sentinel = UINT8_C(0x5A);
        cv_mutable_byte_span span;
        cv_mutable_byte_span span_before;
        span.data = &sentinel;
        span.size = 7;
        span_before = span;
        API_CHECK(cv_machine_get_memory_span(NULL, CV_MEMORY_SYSTEM_RAM, &span) ==
                      CV_STATUS_INVALID_ARGUMENT &&
                      memcmp(&span, &span_before, sizeof(span)) == 0,
                  "RAM span query on a NULL machine changed its output");
        API_CHECK(cv_machine_get_memory_span(machine, CV_MEMORY_SYSTEM_RAM, NULL) ==
                      CV_STATUS_INVALID_ARGUMENT,
                  "RAM span query with no output pointer must be refused");
        API_CHECK(cv_machine_get_memory_span(machine, (cv_memory_region)7, &span) ==
                      CV_STATUS_INVALID_ARGUMENT &&
                      memcmp(&span, &span_before, sizeof(span)) == 0,
                  "an unknown memory region changed its output");
    }
    API_CHECK(cv_machine_peek_ram(NULL, UINT16_C(0x6000), &byte) ==
                  CV_STATUS_INVALID_ARGUMENT && byte == UINT8_C(0x5A),
              "RAM peek on a NULL machine changed its output sentinel");
    API_CHECK(cv_machine_peek_ram(machine, UINT16_C(0x6000), NULL) ==
                  CV_STATUS_INVALID_ARGUMENT,
              "RAM peek with no output pointer must be refused");
    API_CHECK(cv_machine_peek_ram(machine, UINT16_C(0x5FFF), &byte) == CV_STATUS_NOT_RAM &&
                  byte == UINT8_C(0x5A),
              "RAM peek below the RAM map changed its output sentinel");
    API_CHECK(cv_machine_peek_ram(machine, UINT16_C(0x8000), &byte) == CV_STATUS_NOT_RAM &&
                  byte == UINT8_C(0x5A),
              "RAM peek above the RAM map changed its output sentinel");
    API_CHECK(cv_machine_advance(machine, 1, NULL) == CV_STATUS_INVALID_ARGUMENT,
              "advance with no result pointer must be refused");
    API_CHECK(same_ram(machine, control),
              "query refusals or missing result output changed live RAM");
    API_CHECK(test_video_status_query(fixture),
              "video-status query contract failed");
    puts("EVIDENCE api.refusal_transaction:passed");

cleanup:
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return result;
}

static int normal_firmware_copy_status(int *actual_status, cv_boot_route *actual_route) {
    uint8_t firmware[CV_FIRMWARE_SIZE_BYTES] = {0};
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_profile_info info;
    cv_status status;

    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){firmware, sizeof(firmware)};
    status = cv_machine_create(&config, &machine);
    *actual_status = (int)status;
    if (status != CV_STATUS_OK || machine == NULL) {
        cv_machine_destroy(machine);
        return 0;
    }
    status = cv_machine_get_profile_info(machine, &info);
    *actual_route = status == CV_STATUS_OK ? info.boot_route : (cv_boot_route)-1;
    cv_machine_destroy(machine);
    return status == CV_STATUS_OK && *actual_route == CV_BOOT_NORMAL_FIRMWARE;
}

static int test_normal_firmware_copy(void) {
    int actual_status = -1;
    cv_boot_route actual_route = (cv_boot_route)-1;
    if (!normal_firmware_copy_status(&actual_status, &actual_route)) {
        fprintf(stderr, "normal firmware create expected status %d and route %d, got %d and %d\n",
                CV_STATUS_OK, CV_BOOT_NORMAL_FIRMWARE, actual_status, actual_route);
        return 0;
    }
    puts("EVIDENCE boot.normal_copy:passed");
    return 1;
}

static int profile_matches(const cv_profile_info *info, cv_boot_route route) {
    return info->profile == CV_PROFILE_BASE_NTSC && info->boot_route == route &&
           info->cartridge == CV_CARTRIDGE_NONE &&
           info->guest_time_unit == CV_TIME_UNIT_CPU_T_STATE &&
           info->ticks_per_second_numerator == UINT64_C(3579545) &&
           info->ticks_per_second_denominator == UINT64_C(1) &&
           info->max_advance_ticks == CV_MAX_ADVANCE_TICKS &&
           info->hardware_devices == (CV_DEVICE_Z80A | CV_DEVICE_BASE_RAM | CV_DEVICE_VDP |
                                      CV_DEVICE_PSG | CV_DEVICE_CONTROLLER_PORT_1 |
                                      CV_DEVICE_CONTROLLER_PORT_2) &&
           info->cartridge_size_bytes == 0;
}

static int test_normal_boot_refusals(const char *fixture) {
    int result = 1;
    cv_machine_config base = synthetic_config();
    uint8_t exact_zero[CV_FIRMWARE_SIZE_BYTES] = {0};
    uint8_t exact_arbitrary[CV_FIRMWARE_SIZE_BYTES];
    uint8_t exact_loop[CV_FIRMWARE_SIZE_BYTES] = {UINT8_C(0xC3), 0, 0};
    struct create_case {
        const char *name;
        cv_profile_id profile;
        cv_boot_route route;
        cv_byte_span firmware;
        cv_status expected;
    } cases[] = {
        {"null nonempty span beats profile", (cv_profile_id)99, (cv_boot_route)99,
         {NULL, 1}, CV_STATUS_INVALID_ARGUMENT},
        {"unsupported profile beats route and size", (cv_profile_id)99,
         (cv_boot_route)99, {exact_zero, 1}, CV_STATUS_UNSUPPORTED_PROFILE},
        {"normal route null empty span", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {NULL, 0}, CV_STATUS_FIRMWARE_REQUIRED},
        {"normal route nonnull empty span", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {exact_zero, 0}, CV_STATUS_FIRMWARE_REQUIRED},
        {"normal route size one", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {exact_zero, 1}, CV_STATUS_CONTENT_INVALID},
        {"normal route size 8191", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {exact_zero, CV_FIRMWARE_SIZE_BYTES - 1}, CV_STATUS_CONTENT_INVALID},
        {"normal route size 8193", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {exact_zero, CV_FIRMWARE_SIZE_BYTES + 1}, CV_STATUS_CONTENT_TOO_LARGE},
        {"normal route SIZE_MAX", CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
         {exact_zero, SIZE_MAX}, CV_STATUS_CONTENT_TOO_LARGE},
        {"synthetic route nonempty span", CV_PROFILE_BASE_NTSC,
         CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM, {exact_zero, 1},
         CV_STATUS_UNSUPPORTED_BOOT_ROUTE},
        {"unknown route empty span", CV_PROFILE_BASE_NTSC, (cv_boot_route)99,
         {NULL, 0}, CV_STATUS_UNSUPPORTED_BOOT_ROUTE},
        {"unknown route exact span", CV_PROFILE_BASE_NTSC, (cv_boot_route)99,
         {exact_zero, CV_FIRMWARE_SIZE_BYTES}, CV_STATUS_UNSUPPORTED_BOOT_ROUTE}
    };
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    cv_machine *out = NULL;
    cv_machine *normal_a = NULL;
    cv_machine *normal_b = NULL;
    size_t index;

    memset(exact_arbitrary, UINT8_C(0xA7), sizeof(exact_arbitrary));
    exact_arbitrary[17] = UINT8_C(0x00);
    exact_arbitrary[4096] = UINT8_C(0xFF);

    API_CHECK(cv_machine_create(&base, &machine) == CV_STATUS_OK &&
                  cv_machine_create(&base, &control) == CV_STATUS_OK &&
                  load_fixture(machine, fixture) && load_fixture(control, fixture) &&
                  run_ticks(machine, 37) && run_ticks(control, 37),
              "could not prepare paired sessions for boot admission cases");

    out = machine;
    API_CHECK(cv_machine_create(NULL, &out) == CV_STATUS_INVALID_ARGUMENT && out == NULL,
              "refused NULL config did not clear the valid create output");
    API_CHECK(cv_machine_create(&base, NULL) == CV_STATUS_INVALID_ARGUMENT,
              "create with no output pointer must be refused");
    API_CHECK(same_cpu_continuation(machine, control) && same_ram(machine, control),
              "null argument refusals changed an existing machine session");
    API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "sessions could not continue after null argument refusals");

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        cv_machine_config config = {cases[index].profile, cases[index].route,
                                    cases[index].firmware};
        cv_status actual;
        int output_was_null;
        out = machine;
        actual = cv_machine_create(&config, &out);
        output_was_null = out == NULL;
        if (out != NULL && out != machine && out != control) cv_machine_destroy(out);
        out = NULL;
        if (actual != cases[index].expected || !output_was_null) {
            fprintf(stderr, "create case '%s' expected status %d and NULL output, got %d\n",
                    cases[index].name, cases[index].expected, actual);
            API_CHECK(0, "create admission case returned the wrong status or output handle");
        }
        API_CHECK(same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "refused create changed an existing machine session");
        API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                      same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "sessions diverged after refused create");
    }

    {
        const struct {
            const char *name;
            const uint8_t *data;
        } accepted[] = {
            {"all-zero firmware", exact_zero},
            {"arbitrary firmware", exact_arbitrary},
            {"reset-loop firmware", exact_loop}
        };
        for (index = 0; index < sizeof(accepted) / sizeof(accepted[0]); ++index) {
            cv_machine_config config = {CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE,
                                        {accepted[index].data, CV_FIRMWARE_SIZE_BYTES}};
            cv_profile_info info;
            out = NULL;
            API_CHECK(cv_machine_create(&config, &out) == CV_STATUS_OK && out != NULL,
                      accepted[index].name);
            API_CHECK(cv_machine_get_profile_info(out, &info) == CV_STATUS_OK &&
                          profile_matches(&info, CV_BOOT_NORMAL_FIRMWARE),
                      "exact normal firmware create reported incorrect named metadata");
            if (index == 0) {
                normal_a = out;
                out = NULL;
            } else if (index == 1) {
                normal_b = out;
                out = NULL;
            } else {
                cv_machine_destroy(out);
                out = NULL;
            }
        }
        API_CHECK(normal_a != NULL && normal_b != NULL && normal_a != normal_b,
                  "repeated exact creates did not return independent live handles");
        cv_machine_destroy(normal_a);
        normal_a = NULL;
        {
            cv_profile_info info;
            API_CHECK(cv_machine_get_profile_info(normal_b, &info) == CV_STATUS_OK &&
                          profile_matches(&info, CV_BOOT_NORMAL_FIRMWARE),
                      "destroying one exact create invalidated the other handle");
        }
        cv_machine_destroy(normal_b);
        normal_b = NULL;
        cv_machine_destroy(NULL);
    }

    {
        cv_profile_info info;
        out = NULL;
        API_CHECK(cv_machine_create(&base, &out) == CV_STATUS_OK && out != NULL &&
                      cv_machine_get_profile_info(out, &info) == CV_STATUS_OK &&
                      profile_matches(&info, CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM),
                  "empty synthetic-route create lost its distinct route identity");
        cv_machine_destroy(out);
        out = NULL;
    }
    puts("EVIDENCE boot.firmware_refusals:passed");

cleanup:
    if (out != NULL && out != machine && out != control) cv_machine_destroy(out);
    cv_machine_destroy(normal_a);
    cv_machine_destroy(normal_b);
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return result;
}

static int test_advance_boundaries_and_overflow(const char *fixture) {
    int result = 1;
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    uint64_t invalid_budgets[] = {0, UINT64_C(1000001), UINT64_MAX};
    size_t index;
    cv_advance_result output;
    const cv_advance_result sentinel = {91, (cv_advance_stop)92, (cv_cpu_state)93};
    uint64_t before;

    API_CHECK(cv_machine_create(&config, &machine) == CV_STATUS_OK &&
                  cv_machine_create(&config, &control) == CV_STATUS_OK &&
                  load_fixture(machine, fixture) && load_fixture(control, fixture) &&
                  run_ticks(machine, 19) && run_ticks(control, 19),
              "could not prepare equal sessions for advance boundary checks");
    output = sentinel;
    API_CHECK(cv_machine_advance(NULL, 1, &output) == CV_STATUS_INVALID_ARGUMENT &&
                  output.ticks_advanced == sentinel.ticks_advanced &&
                  output.stop_reason == sentinel.stop_reason &&
                  output.cpu_state == sentinel.cpu_state,
              "advance on NULL machine changed its caller output");
    API_CHECK(cv_machine_advance(machine, 1, NULL) == CV_STATUS_INVALID_ARGUMENT &&
                  same_cpu_continuation(machine, control),
              "advance with NULL output changed the active session");

    for (index = 0; index < sizeof(invalid_budgets) / sizeof(invalid_budgets[0]); ++index) {
        output = sentinel;
        API_CHECK(cv_machine_advance(machine, invalid_budgets[index], &output) ==
                      CV_STATUS_INVALID_ARGUMENT,
                  "zero, above-maximum or UINT64_MAX guest budget was not refused");
        API_CHECK(output.ticks_advanced == sentinel.ticks_advanced &&
                      output.stop_reason == sentinel.stop_reason &&
                      output.cpu_state == sentinel.cpu_state,
                  "invalid advance changed its caller output sentinel");
        API_CHECK(same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "invalid advance mutated machine state or guest time");
        API_CHECK(run_ticks(machine, 1) && run_ticks(control, 1) &&
                      same_cpu_continuation(machine, control) && same_ram(machine, control),
                  "continued execution diverged after an invalid budget refusal");
    }

    before = machine->guest_ticks;
    API_CHECK(cv_machine_advance(machine, 1, &output) == CV_STATUS_OK &&
                  output.ticks_advanced == 1 &&
                  output.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
                  machine->guest_ticks == before + 1,
              "minimum one-tick guest budget was not accepted exactly");
    API_CHECK(cv_machine_advance(control, 1, &output) == CV_STATUS_OK &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "one-tick accepted work diverged between control machines");
    before = machine->guest_ticks;
    API_CHECK(cv_machine_advance(machine, CV_MAX_ADVANCE_TICKS, &output) == CV_STATUS_OK &&
                  output.ticks_advanced == CV_MAX_ADVANCE_TICKS &&
                  output.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
                  machine->guest_ticks == before + CV_MAX_ADVANCE_TICKS,
              "maximum accepted guest budget was not fully accounted");
    API_CHECK(cv_machine_advance(control, CV_MAX_ADVANCE_TICKS, &output) == CV_STATUS_OK &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "maximum accepted guest work diverged between control machines");

    cv_test_set_guest_ticks(machine, UINT64_MAX - UINT64_C(5));
    output = sentinel;
    API_CHECK(cv_machine_advance(machine, 10, &output) == CV_STATUS_TIME_OVERFLOW,
              "cumulative guest-time overflow returned the wrong refusal");
    API_CHECK(output.ticks_advanced == sentinel.ticks_advanced &&
                  output.stop_reason == sentinel.stop_reason &&
                  output.cpu_state == sentinel.cpu_state &&
                  machine->guest_ticks == UINT64_MAX - UINT64_C(5),
              "overflow refusal changed guest time or the result sentinel");
    API_CHECK(same_cpu_without_time(machine, control),
              "overflow refusal ticked CPU or changed RAM before it returned");
    API_CHECK(cv_machine_reset(machine) == CV_STATUS_OK &&
                  cv_machine_reset(control) == CV_STATUS_OK &&
                  same_cpu_continuation(machine, control) &&
                  run_ticks(machine, 127) && run_ticks(control, 127) &&
                  same_cpu_continuation(machine, control) && same_ram(machine, control),
              "reset did not clear overflow time and restore equal continuation behavior");
    puts("EVIDENCE advance.boundaries_overflow:passed");

cleanup:
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return result;
}

static int test_guest_loop_and_halt_are_not_completion(void) {
    int result = 1;
    cv_machine_config config = synthetic_config();
    cv_machine *loop = NULL;
    cv_machine *halt = NULL;
    uint8_t *loop_cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t *halt_cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_advance_result loop_result;
    cv_advance_result halt_result;
    uint8_t loop_marker = UINT8_C(0xFF);
    uint8_t halt_marker = UINT8_C(0xFF);

    API_CHECK(loop_cart != NULL && halt_cart != NULL,
              "could not allocate bounded loop/HALT cartridges");
    loop_cart[0] = UINT8_C(0xC3); /* JP $8000: bounded intentional loop */
    loop_cart[1] = UINT8_C(0x00);
    loop_cart[2] = UINT8_C(0x80);
    halt_cart[0] = UINT8_C(0x76); /* HALT without a semantic marker */
    API_CHECK(cv_machine_create(&config, &loop) == CV_STATUS_OK &&
                  cv_machine_create(&config, &halt) == CV_STATUS_OK &&
                  cv_machine_load_flat_cartridge(
                      loop, (cv_byte_span){loop_cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                  cv_machine_load_flat_cartridge(
                      halt, (cv_byte_span){halt_cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
              "could not start bounded loop and HALT guests");
    API_CHECK(cv_machine_advance(loop, 1000, &loop_result) == CV_STATUS_OK &&
                  cv_machine_advance(halt, 1000, &halt_result) == CV_STATUS_OK,
              "bounded loop or HALT guest did not consume its requested budget");
    API_CHECK(loop_result.ticks_advanced == 1000 &&
                  loop_result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
                  loop_result.cpu_state == CV_CPU_RUNNING &&
                  halt_result.ticks_advanced == 1000 &&
                  halt_result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
                  halt_result.cpu_state == CV_CPU_HALTED,
              "guest loop/HALT must report generic budget stop and separate CPU state");
    API_CHECK(cv_machine_peek_ram(loop, UINT16_C(0x60FF), &loop_marker) == CV_STATUS_OK &&
                  cv_machine_peek_ram(halt, UINT16_C(0x60FF), &halt_marker) == CV_STATUS_OK &&
                  loop_marker == 0 && halt_marker == 0,
              "bounded loop or HALT without the consumer marker was mistaken for completion");
    puts("EVIDENCE guest.exhaustion:passed");

cleanup:
    cv_machine_destroy(loop);
    cv_machine_destroy(halt);
    free(loop_cart);
    free(halt_cart);
    return result;
}

static int test_split_and_interleaved_continuation(const char *fixture) {
    cv_machine_config config = synthetic_config();
    cv_machine *whole = NULL;
    cv_machine *split = NULL;
    cv_machine *first = NULL;
    cv_machine *second = NULL;
    cv_advance_result whole_result;
    cv_advance_result split_result;

    REQUIRE(cv_machine_create(&config, &whole) == CV_STATUS_OK &&
                cv_machine_create(&config, &split) == CV_STATUS_OK &&
                cv_machine_create(&config, &first) == CV_STATUS_OK &&
                cv_machine_create(&config, &second) == CV_STATUS_OK,
            "continuation machines could not be created");
    REQUIRE(load_fixture(whole, fixture) && load_fixture(split, fixture) &&
                load_fixture(first, fixture) && load_fixture(second, fixture),
            "continuation fixture loads failed");
    REQUIRE(run_ticks(whole, 2048), "whole advance failed");
    REQUIRE(run_ticks(split, 123) && run_ticks(split, 777) && run_ticks(split, 1148),
            "split advances failed");
    REQUIRE(same_ram(whole, split) && same_cpu_continuation(whole, split),
            "split and whole advances diverged at equal CPU ticks");
    REQUIRE(cv_machine_advance(whole, 1, &whole_result) == CV_STATUS_OK &&
                cv_machine_advance(split, 1, &split_result) == CV_STATUS_OK &&
                whole_result.cpu_state == split_result.cpu_state,
            "split and whole advances diverged in CPU continuation state");
    cv_machine_reset(whole);
    cv_machine_reset(split);
    cv_machine_reset(first);
    cv_machine_reset(second);
    REQUIRE(load_fixture(whole, fixture) && load_fixture(split, fixture) &&
                load_fixture(first, fixture) && load_fixture(second, fixture),
            "continuation reset/reload failed");
    REQUIRE(run_ticks(whole, 2048), "reference continuation failed");
    for (unsigned int step = 0; step < 8; ++step) {
        REQUIRE(run_ticks(first, 256) && run_ticks(second, 256),
                "interleaved machine advance failed");
    }
    REQUIRE(same_ram(whole, first) && same_ram(first, second) &&
                same_cpu_continuation(whole, first) && same_cpu_continuation(first, second),
            "interleaved machines did not retain independent equal-tick state");
    REQUIRE(cv_machine_advance(whole, 1, &whole_result) == CV_STATUS_OK &&
                cv_machine_advance(first, 1, &split_result) == CV_STATUS_OK &&
                whole_result.cpu_state == split_result.cpu_state,
            "interleaved and whole machines diverged in CPU continuation state");

    uint8_t *alternate = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    REQUIRE(alternate != NULL, "alternate content allocation failed");
    alternate[0] = UINT8_C(0x76);
    REQUIRE(cv_machine_load_flat_cartridge(
                second, (cv_byte_span){alternate, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "independent cartridge replacement failed");
    free(alternate);
    REQUIRE(run_ticks(second, 256) && zero_ram(second) && same_ram(whole, first),
            "replacing one machine's content changed another machine's session");

    cv_machine_destroy(whole);
    cv_machine_destroy(split);
    cv_machine_destroy(first);
    cv_machine_destroy(second);
    return 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "--normal-firmware-tap") == 0) {
        int actual_status = -1;
        cv_boot_route actual_route = (cv_boot_route)-1;
        const int passed = normal_firmware_copy_status(&actual_status, &actual_route);
        puts("TAP version 13");
        printf("%s 1 - exact 8192-byte normal firmware create reports its route\n",
               passed ? "ok" : "not ok");
        if (!passed) {
            printf("# expected status %d and route %d; got status %d and route %d\n",
                   CV_STATUS_OK, CV_BOOT_NORMAL_FIRMWARE, actual_status, actual_route);
        }
        puts("1..1");
        return passed ? 0 : 1;
    }
    if (argc != 2) return fail("expected generated cartridge path");
    if (!test_lifecycle_and_refused_outputs(argv[1])) return 1;
    puts("EVIDENCE api.lifecycle:passed");
    if (!test_identities_and_independent_fresh_ram(argv[1])) return 1;
    puts("EVIDENCE api.identities:passed");
    if (!test_copy_reset_and_replacement(argv[1])) return 1;
    if (!test_normal_firmware_lifecycle(argv[1])) return 1;
    puts("EVIDENCE api.copy_reset_replace:passed");
    if (!test_split_and_interleaved_continuation(argv[1])) return 1;
    puts("EVIDENCE api.isolation_continuation:passed");
    if (!test_refusal_transactionality(argv[1])) return 1;
    if (!test_normal_firmware_copy()) return 1;
    if (!test_normal_boot_refusals(argv[1])) return 1;
    if (!test_advance_boundaries_and_overflow(argv[1])) return 1;
    if (!test_guest_loop_and_halt_are_not_completion()) return 1;
    return 0;
}

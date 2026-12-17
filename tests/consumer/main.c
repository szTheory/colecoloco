#include <colecoloco.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FIXTURE_PATH_BYTES = 4096 };

#define CARTRIDGE_CAPABILITY_BITS \
    (CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK | CV_CAP_VIDEO_INDEXED_FRAME | \
     CV_CAP_STANDARD_CONTROLLER_INPUT | CV_CAP_AUDIO_PCM_S16_MONO | \
     CV_CAP_VIDEO_SPRITES | CV_CAP_VIDEO_COLLISION_STATUS | \
     CV_CAP_VIDEO_GRAPHICS_II | CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE)

static void report_failure(const char *message) {
    fprintf(stderr, "consumer assertion failed: %s\n", message);
}

static int read_ram(const cv_machine *machine, uint16_t address, uint8_t expected) {
    uint8_t actual = 0;
    if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK || actual != expected) {
        fprintf(stderr, "RAM $%04X expected $%02X, got $%02X\n", address, expected, actual);
        return 0;
    }
    return 1;
}

static int diagnostic_ram(const cv_machine *machine) {
    if (!read_ram(machine, UINT16_C(0x6080), UINT8_C(0x37)) ||
        !read_ram(machine, UINT16_C(0x6480), UINT8_C(0x37)) ||
        !read_ram(machine, UINT16_C(0x7C81), UINT8_C(0xC4)) ||
        !read_ram(machine, UINT16_C(0x6082), UINT8_C(0x6D)) ||
        !read_ram(machine, UINT16_C(0x60FF), UINT8_C(0xA5))) {
        return 0;
    }
    return 1;
}

static int all_ram_zero(const cv_machine *machine) {
    unsigned int offset;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t value = UINT8_C(0xFF);
        uint16_t address = (uint16_t)(UINT16_C(0x6000) + offset);
        if (cv_machine_peek_ram(machine, address, &value) != CV_STATUS_OK || value != 0) {
            fprintf(stderr, "fresh RAM offset $%03X expected $00, got $%02X\n", offset, value);
            return 0;
        }
    }
    return 1;
}

static int advance_bounded(cv_machine *machine, uint64_t budget, cv_advance_result *result) {
    if (cv_machine_advance(machine, budget, result) != CV_STATUS_OK ||
        result->ticks_advanced != budget ||
        result->stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        report_failure("bounded advance did not consume its exact requested ticks");
        return 0;
    }
    return 1;
}

static int advance_exact(cv_machine *machine, uint64_t budget, cv_cpu_state expected_state) {
    cv_advance_result result;
    if (!advance_bounded(machine, budget, &result)) {
        return 0;
    }
    if (result.cpu_state != expected_state) {
        fprintf(stderr, "CPU state expected %s after %llu ticks\n",
                expected_state == CV_CPU_RUNNING ? "RUNNING" : "HALTED",
                (unsigned long long)budget);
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
            report_failure("could not inspect guest completion RAM");
            return 0;
        }
        if (marker == UINT8_C(0xA5)) {
            if (!advance_bounded(machine, 1, &result)) {
                return 0;
            }
            if (result.cpu_state == CV_CPU_HALTED) {
                return 1;
            }
            continue;
        }
        if (!advance_bounded(machine, 127, &result)) {
            return 0;
        }
        if (result.cpu_state == CV_CPU_HALTED) {
            if (cv_machine_peek_ram(machine, UINT16_C(0x60FF), &marker) == CV_STATUS_OK &&
                marker == UINT8_C(0xA5)) {
                return 1;
            }
            report_failure("CPU halted before the guest wrote its completion marker");
            return 0;
        }
    }
    report_failure("guest failed to write completion marker within bounded work");
    return 0;
}

static int run_to_halt(cv_machine *machine) {
    unsigned int attempt;
    for (attempt = 0; attempt < 64; ++attempt) {
        cv_advance_result result;
        if (cv_machine_advance(machine, 127, &result) != CV_STATUS_OK ||
            result.ticks_advanced != 127 ||
            result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
            report_failure("bounded advance did not consume its exact requested ticks");
            return 0;
        }
        if (result.cpu_state == CV_CPU_HALTED) {
            return 1;
        }
    }
    report_failure("reset guest did not return to HALT within bounded work");
    return 0;
}

static int join_fixture(char *path, size_t capacity, const char *directory, const char *name) {
    int written = snprintf(path, capacity, "%s/%s", directory, name);
    if (written < 0 || (size_t)written >= capacity) {
        report_failure("diagnostic fixture path exceeded its bound");
        return 0;
    }
    return 1;
}

static int read_fixture_bytes(const char *path, size_t extent, uint8_t **out_bytes) {
    FILE *file = NULL;
    uint8_t *bytes = NULL;
    size_t count;
    int trailing;
    int read_error;
    int close_status;

    *out_bytes = NULL;
    file = fopen(path, "rb");
    if (file == NULL) {
        report_failure("could not open cartridge fixture");
        return 0;
    }
    bytes = (uint8_t *)malloc(extent);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate cartridge buffer");
        return 0;
    }
    count = fread(bytes, 1, extent, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != extent || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        report_failure("fixture does not contain its exact admitted extent");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int expect_cartridge_extent_ff(const cv_machine *machine, uint16_t ram_address,
                                      uint16_t cartridge_address) {
    uint8_t actual = 0;
    const uint8_t expected = UINT8_C(0xFF);
    if (cv_machine_peek_ram(machine, ram_address, &actual) != CV_STATUS_OK ||
        actual != expected) {
        fprintf(stderr, "cartridge extent $%04X expected $%02X, got $%02X\n",
                (unsigned int)cartridge_address, (unsigned int)expected,
                (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int verify_sized_cartridge(const char *data_dir, const char *name, uint32_t size,
                                  uint8_t last_byte) {
    char path[FIXTURE_PATH_BYTES];
    uint8_t *image = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_profile_info info;
    int result = 0;

    if (!join_fixture(path, sizeof(path), data_dir, name)) {
        return 0;
    }
    if (!read_fixture_bytes(path, size, &image)) {
        return 0;
    }
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    if (cv_machine_create(&config, &machine) != CV_STATUS_OK || machine == NULL) {
        report_failure("could not create sized-cartridge machine");
        goto cleanup;
    }
    if (cv_machine_load_flat_cartridge(machine, (cv_byte_span){image, size}) != CV_STATUS_OK) {
        report_failure("could not load sized cartridge");
        goto cleanup;
    }
    if (cv_machine_get_profile_info(machine, &info) != CV_STATUS_OK) {
        report_failure("could not query the sized-cartridge profile");
        goto cleanup;
    }
    if (info.cartridge_size_bytes != size) {
        fprintf(stderr, "cartridge size expected %u, got %u\n",
                (unsigned int)size, (unsigned int)info.cartridge_size_bytes);
        goto cleanup;
    }
    if (size == UINT32_C(16384)) {
        const uint32_t expected_size = UINT32_C(16384);
        if (info.cartridge_size_bytes != expected_size) {
            fprintf(stderr, "cartridge size expected %u, got %u\n",
                    (unsigned int)expected_size, (unsigned int)info.cartridge_size_bytes);
            goto cleanup;
        }
    }
    if (!run_to_marker(machine)) {
        goto cleanup;
    }
    if (!read_ram(machine, UINT16_C(0x6080), UINT8_C(0xC3))) {
        goto cleanup;
    }
    if (!read_ram(machine, UINT16_C(0x6081), last_byte)) {
        goto cleanup;
    }
    if (!expect_cartridge_extent_ff(machine, UINT16_C(0x6082),
                                    (uint16_t)(UINT16_C(0x8000) + size))) {
        goto cleanup;
    }
    if (size == UINT32_C(24576)) {
        if (!read_ram(machine, UINT16_C(0x6083), UINT8_C(0x95)) ||
            !expect_cartridge_extent_ff(machine, UINT16_C(0x6084), UINT16_C(0xE000)) ||
            !expect_cartridge_extent_ff(machine, UINT16_C(0x6085), UINT16_C(0xFFFF))) {
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(image);
    return result;
}

/* Stops after the guest has selected bank 2 and stored $B000 at $6089, before it
   stores $F000 (bank 2) at $608B, then restores into a fresh bank-0 machine. */
static int restore_megacart_mid_read(cv_machine *machine, const cv_machine_config *config,
                                     cv_byte_span image, cv_machine **out_restored) {
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t written = 0;
    unsigned int tick;
    uint8_t stored = 0;
    int result = 0;

    for (tick = 0; tick < 4096 && stored != UINT8_C(0xB3); ++tick) {
        cv_advance_result advanced;
        if (!advance_bounded(machine, 1, &advanced) ||
            cv_machine_peek_ram(machine, UINT16_C(0x6089), &stored) != CV_STATUS_OK) {
            goto cleanup;
        }
    }
    if (!read_ram(machine, UINT16_C(0x6089), UINT8_C(0xB3)) ||
        !read_ram(machine, UINT16_C(0x608B), UINT8_C(0x00)) ||
        !read_ram(machine, UINT16_C(0x60FF), UINT8_C(0x00))) {
        goto cleanup;
    }
    if (cv_machine_get_state_size(machine, &state_size) != CV_STATUS_OK || state_size == 0 ||
        (state = (uint8_t *)malloc(state_size)) == NULL ||
        cv_machine_save_state(machine, state, state_size, &written) != CV_STATUS_OK ||
        written != state_size) {
        report_failure("could not save the megacart state");
        goto cleanup;
    }
    if (cv_machine_create(config, out_restored) != CV_STATUS_OK ||
        cv_machine_load_megacart(*out_restored, image) != CV_STATUS_OK ||
        cv_machine_load_state(*out_restored, state, written) != CV_STATUS_OK) {
        report_failure("could not restore the megacart state into a fresh machine");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(state);
    return result;
}

static int verify_megacart_cartridge(const char *data_dir) {
    /* Literals from the declared mapping: banks 0-2 hold $A0-$A2 with $B0-$B2 at offset
       $3000; bank 3 starts with $55 and holds $B3 at offset $3000 and $C3 at $3FFF.
       The last five reads are $B000, $BFFF and $F000 with bank 2 selected, then
       $F000 and $B000 with bank 1 selected. */
    static const uint8_t expected[14] = {
        0xA0, 0xA1, 0xA1, 0xA2, 0xA2, 0xA1, 0xA0, 0xA0, 0x55,
        0xB3, 0xC3, 0xB2, 0xB1, 0xB3};
    char path[FIXTURE_PATH_BYTES];
    uint8_t *image = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_machine *restored = NULL;
    cv_profile_info info;
    cv_capability_mask capabilities = 0;
    unsigned int index;
    int result = 0;

    if (!join_fixture(path, sizeof(path), data_dir, "cartridge-megacart-64k.bin")) {
        return 0;
    }
    if (!read_fixture_bytes(path, CV_MEGACART_SIZE_64K_BYTES, &image)) {
        return 0;
    }
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    if (cv_machine_create(&config, &machine) != CV_STATUS_OK || machine == NULL) {
        report_failure("could not create megacart machine");
        goto cleanup;
    }
    if (cv_machine_load_megacart(
            machine, (cv_byte_span){image, CV_MEGACART_SIZE_64K_BYTES}) != CV_STATUS_OK) {
        report_failure("could not load megacart");
        goto cleanup;
    }
    if (cv_machine_get_profile_info(machine, &info) != CV_STATUS_OK ||
        info.cartridge != CV_CARTRIDGE_MEGACART ||
        info.cartridge_size_bytes != UINT32_C(65536) ||
        cv_machine_get_capabilities(machine, &capabilities) != CV_STATUS_OK ||
        (capabilities & CV_CAP_MEGACART) == 0) {
        report_failure("megacart profile or capability is wrong");
        goto cleanup;
    }
    if (!restore_megacart_mid_read(
            machine, &config, (cv_byte_span){image, CV_MEGACART_SIZE_64K_BYTES}, &restored) ||
        !run_to_marker(restored)) {
        goto cleanup;
    }
    for (index = 0; index < sizeof(expected); ++index) {
        if (!read_ram(restored, (uint16_t)(UINT16_C(0x6080) + index), expected[index])) {
            goto cleanup;
        }
    }
    /* The guest leaves bank 2 selected; reset must return to bank 0. */
    if (cv_machine_reset(restored) != CV_STATUS_OK || !run_to_halt(restored) ||
        !read_ram(restored, UINT16_C(0x6080), UINT8_C(0xA0))) {
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(restored);
    cv_machine_destroy(machine);
    free(image);
    return result;
}

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            report_failure(message); \
            goto cleanup; \
        } \
    } while (0)

int main(int argc, char **argv) {
    char path[FIXTURE_PATH_BYTES];
    const char *data_dir;
    uint8_t *cartridge = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_machine *second_machine = NULL;
    cv_machine *refused = NULL;
    cv_profile_info info;
    cv_capability_mask capabilities = 0;
    cv_status status;
    int exit_status = EXIT_FAILURE;

    if (argc != 2) {
        report_failure("expected one diagnostic data directory path");
        return EXIT_FAILURE;
    }
    data_dir = argv[1];
    if (!join_fixture(path, sizeof(path), data_dir, "cartridge.bin")) {
        return EXIT_FAILURE;
    }
    if (!read_fixture_bytes(path, CV_CARTRIDGE_SIZE_BYTES, &cartridge)) {
        return EXIT_FAILURE;
    }

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    REQUIRE(cv_machine_create(&config, &refused) == CV_STATUS_FIRMWARE_REQUIRED && refused == NULL,
            "normal firmware request did not refuse without synthetic fallback");

    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
            "could not create synthetic diagnostic machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load exact-size cartridge into first machine");

    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.profile == CV_PROFILE_BASE_NTSC &&
                info.boot_route == CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM &&
                info.cartridge == CV_CARTRIDGE_FLAT_ROM &&
                info.guest_time_unit == CV_TIME_UNIT_CPU_T_STATE &&
                info.ticks_per_second_numerator == UINT64_C(3579545) &&
                info.ticks_per_second_denominator == UINT64_C(1) &&
                info.max_advance_ticks == UINT64_C(1000000),
            "profile identity or timing does not match the named model");
    REQUIRE(cv_machine_get_capabilities(machine, &capabilities) == CV_STATUS_OK &&
                (capabilities & (CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK |
                                 CV_CAP_VIDEO_INDEXED_FRAME)) ==
                    (CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK | CV_CAP_VIDEO_INDEXED_FRAME),
            "capabilities advertise missing behavior");

    REQUIRE(run_to_marker(machine), "first guest failed to complete within bounded work");
    REQUIRE(diagnostic_ram(machine), "first guest did not match the literal RAM oracle");
    REQUIRE(advance_exact(machine, 17, CV_CPU_HALTED),
            "HALT did not remain separate from bounded guest-time progress");

    REQUIRE(cv_machine_create(&config, &second_machine) == CV_STATUS_OK && second_machine != NULL,
            "could not create a second successful machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                second_machine,
                (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load the same cartridge into the second machine");

    REQUIRE(all_ram_zero(second_machine), "second machine did not start with all RAM zero");
    REQUIRE(diagnostic_ram(machine), "creating the second machine changed first-machine RAM");
    REQUIRE(advance_exact(machine, 1, CV_CPU_HALTED),
            "first completed machine did not remain HALTED after the second was created");
    REQUIRE(diagnostic_ram(machine), "second-machine creation changed first completion markers");
    REQUIRE(advance_exact(second_machine, 1, CV_CPU_RUNNING),
            "second machine did not report RUNNING during its bounded initial execution");
    REQUIRE(all_ram_zero(second_machine), "early second-machine execution changed fresh RAM");

    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK, "public reset failed on the completed first machine");
    REQUIRE(diagnostic_ram(machine), "reset did not preserve first-machine RAM and completion marker");
    REQUIRE(advance_exact(machine, 1, CV_CPU_RUNNING),
            "reset first machine did not resume RUNNING execution");
    REQUIRE(diagnostic_ram(machine), "one-tick reset execution changed the preserved RAM oracle");
    REQUIRE(advance_exact(second_machine, 1, CV_CPU_RUNNING),
            "second machine did not remain RUNNING while the first was reset");
    REQUIRE(all_ram_zero(second_machine), "resetting the first machine changed second-machine RAM");

    REQUIRE(run_to_halt(machine), "reset first machine did not execute retained content back to HALT");
    REQUIRE(diagnostic_ram(machine), "reset first machine did not retain the literal diagnostic result");
    REQUIRE(all_ram_zero(second_machine), "first-machine re-execution changed second-machine RAM");
    REQUIRE(advance_exact(second_machine, 1, CV_CPU_RUNNING),
            "second machine did not remain RUNNING before its diagnostic run");
    REQUIRE(all_ram_zero(second_machine), "second-machine early state acquired completion markers");

    REQUIRE(run_to_marker(second_machine), "second guest failed to complete within bounded work");
    REQUIRE(diagnostic_ram(second_machine), "second guest did not match the literal RAM oracle");
    REQUIRE(advance_exact(machine, 1, CV_CPU_HALTED),
            "first machine did not remain HALTED while the second completed");
    REQUIRE(diagnostic_ram(machine), "second-machine execution changed first-machine RAM");

    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.cartridge_size_bytes == UINT32_C(32768),
            "32 KiB profile size does not match the admitted extent");
    REQUIRE(cv_machine_get_capabilities(machine, &capabilities) == CV_STATUS_OK &&
                (capabilities & CARTRIDGE_CAPABILITY_BITS) == CARTRIDGE_CAPABILITY_BITS,
            "capabilities do not advertise every appended bit");

    REQUIRE(verify_sized_cartridge(data_dir, "cartridge-8k.bin", UINT32_C(8192), UINT8_C(0x55)),
            "8192-byte cartridge proof failed");
    REQUIRE(verify_sized_cartridge(data_dir, "cartridge-16k.bin", UINT32_C(16384), UINT8_C(0x75)),
            "16384-byte cartridge proof failed");
    REQUIRE(verify_sized_cartridge(data_dir, "cartridge-24k.bin", UINT32_C(24576), UINT8_C(0x95)),
            "24576-byte cartridge proof failed");
    REQUIRE(verify_megacart_cartridge(data_dir), "megacart bank-switching proof failed");
    puts("MEGACART_PROOF bank-switching-state-and-reset:passed");

    status = cv_machine_load_flat_cartridge(machine, (cv_byte_span){cartridge, 0});
    REQUIRE(status == CV_STATUS_CONTENT_INVALID,
            "0-byte load was not refused as CONTENT_INVALID");
    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.cartridge_size_bytes == UINT32_C(32768),
            "refused 0-byte load changed the live profile size");
    REQUIRE(read_ram(machine, UINT16_C(0x6080), UINT8_C(0x37)),
            "refused 0-byte load changed the live RAM marker");

    /* A size outside the four sized fixtures, which the earlier admission rule refused. */
    REQUIRE(cv_machine_load_flat_cartridge(
                second_machine, (cv_byte_span){cartridge, 12288}) == CV_STATUS_OK &&
                cv_machine_get_profile_info(second_machine, &info) == CV_STATUS_OK &&
                info.cartridge_size_bytes == UINT32_C(12288),
            "12288-byte cartridge was not admitted");

    puts("CARTRIDGE_RESULT sizes=4 admitted=8192,16384,24576,32768 refused=0 capability_bits=5,6,7,8");
    puts("installed consumer: passed synthetic reset, literal RAM oracle, exact budget and HALT continuation");
    puts("installed consumer: passed public reset and two-machine isolation");
    exit_status = EXIT_SUCCESS;

cleanup:
    free(cartridge);
    cv_machine_destroy(refused);
    cv_machine_destroy(second_machine);
    cv_machine_destroy(machine);
    return exit_status;
}

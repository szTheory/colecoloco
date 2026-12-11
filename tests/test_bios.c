/*
 * Synthetic BIOS-like startup regression for ColecoLoco.
 *
 * This is a model test, not stock-BIOS evidence. It proves the normal-firmware
 * R1=$C0 / 55 AA / entry / status / NMI path against original fixtures and four
 * causal must-fail controls. No protected firmware or game bytes are used.
 */

#include <colecoloco.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FIELD_TICKS = 59736,
    SECOND_FIELD_TICKS = 119472,
    BOOT_SETTLE_TICKS = 8192,
    BIOS_MODEL_TITLE_ROW = 100
};

static void report_failure(const char *message) {
    fprintf(stderr, "bios model failure: %s\n", message);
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
        report_failure("fixture path exceeds the model test's fixed bound");
        return 0;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        report_failure("could not open a BIOS-like fixture");
        return 0;
    }
    bytes = (uint8_t *)malloc(expected_size);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate a BIOS-like fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, expected_size, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != expected_size || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        report_failure("BIOS-like fixture does not have its exact admitted extent");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int create_machine(const char *directory, const char *firmware_name,
                          const char *cartridge_name, cv_machine **out_machine) {
    uint8_t *firmware = NULL;
    uint8_t *cartridge = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    int result = 0;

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
        report_failure("BIOS-like firmware did not create a normal-route machine");
        goto cleanup;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        report_failure("BIOS-like cartridge was not admitted");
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

static int advance_exact(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    return cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK &&
           result.ticks_advanced == ticks &&
           result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED;
}

static int peek_equals(const cv_machine *machine, uint16_t address, uint8_t expected) {
    uint8_t actual = 0;
    if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK ||
        actual != expected) {
        fprintf(stderr, "RAM $%04X expected $%02X, got $%02X\n", address, expected, actual);
        return 0;
    }
    return 1;
}

static int peek_value(const cv_machine *machine, uint16_t address, uint8_t *out) {
    if (cv_machine_peek_ram(machine, address, out) != CV_STATUS_OK) {
        fprintf(stderr, "could not inspect guest RAM $%04X\n", address);
        return 0;
    }
    return 1;
}

static int nmi_counter(const cv_machine *machine, uint16_t *out) {
    uint8_t low = 0;
    uint8_t high = 0;
    if (!peek_value(machine, UINT16_C(0x6081), &low) ||
        !peek_value(machine, UINT16_C(0x6082), &high)) {
        return 0;
    }
    *out = (uint16_t)(low | (uint16_t)(high << 8));
    return 1;
}

static int query_supported(const cv_machine *machine, uint64_t frame_number,
                           uint64_t completed_at_tick) {
    cv_video_status_info info;
    return cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
           info.supported == 1 &&
           info.latched_mode == CV_VIDEO_MODE_GRAPHICS_I &&
           info.refusal_reason == CV_VIDEO_REFUSAL_NONE &&
           info.frame_number == frame_number &&
           info.completed_at_tick == completed_at_tick;
}

static int query_refused(const cv_machine *machine, uint32_t mode, uint32_t reason,
                         uint64_t frame_number, uint64_t completed_at_tick) {
    cv_video_status_info info;
    return cv_machine_get_video_status(machine, &info) == CV_STATUS_OK &&
           info.supported == 0 && info.latched_mode == mode &&
           info.refusal_reason == reason && info.frame_number == frame_number &&
           info.completed_at_tick == completed_at_tick;
}

static int copy_frame(cv_machine *machine, uint8_t *pixels, cv_video_frame_info *info) {
    return cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, info) ==
           CV_STATUS_OK;
}

static int test_positive(const char *directory) {
    cv_machine *machine = NULL;
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    uint16_t counter = 0;
    uint8_t status = 0;
    int result = 0;

    if (!create_machine(directory, "bios-like-firmware.bin", "bios-like-cart.bin",
                        &machine)) {
        goto cleanup;
    }
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate a frame buffer");
        goto cleanup;
    }

    if (!advance_exact(machine, FIELD_TICKS) || !copy_frame(machine, pixels, &info) ||
        info.frame_number != 1 || info.completed_at_tick != FIELD_TICKS ||
        !query_supported(machine, 1, FIELD_TICKS)) {
        report_failure("first BIOS-like field did not publish at tick 59736");
        goto cleanup;
    }
    if (pixels[BIOS_MODEL_TITLE_ROW * CV_VIDEO_ROW_BYTES] != 2 ||
        pixels[BIOS_MODEL_TITLE_ROW * CV_VIDEO_ROW_BYTES + 4] != 4) {
        report_failure("documented Graphics I title pixels differ from the model literal");
        goto cleanup;
    }

    if (!advance_exact(machine, FIELD_TICKS) || !copy_frame(machine, pixels, &info) ||
        info.frame_number != 2 || info.completed_at_tick != SECOND_FIELD_TICKS ||
        !query_supported(machine, 2, SECOND_FIELD_TICKS)) {
        report_failure("second BIOS-like field did not publish at tick 119472");
        goto cleanup;
    }
    if (!peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xB0)) ||
        !peek_equals(machine, UINT16_C(0x6002), UINT8_C(0xC7)) ||
        !peek_equals(machine, UINT16_C(0x60FF), UINT8_C(0xA5))) {
        report_failure("firmware identity, entry marker or completion marker is wrong");
        goto cleanup;
    }
    if (!peek_value(machine, UINT16_C(0x6080), &status) ||
        (status & UINT8_C(0x80)) == 0 || !nmi_counter(machine, &counter) || counter == 0) {
        report_failure("status F or the NMI counter did not advance");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(pixels);
    cv_machine_destroy(machine);
    return result;
}

static int test_text_control(const char *directory) {
    cv_machine *machine = NULL;
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    int result = 0;

    if (!create_machine(directory, "bios-like-text-firmware.bin", "bios-like-cart.bin",
                        &machine)) {
        goto cleanup;
    }
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate a frame buffer");
        goto cleanup;
    }
    if (!advance_exact(machine, FIELD_TICKS) ||
        cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, &info) !=
            CV_STATUS_VIDEO_UNSUPPORTED ||
        !query_refused(machine, CV_VIDEO_MODE_TEXT, CV_VIDEO_REFUSAL_TEXT, 1,
                       FIELD_TICKS)) {
        report_failure("Text firmware control did not refuse as Text");
        goto cleanup;
    }
    if (!peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xD3)) ||
        !peek_equals(machine, UINT16_C(0x6002), 0) ||
        !peek_equals(machine, UINT16_C(0x60FF), 0)) {
        report_failure("Text firmware control entered a cartridge or missed its marker");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(pixels);
    cv_machine_destroy(machine);
    return result;
}

static int test_bad_header_control(const char *directory) {
    cv_machine *machine = NULL;
    int result = 0;

    if (!create_machine(directory, "bios-like-firmware.bin", "bios-like-bad-header-cart.bin",
                        &machine)) {
        goto cleanup;
    }
    if (!advance_exact(machine, BOOT_SETTLE_TICKS) ||
        !peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xB0)) ||
        !peek_equals(machine, UINT16_C(0x6004), UINT8_C(0xE1)) ||
        !peek_equals(machine, UINT16_C(0x6002), 0) ||
        !peek_equals(machine, UINT16_C(0x60FF), 0)) {
        report_failure("bad-header control was entered or lost the $E1 validation marker");
        goto cleanup;
    }
    result = 1;
cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_no_nmi_control(const char *directory) {
    cv_machine *machine = NULL;
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    uint16_t counter = 0xFFFF;
    int result = 0;

    if (!create_machine(directory, "bios-like-no-nmi-firmware.bin",
                        "bios-like-no-nmi-cart.bin", &machine)) {
        goto cleanup;
    }
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate a frame buffer");
        goto cleanup;
    }
    if (!advance_exact(machine, SECOND_FIELD_TICKS) || !copy_frame(machine, pixels, &info) ||
        !query_supported(machine, 2, SECOND_FIELD_TICKS) ||
        !peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xB1)) ||
        !peek_equals(machine, UINT16_C(0x6002), UINT8_C(0xC8)) ||
        !peek_equals(machine, UINT16_C(0x60FF), UINT8_C(0xA5)) ||
        !nmi_counter(machine, &counter) || counter != 0) {
        report_failure("no-NMI control set markers but still took an NMI");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(pixels);
    cv_machine_destroy(machine);
    return result;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        report_failure("expected one generated fixture directory");
        return EXIT_FAILURE;
    }
    puts("BIOS_MODEL synthetic BIOS-like startup regression: model test, "
         "not stock-BIOS evidence");
    if (!test_positive(argv[1]) ||
        !test_text_control(argv[1]) ||
        !test_bad_header_control(argv[1]) ||
        !test_no_nmi_control(argv[1])) {
        return EXIT_FAILURE;
    }
    puts("EVIDENCE boot.bios_model:passed");
    return EXIT_SUCCESS;
}

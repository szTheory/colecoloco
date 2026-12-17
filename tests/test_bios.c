/*
 * Synthetic BIOS-like startup regression for ColecoLoco.
 *
 * This is a model test, not stock-BIOS evidence. It proves the normal-firmware
 * R1=$C0 / 55 AA / entry / status / NMI path against original fixtures and four
 * causal must-fail controls. No protected firmware or game bytes are used.
 *
 * It also holds the save/load round trip for the shipped library: this program
 * links ColecoLoco::core, while the internal state contracts link the seam build.
 *
 * Run with --small-stack, it loads states on a thread with a 64 KiB stack and
 * nothing else. CTest reports that as skipped where no such thread can exist.
 */

#define _POSIX_C_SOURCE 200809L

#include <colecoloco.h>

#if !defined(_WIN32)
#include <limits.h>
#include <pthread.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FIELD_TICKS = 59736,
    SECOND_FIELD_TICKS = 119472,
    BOOT_SETTLE_TICKS = 8192,
    BIOS_MODEL_TITLE_ROW = 100,
    /* Two fields and part of a third, so the save lands inside a field. */
    STATE_SAVE_TICKS = SECOND_FIELD_TICKS + 16600,
    SMALL_STACK_BYTES = 65536,
    /* The SKIP_RETURN_CODE of the small-stack CTest case. */
    EXIT_SKIPPED = 77,
    /* Envelope offsets: the CRC-32 and the two output-availability
       flags, VDP has_completed_field and PSG block_available. */
    STATE_CRC_OFFSET = 32,
    STATE_PAYLOAD_OFFSET = 36,
    STATE_VIDEO_AVAILABLE_OFFSET = 17767,
    STATE_AUDIO_AVAILABLE_OFFSET = 143744,
    /* The VDP color-index buffers in the same envelope. Each follows its
       32-bit little-endian length. */
    STATE_FRAMES_OFFSET = 17777,
    STATE_FRAMES_BYTES = 2 * CV_VIDEO_PIXEL_BYTES,
    STATE_SPRITE_COLOR_OFFSET = 116120,
    STATE_SPRITE_COLOR_BYTES = 320,
    DIVERGED_RAM = 1,
    DIVERGED_PIXELS = 2,
    DIVERGED_AUDIO = 4
};

/* FNV-1a 64 of the save taken after STATE_SAVE_TICKS of av.bin with the inputs
   below. A change here means saved states changed. Derived from the bytes the
   pre-averaging core wrote for this save ($4145D6C2F6082179): the saved samples
   replaced by interval averages, the partial sum appended, schema 3, and the
   payload length and CRC recomputed. */
#define STATE_SAVE_DIGEST UINT64_C(0xA427CABAD5DB7F02)

/* Frame of the field after loading that save, as the public 0.3.0 release
   (tag v0.3.0-preview.1) produced it. Never update it from a newer library's
   output. That field's PCM is computed here, not pinned: see
   matches_period_52_tone. */
#define STATE_NEXT_FRAME_DIGEST UINT64_C(0x1A5B7D34C8DFB3A5)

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

/* TI TMS9918A/TMS9928A/TMS9929A data manual (November 1982), Table 2-3:
   Y, R-Y and B-Y of colors 1 to 15 in hundredths. Zero color difference is 47. */
static const int PALETTE_INPUTS[15][3] = {
    {0, 47, 47},   {53, 7, 20},   {67, 17, 27},  {40, 40, 100}, {53, 43, 93},
    {47, 83, 30},  {73, 0, 70},   {53, 93, 27},  {67, 93, 27},  {73, 57, 7},
    {80, 57, 17},  {47, 13, 23},  {53, 73, 67},  {80, 47, 47},  {100, 47, 47}};

static int clamp_to(int value, int maximum) {
    return value < 0 ? 0 : value > maximum ? maximum : value;
}

/* BT.601 luma weights solved for green, no gamma correction, round half up.
   Entry 0 is transparent and stays black. */
static void derive_palette(const int inputs[15][3], uint8_t *rgb) {
    int entry;
    memset(rgb, 0, CV_PALETTE_RGB888_BYTES);
    for (entry = 1; entry < CV_PALETTE_ENTRY_COUNT; ++entry) {
        const int y = inputs[entry - 1][0];
        const int a = inputs[entry - 1][1] - 47;
        const int b = inputs[entry - 1][2] - 47;
        const int red = clamp_to(y + a, 100);
        const int green = clamp_to(587 * y - 299 * a - 114 * b, 58700);
        const int blue = clamp_to(y + b, 100);
        rgb[entry * 3] = (uint8_t)((red * 255 + 50) / 100);
        rgb[entry * 3 + 1] = (uint8_t)((green * 255 + 29350) / 58700);
        rgb[entry * 3 + 2] = (uint8_t)((blue * 255 + 50) / 100);
    }
}

static int all_bytes(const uint8_t *data, size_t size, uint8_t value) {
    size_t index;
    for (index = 0; index < size; ++index) {
        if (data[index] != value) return 0;
    }
    return 1;
}

/* The palette needs no machine. A refusal writes nothing. */
static int test_palette(void) {
    uint8_t derived[CV_PALETTE_RGB888_BYTES];
    uint8_t buffer[64];
    int altered[15][3];

    memset(buffer, 0xA5, sizeof(buffer));
    if (cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, NULL, sizeof(buffer)) !=
            CV_STATUS_INVALID_ARGUMENT ||
        cv_get_palette_rgb888((cv_profile_id)0, NULL, 0) != CV_STATUS_INVALID_ARGUMENT ||
        cv_get_palette_rgb888((cv_profile_id)0, buffer, sizeof(buffer)) !=
            CV_STATUS_UNSUPPORTED_PROFILE ||
        cv_get_palette_rgb888((cv_profile_id)0, buffer, 0) != CV_STATUS_UNSUPPORTED_PROFILE ||
        cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, buffer,
                              CV_PALETTE_RGB888_BYTES - 1) != CV_STATUS_BUFFER_TOO_SMALL ||
        !all_bytes(buffer, sizeof(buffer), 0xA5)) {
        report_failure("palette: a refusal returned the wrong status or wrote the buffer");
        return 0;
    }
    derive_palette(PALETTE_INPUTS, derived);
    if (cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, buffer, sizeof(buffer)) != CV_STATUS_OK ||
        memcmp(buffer, derived, sizeof(derived)) != 0 ||
        !all_bytes(buffer + sizeof(derived), sizeof(buffer) - sizeof(derived), 0xA5)) {
        report_failure("palette: library colors differ from the datasheet derivation");
        return 0;
    }
    /* Control: cyan B-Y one hundredth lower must not match. */
    memcpy(altered, PALETTE_INPUTS, sizeof(altered));
    altered[6][2] = 69;
    derive_palette((const int (*)[3])altered, derived);
    if (memcmp(buffer, derived, sizeof(derived)) == 0) {
        report_failure("palette: altered cyan control was not detected");
        return 0;
    }
    return 1;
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

static int test_refused_control(const char *directory) {
    cv_machine *machine = NULL;
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    int result = 0;

    if (!create_machine(directory, "bios-like-refused-firmware.bin", "bios-like-cart.bin",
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
        !query_refused(machine, CV_VIDEO_MODE_GRAPHICS_I, CV_VIDEO_REFUSAL_EXTERNAL_VIDEO, 1,
                       FIELD_TICKS)) {
        report_failure("external-video firmware control did not refuse as ExternalVideo");
        goto cleanup;
    }
    if (!peek_equals(machine, UINT16_C(0x6000), UINT8_C(0xD3)) ||
        !peek_equals(machine, UINT16_C(0x6002), 0) ||
        !peek_equals(machine, UINT16_C(0x60FF), 0)) {
        report_failure("external-video firmware control entered a cartridge or missed its marker");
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

static int saves_as(const cv_machine *machine, uint8_t *buffer, size_t size);

static uint64_t fnv1a64(const uint8_t *data, size_t size) {
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t index;
    for (index = 0; index < size; ++index) {
        hash ^= data[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static cv_machine *create_av_machine(const uint8_t *cartridge) {
    const cv_machine_config config = {
        CV_PROFILE_BASE_NTSC, CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM, {NULL, 0}};
    cv_machine *machine = NULL;
    if (cv_machine_create(&config, &machine) != CV_STATUS_OK) return NULL;
    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(machine);
        return NULL;
    }
    return machine;
}

/* The public timing, audio and schema constants describe the shipped library. */
static int test_constants(const char *directory) {
    uint8_t *cartridge = NULL;
    uint8_t *pixels = NULL;
    uint8_t *state = NULL;
    cv_machine *video = NULL;
    cv_machine *audio = NULL;
    int16_t samples[CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];
    cv_profile_info profile;
    cv_video_frame_info frame;
    cv_audio_block_info block;
    size_t size = 0;
    uint32_t total = 0;
    unsigned int full_blocks = 0;
    unsigned int field;
    int result = 0;

    if (CV_NTSC_CPU_CLOCK_HZ != 3579545 || CV_NTSC_FIELD_TICKS != 59736 ||
        CV_NTSC_MAX_FIELD_AUDIO_SAMPLES != 802) {
        report_failure("constants: a public value changed");
        goto cleanup;
    }
    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge)) {
        goto cleanup;
    }
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    video = create_av_machine(cartridge);
    audio = create_av_machine(cartridge);
    if (pixels == NULL || video == NULL || audio == NULL) {
        report_failure("constants: could not prepare the machines");
        goto cleanup;
    }
    if (cv_machine_get_profile_info(video, &profile) != CV_STATUS_OK ||
        profile.ticks_per_second_numerator != (uint64_t)CV_NTSC_CPU_CLOCK_HZ) {
        report_failure("constants: the profile clock differs");
        goto cleanup;
    }
    if (!advance_exact(video, CV_NTSC_FIELD_TICKS - 1) ||
        cv_machine_copy_video_frame(video, pixels, CV_VIDEO_PIXEL_BYTES, &frame) !=
            CV_STATUS_VIDEO_NOT_READY ||
        !advance_exact(video, 1) || !copy_frame(video, pixels, &frame) ||
        frame.frame_number != 1 || frame.completed_at_tick != CV_NTSC_FIELD_TICKS) {
        report_failure("constants: the first field does not end at the field length");
        goto cleanup;
    }
    for (field = 0; field < 32; ++field) {
        if (!advance_exact(audio, CV_NTSC_FIELD_TICKS) ||
            cv_machine_copy_audio_block(audio, samples, CV_NTSC_MAX_FIELD_AUDIO_SAMPLES,
                                        &block) != CV_STATUS_OK ||
            (block.sample_count != 801 &&
             block.sample_count != CV_NTSC_MAX_FIELD_AUDIO_SAMPLES)) {
            report_failure("constants: a field block has an unexpected sample count");
            goto cleanup;
        }
        full_blocks += block.sample_count == CV_NTSC_MAX_FIELD_AUDIO_SAMPLES;
        total += block.sample_count;
    }
    if (full_blocks == 0 || total != 25633) {
        report_failure("constants: the maximum or the 32-field sample total differs");
        goto cleanup;
    }
    if (cv_machine_get_state_size(audio, &size) != CV_STATUS_OK) {
        report_failure("constants: state size was refused");
        goto cleanup;
    }
    state = (uint8_t *)malloc(size);
    if (state == NULL || !saves_as(audio, state, size) ||
        state[8] != CV_STATE_SCHEMA_VERSION || state[9] != 0 || state[10] != 0 ||
        state[11] != 0) {
        report_failure("constants: saved bytes do not carry the schema version");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(cartridge);
    free(pixels);
    free(state);
    cv_machine_destroy(video);
    cv_machine_destroy(audio);
    return result;
}

/* Advances both machines one field and returns the DIVERGED_* outputs that
   differ, or -1 when an output cannot be read. */
static int diverged_outputs(cv_machine *expected, cv_machine *actual) {
    cv_machine *machines[2] = {expected, actual};
    uint8_t *pixels[2] = {NULL, NULL};
    int16_t *samples[2] = {NULL, NULL};
    cv_video_frame_info frames[2];
    cv_audio_block_info blocks[2];
    uint16_t address;
    int diverged = -1;
    int side;

    for (side = 0; side < 2; ++side) {
        pixels[side] = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
        samples[side] =
            (int16_t *)calloc(CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, sizeof(int16_t));
        if (pixels[side] == NULL || samples[side] == NULL ||
            !advance_exact(machines[side], FIELD_TICKS) ||
            !copy_frame(machines[side], pixels[side], &frames[side]) ||
            cv_machine_copy_audio_block(machines[side], samples[side],
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &blocks[side]) != CV_STATUS_OK) {
            goto cleanup;
        }
    }
    diverged = 0;
    for (address = UINT16_C(0x6000); address < UINT16_C(0x6000) + CV_RAM_SIZE_BYTES;
         ++address) {
        uint8_t left = 0;
        uint8_t right = 0;
        if (!peek_value(expected, address, &left) || !peek_value(actual, address, &right)) {
            diverged = -1;
            goto cleanup;
        }
        if (left != right) diverged |= DIVERGED_RAM;
    }
    if (memcmp(pixels[0], pixels[1], CV_VIDEO_PIXEL_BYTES) != 0 ||
        frames[0].frame_number != frames[1].frame_number ||
        frames[0].completed_at_tick != frames[1].completed_at_tick) {
        diverged |= DIVERGED_PIXELS;
    }
    if (blocks[0].sample_count != blocks[1].sample_count ||
        blocks[0].first_sample_index != blocks[1].first_sample_index ||
        memcmp(samples[0], samples[1],
               (size_t)blocks[0].sample_count * sizeof(int16_t)) != 0) {
        diverged |= DIVERGED_AUDIO;
    }
cleanup:
    for (side = 0; side < 2; ++side) {
        free(pixels[side]);
        free(samples[side]);
    }
    return diverged;
}

static const cv_controller_inputs STATE_INPUTS = {{
    {CV_DIRECTION_NORTH, CV_FIRE_LEFT, CV_KEYPAD_1},
    {CV_DIRECTION_SOUTH | CV_DIRECTION_WEST, CV_FIRE_RIGHT, CV_KEYPAD_HASH}}};

/* A machine run to the save point and its state, checked against the pin. */
static int save_at_pin(const uint8_t *cartridge, cv_machine **out_machine,
                       uint8_t **out_state, size_t *out_size) {
    cv_machine *machine = create_av_machine(cartridge);
    uint8_t *state = NULL;
    size_t size = 0;
    size_t written = 0;
    uint64_t digest;

    if (machine == NULL ||
        cv_machine_set_controller_inputs(machine, &STATE_INPUTS) != CV_STATUS_OK ||
        !advance_exact(machine, STATE_SAVE_TICKS) ||
        cv_machine_get_state_size(machine, &size) != CV_STATUS_OK) {
        report_failure("state round trip: could not prepare the machines");
        goto failed;
    }
    state = (uint8_t *)malloc(size);
    if (state == NULL ||
        cv_machine_save_state(machine, state, size, &written) != CV_STATUS_OK ||
        written != size) {
        report_failure("state round trip: save was refused");
        goto failed;
    }
    digest = fnv1a64(state, size);
    if (digest != STATE_SAVE_DIGEST) {
        fprintf(stderr, "save digest $%016llX\n", (unsigned long long)digest);
        report_failure("state round trip: save bytes differ from the pinned digest");
        goto failed;
    }
    *out_machine = machine;
    *out_state = state;
    *out_size = size;
    return 1;
failed:
    free(state);
    cv_machine_destroy(machine);
    return 0;
}

static int save_good_state(const uint8_t *cartridge, uint8_t **out_state,
                           size_t *out_size) {
    cv_machine *machine = NULL;
    if (!save_at_pin(cartridge, &machine, out_state, out_size)) return 0;
    cv_machine_destroy(machine);
    return 1;
}

/* Each PCM sample of the block is the mean, truncated toward zero, of the
   period-52 tone at full volume over the ticks of its 48 kHz interval. */
static int matches_period_52_tone(const int16_t *samples,
                                  const cv_audio_block_info *block) {
    uint32_t i;
    for (i = 0; i < block->sample_count; ++i) {
        const uint64_t index = block->first_sample_index + i;
        const uint64_t first =
            (index * UINT64_C(3579545) + UINT64_C(47999)) / UINT64_C(48000) + 1;
        const uint64_t last =
            ((index + 1) * UINT64_C(3579545) + UINT64_C(47999)) / UINT64_C(48000);
        int32_t sum = 0;
        uint64_t tick;
        for (tick = first; tick <= last; ++tick) {
            sum += ((tick / UINT64_C(832)) & 1) != 0 ? 4096 : -4096;
        }
        if (samples[i] != sum / (int32_t)(last - first + 1)) return 0;
    }
    /* A field holds 801 or 802 samples. */
    return block->sample_count >= 801;
}

/* Advances one field and requires the pinned frame and the computed PCM. */
static int reaches_pinned_field(cv_machine *machine) {
    uint8_t *pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    int16_t *samples =
        (int16_t *)calloc(CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, sizeof(int16_t));
    cv_video_frame_info frame;
    cv_audio_block_info block;
    int result = 0;

    if (pixels != NULL && samples != NULL && advance_exact(machine, FIELD_TICKS) &&
        copy_frame(machine, pixels, &frame) &&
        cv_machine_copy_audio_block(machine, samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &block) == CV_STATUS_OK) {
        result = fnv1a64(pixels, CV_VIDEO_PIXEL_BYTES) == STATE_NEXT_FRAME_DIGEST &&
                 matches_period_52_tone(samples, &block);
    }
    free(pixels);
    free(samples);
    return result;
}

/* Only two hosts cannot create the thread: Windows, which has no POSIX threads,
   and a library whose smallest thread stack is above 64 KiB, as on some arm64
   Linux. macOS is neither, so there any setup failure is a test failure. The
   minimum is compared at run time because it can expand to a function call. */
static int host_has_small_stack_threads(void) {
#if defined(_WIN32)
    return 0;
#elif !defined(__APPLE__) && defined(PTHREAD_STACK_MIN)
    return (long)PTHREAD_STACK_MIN <= (long)SMALL_STACK_BYTES;
#else
    return 1;
#endif
}

#if !defined(_WIN32)
typedef struct load_call {
    cv_machine *machine;
    const uint8_t *state;
    size_t size;
    cv_status status;
} load_call;

static void *load_thread(void *argument) {
    load_call *call = (load_call *)argument;
    call->status = cv_machine_load_state(call->machine, call->state, call->size);
    return NULL;
}
#endif

/* Runs cv_machine_load_state on a thread with a 64 KiB stack and stores its
   status. Returns 0 if that thread cannot be set up; the default stack is never
   used in its place. */
static int load_on_small_stack(cv_machine *machine, const uint8_t *state, size_t size,
                               cv_status *out_status) {
#if !defined(_WIN32)
    load_call call = {machine, state, size, CV_STATUS_INVALID_ARGUMENT};
    pthread_attr_t attributes;
    pthread_t thread;
    size_t stack_size = 0;
    int started;

    if (pthread_attr_init(&attributes) != 0) {
        report_failure("small stack: could not initialize thread attributes");
        return 0;
    }
    if (pthread_attr_setstacksize(&attributes, SMALL_STACK_BYTES) != 0 ||
        pthread_attr_getstacksize(&attributes, &stack_size) != 0 ||
        stack_size != SMALL_STACK_BYTES) {
        pthread_attr_destroy(&attributes);
        report_failure("small stack: could not set a 65536-byte thread stack");
        return 0;
    }
    started = pthread_create(&thread, &attributes, load_thread, &call) == 0;
    pthread_attr_destroy(&attributes);
    if (!started || pthread_join(thread, NULL) != 0) {
        report_failure("small stack: could not run the load thread");
        return 0;
    }
    *out_status = call.status;
    return 1;
#else
    (void)machine;
    (void)state;
    (void)size;
    (void)out_status;
    report_failure("small stack: this host has no POSIX threads");
    return 0;
#endif
}

/* Loads on the 64 KiB thread when small_stack is set, else on this one. */
static int load_for_check(cv_machine *machine, const uint8_t *state, size_t size,
                          int small_stack, cv_status *out_status) {
    if (small_stack) return load_on_small_stack(machine, state, size, out_status);
    *out_status = cv_machine_load_state(machine, state, size);
    return 1;
}

static int test_small_stack_load(const char *directory) {
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    cv_machine *restored = NULL;
    size_t size = 0;
    cv_status status = CV_STATUS_INVALID_ARGUMENT;
    int result = 0;

    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge) ||
        !save_good_state(cartridge, &state, &size)) {
        goto cleanup;
    }
    restored = create_av_machine(cartridge);
    if (restored == NULL || !load_on_small_stack(restored, state, size, &status)) {
        goto cleanup;
    }
    if (status != CV_STATUS_OK || !reaches_pinned_field(restored)) {
        report_failure("small stack: load was refused or did not reach the pinned field");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(cartridge);
    free(state);
    cv_machine_destroy(restored);
    return result;
}

/* CRC-32 of the envelope without its own field, stored little-endian in it. */
static void write_state_crc(uint8_t *state, size_t size) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    size_t index;
    unsigned int bit;

    for (index = 0; index < size; ++index) {
        if (index >= STATE_CRC_OFFSET && index < STATE_PAYLOAD_OFFSET) continue;
        crc ^= state[index];
        for (bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (UINT32_C(0xEDB88320) & (uint32_t)(0u - (crc & 1u)));
        }
    }
    crc ^= UINT32_C(0xFFFFFFFF);
    for (index = 0; index < 4; ++index) {
        state[STATE_CRC_OFFSET + index] = (uint8_t)(crc >> (index * 8u));
    }
}

static int saves_as(const cv_machine *machine, uint8_t *buffer, size_t size) {
    size_t written = 0;
    return cv_machine_save_state(machine, buffer, size, &written) == CV_STATUS_OK &&
           written == size;
}

/* A state refused at its last decoded field, after every block has been
   decoded, must leave the machine unchanged and able to take a good state. */
static int test_late_refusal(const char *directory, int small_stack) {
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    uint8_t *bad = NULL;
    uint8_t *before = NULL;
    uint8_t *after = NULL;
    cv_machine *target = NULL;
    cv_machine *control = NULL;
    size_t size = 0;
    cv_status status = CV_STATUS_OK;
    int result = 0;

    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge) ||
        !save_good_state(cartridge, &state, &size)) {
        goto cleanup;
    }
    bad = (uint8_t *)malloc(size);
    before = (uint8_t *)malloc(size);
    after = (uint8_t *)malloc(size);
    target = create_av_machine(cartridge);
    control = create_av_machine(cartridge);
    if (bad == NULL || before == NULL || after == NULL || target == NULL ||
        control == NULL || !advance_exact(target, FIELD_TICKS) ||
        !saves_as(target, before, size)) {
        report_failure("late refusal: could not prepare the machines");
        goto cleanup;
    }
    memcpy(bad, state, size);
    bad[size - 1] = 2; /* controller_keypad_selected is a boolean. */
    write_state_crc(bad, size);
    if (!load_for_check(target, bad, size, small_stack, &status)) goto cleanup;
    if (status != CV_STATUS_STATE_INVALID || !saves_as(target, after, size) ||
        memcmp(before, after, size) != 0) {
        report_failure("late refusal: not refused or the machine changed");
        goto cleanup;
    }
    /* Control: the refusal came from that byte and not from the CRC. */
    bad[size - 1] = state[size - 1];
    write_state_crc(bad, size);
    if (cv_machine_load_state(control, bad, size) != CV_STATUS_OK) {
        report_failure("late refusal: control with the final byte restored was refused");
        goto cleanup;
    }
    if (!load_for_check(target, state, size, small_stack, &status)) goto cleanup;
    if (status != CV_STATUS_OK || !reaches_pinned_field(target)) {
        report_failure("late refusal: the good state did not load afterwards");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(cartridge);
    free(state);
    free(bad);
    free(before);
    free(after);
    cv_machine_destroy(target);
    cv_machine_destroy(control);
    return result;
}

/* Loads a CRC-correct copy of the good state with one run of color bytes set to
   value. A refusal must also leave the target unchanged. */
static int color_load_is(cv_machine *target, const uint8_t *state, uint8_t *bad,
                         uint8_t *before, uint8_t *after, size_t size, size_t offset,
                         size_t count, uint8_t value, cv_status expected) {
    memcpy(bad, state, size);
    memset(bad + offset, value, count);
    write_state_crc(bad, size);
    if (!saves_as(target, before, size) ||
        cv_machine_load_state(target, bad, size) != expected) {
        return 0;
    }
    return expected == CV_STATUS_OK ||
           (saves_as(target, after, size) && memcmp(before, after, size) == 0);
}

/* Frames are published as indices into a table of CV_PALETTE_ENTRY_COUNT
   entries, so no loaded state may carry a larger color. */
static int test_color_bounds(const char *directory) {
    static const struct {
        const char *name;
        size_t offset;
        size_t count;
    } buffers[] = {
        {"frame color", STATE_FRAMES_OFFSET, STATE_FRAMES_BYTES},
        {"sprite color", STATE_SPRITE_COLOR_OFFSET, STATE_SPRITE_COLOR_BYTES}
    };
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    uint8_t *bad = NULL;
    uint8_t *before = NULL;
    uint8_t *after = NULL;
    cv_machine *target = NULL;
    size_t size = 0;
    size_t index;
    int result = 0;

    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge) ||
        !save_good_state(cartridge, &state, &size)) {
        goto cleanup;
    }
    bad = (uint8_t *)malloc(size);
    before = (uint8_t *)malloc(size);
    after = (uint8_t *)malloc(size);
    target = create_av_machine(cartridge);
    if (bad == NULL || before == NULL || after == NULL || target == NULL) {
        report_failure("color bounds: could not prepare the machine");
        goto cleanup;
    }
    for (index = 0; index < sizeof(buffers) / sizeof(buffers[0]); ++index) {
        const size_t offset = buffers[index].offset;
        const size_t count = buffers[index].count;
        const size_t last = offset + count - 1;
        const uint8_t *length = state + offset - 4;

        if (((size_t)length[0] | (size_t)length[1] << 8 | (size_t)length[2] << 16 |
             (size_t)length[3] << 24) != count) {
            report_failure("color bounds: a buffer offset does not match the schema");
            goto cleanup;
        }
        /* Controls: 15 at the same places is accepted, so a refusal below comes
           from the value and not from the offset or the CRC. */
        if (!color_load_is(target, state, bad, before, after, size, offset, 1,
                           CV_PALETTE_ENTRY_COUNT - 1, CV_STATUS_OK) ||
            !color_load_is(target, state, bad, before, after, size, last, 1,
                           CV_PALETTE_ENTRY_COUNT - 1, CV_STATUS_OK)) {
            fprintf(stderr, "color bounds: %s 15 was refused\n",
                    buffers[index].name);
            goto cleanup;
        }
        if (!color_load_is(target, state, bad, before, after, size, offset, 1,
                           CV_PALETTE_ENTRY_COUNT, CV_STATUS_STATE_INVALID) ||
            !color_load_is(target, state, bad, before, after, size, last, 1,
                           CV_PALETTE_ENTRY_COUNT, CV_STATUS_STATE_INVALID) ||
            !color_load_is(target, state, bad, before, after, size, offset, count,
                           UINT8_MAX, CV_STATUS_STATE_INVALID)) {
            fprintf(stderr,
                    "color bounds: a %s above 15 was not refused, or the refusal "
                    "changed the machine\n",
                    buffers[index].name);
            goto cleanup;
        }
    }
    result = 1;
cleanup:
    free(cartridge);
    free(state);
    free(bad);
    free(before);
    free(after);
    cv_machine_destroy(target);
    return result;
}

/* A load clears output availability so that no stale frame or PCM is published,
   and both flags are schema 1 fields. Saving right after a load therefore
   differs in those two bytes and the CRC. This is expected: hiding it would
   change state bytes or load behavior. */
static int test_resave(const char *directory) {
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    uint8_t *resave = NULL;
    uint8_t *again = NULL;
    cv_machine *first = NULL;
    cv_machine *second = NULL;
    size_t size = 0;
    size_t index;
    size_t differences = 0;
    int result = 0;

    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge) ||
        !save_good_state(cartridge, &state, &size)) {
        goto cleanup;
    }
    resave = (uint8_t *)malloc(size);
    again = (uint8_t *)malloc(size);
    first = create_av_machine(cartridge);
    second = create_av_machine(cartridge);
    if (resave == NULL || again == NULL || first == NULL || second == NULL ||
        cv_machine_load_state(first, state, size) != CV_STATUS_OK ||
        !saves_as(first, resave, size)) {
        report_failure("re-save: could not load and save again");
        goto cleanup;
    }
    for (index = 0; index < size; ++index) {
        if (index >= STATE_CRC_OFFSET && index < STATE_PAYLOAD_OFFSET) continue;
        if (state[index] == resave[index]) continue;
        if ((index != STATE_VIDEO_AVAILABLE_OFFSET &&
             index != STATE_AUDIO_AVAILABLE_OFFSET) ||
            state[index] != 1 || resave[index] != 0) {
            fprintf(stderr, "offset %zu: %u then %u\n", index, (unsigned)state[index],
                    (unsigned)resave[index]);
            report_failure("re-save: an unexpected byte changed");
            goto cleanup;
        }
        ++differences;
    }
    if (differences != 2) {
        report_failure("re-save: the output-availability bytes did not both change");
        goto cleanup;
    }
    if (cv_machine_load_state(second, resave, size) != CV_STATUS_OK ||
        !saves_as(second, again, size) || memcmp(resave, again, size) != 0) {
        report_failure("re-save: not a fixed point after one load");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(cartridge);
    free(state);
    free(resave);
    free(again);
    cv_machine_destroy(first);
    cv_machine_destroy(second);
    return result;
}

static int test_state_round_trip(const char *directory) {
    uint8_t *cartridge = NULL;
    uint8_t *state = NULL;
    cv_machine *saved = NULL;
    cv_machine *restored = NULL;
    cv_machine *unrestored = NULL;
    cv_machine *continued = NULL;
    size_t size = 0;
    int result = 0;

    if (!read_exact_file(directory, "av.bin", CV_CARTRIDGE_SIZE_BYTES, &cartridge)) {
        goto cleanup;
    }
    if (!save_at_pin(cartridge, &saved, &state, &size)) goto cleanup;
    restored = create_av_machine(cartridge);
    unrestored = create_av_machine(cartridge);
    continued = create_av_machine(cartridge);
    if (restored == NULL || unrestored == NULL || continued == NULL) {
        report_failure("state round trip: could not prepare the machines");
        goto cleanup;
    }
    if (cv_machine_load_state(restored, state, size) != CV_STATUS_OK) {
        report_failure("state round trip: load was refused");
        goto cleanup;
    }
    if (diverged_outputs(saved, restored) != 0) {
        report_failure("state round trip: restored machine diverged");
        goto cleanup;
    }
    if (cv_machine_load_state(continued, state, size) != CV_STATUS_OK ||
        !reaches_pinned_field(continued)) {
        report_failure("state round trip: continuation differs from the pinned field");
        goto cleanup;
    }
    /* Controls: one altered byte misses the pin, and a machine that never loaded
       the state differs in every compared output. */
    state[size / 2] ^= 1;
    if (fnv1a64(state, size) == STATE_SAVE_DIGEST) {
        report_failure("state round trip: digest control was not detected");
        goto cleanup;
    }
    if (diverged_outputs(saved, unrestored) !=
        (DIVERGED_RAM | DIVERGED_PIXELS | DIVERGED_AUDIO)) {
        report_failure("state round trip: unrestored control was not detected");
        goto cleanup;
    }
    result = 1;
cleanup:
    free(cartridge);
    free(state);
    cv_machine_destroy(saved);
    cv_machine_destroy(restored);
    cv_machine_destroy(unrestored);
    cv_machine_destroy(continued);
    return result;
}

static int run_small_stack(const char *directory) {
    if (!host_has_small_stack_threads()) {
        puts("small-stack check skipped: this host has no 65536-byte thread stack");
        return EXIT_SKIPPED;
    }
    if (!test_small_stack_load(directory) || !test_late_refusal(directory, 1)) {
        return EXIT_FAILURE;
    }
    puts("small-stack check passed: states loaded on a 65536-byte thread stack");
    return EXIT_SUCCESS;
}

int main(int argc, char **argv) {
    if (argc == 3 && strcmp(argv[2], "--small-stack") == 0) {
        return run_small_stack(argv[1]);
    }
    if (argc != 2) {
        report_failure("expected one generated fixture directory");
        return EXIT_FAILURE;
    }
    puts("BIOS_MODEL synthetic BIOS-like startup regression: model test, "
         "not stock-BIOS evidence");
    if (!test_palette() ||
        !test_constants(argv[1]) ||
        !test_positive(argv[1]) ||
        !test_refused_control(argv[1]) ||
        !test_bad_header_control(argv[1]) ||
        !test_no_nmi_control(argv[1]) ||
        !test_state_round_trip(argv[1]) ||
        !test_resave(argv[1]) ||
        !test_late_refusal(argv[1], 0) ||
        !test_color_bounds(argv[1])) {
        return EXIT_FAILURE;
    }
    puts("EVIDENCE boot.bios_model:passed");
    return EXIT_SUCCESS;
}

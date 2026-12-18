#include <colecoloco.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    PROBE_FIXTURE_FIELDS = 8,
    PROBE_FIXTURE_PRESS_AFTER = 3,
    PROBE_FIXTURE_MAX_GUEST_TICKS = 25000000,
    PROBE_FIXTURE_SAMPLES_PER_FIELD = 801,
    PROBE_FIXTURE_TOTAL_SAMPLES = 6408,
    PROBE_FIXTURE_TRIAL_COUNT = 4,
    PROBE_FIXTURE_PATH_BYTES = 4096
};

static const uint64_t PROBE_FIXTURE_FIELD_TICKS = UINT64_C(59736);
static const uint64_t PROBE_FIXTURE_CLOCK_HZ = UINT64_C(3579545);
static const uint32_t PROBE_FIXTURE_SAMPLE_RATE = UINT32_C(48000);

enum {
    PROBE_RAM_SETUP_MARKER = 0x60FF,
    PROBE_RAM_FIELD_COUNT_LOW = 0x6100,
    PROBE_RAM_FIELD_COUNT_HIGH = 0x6101,
    PROBE_RAM_PATTERN_STATE = 0x6102,
    PROBE_RAM_FIRE_EDGES = 0x6103,
    PROBE_RAM_KEYPAD1_EDGES = 0x6104,
    PROBE_RAM_KEYPAD2_SEEN = 0x6105,
    PROBE_RAM_FIRE_LATCH = 0x6106,
    PROBE_RAM_KEYPAD1_LATCH = 0x6107,
    PROBE_RAM_LAST_JOYSTICK = 0x6108,
    PROBE_RAM_LAST_KEYPAD = 0x6109
};

typedef struct work_counter {
    uint64_t guest_ticks;
} work_counter;

typedef struct probe_trial {
    const char *name;
    uint8_t fire_buttons;
    uint16_t keypad_keys;
} probe_trial;

typedef struct probe_ram_marker {
    uint16_t address;
    uint8_t value;
} probe_ram_marker;

typedef struct probe_expectation {
    /* Indexed by field 1..8; a zero entry means no uniform-index assertion. */
    const uint8_t *control_uniform;
    const uint8_t *trial_uniform;
    const probe_ram_marker *markers;
    size_t marker_count;
} probe_expectation;

typedef struct probe_pair_result {
    unsigned first_changed;
    unsigned changed;
    unsigned self_changed;
    uint64_t nonzero_samples;
    uint64_t nonzero_field1;
    uint64_t guest_ticks;
} probe_pair_result;

static const probe_trial PROBE_TRIALS[PROBE_FIXTURE_TRIAL_COUNT] = {
    {"control", 0, 0},
    {"fire", CV_FIRE_LEFT, 0},
    {"keypad1", 0, CV_KEYPAD_1},
    {"keypad2", 0, CV_KEYPAD_2}
};

/* Every visible pixel is palette index 2 for a solid $FF title. */
static const uint8_t PROBE_UNIFORM_TWO[PROBE_FIXTURE_FIELDS + 1] =
    {0, 0, 2, 2, 2, 2, 2, 2, 2};
/* The animated guest toggles once per observed F: even fields index 2, odd index 4. */
static const uint8_t PROBE_UNIFORM_ANIMATED[PROBE_FIXTURE_FIELDS + 1] =
    {0, 0, 2, 4, 2, 4, 2, 4, 2};
/* A held press after field 3 first changes field 5: index 2 in fields 2-4, index 4 after. */
static const uint8_t PROBE_UNIFORM_RESPONSIVE_TRIAL[PROBE_FIXTURE_FIELDS + 1] =
    {0, 0, 2, 2, 2, 4, 4, 4, 4};

static const probe_ram_marker PROBE_STATIC_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 0},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 0},
    {PROBE_RAM_FIRE_EDGES, 0},
    {PROBE_RAM_KEYPAD1_EDGES, 0},
    {PROBE_RAM_KEYPAD2_SEEN, 0},
    {PROBE_RAM_FIRE_LATCH, 0},
    {PROBE_RAM_KEYPAD1_LATCH, 0},
    {PROBE_RAM_LAST_JOYSTICK, 0},
    {PROBE_RAM_LAST_KEYPAD, 0}
};

static const probe_ram_marker PROBE_ANIMATED_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 8},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 1}
};

static const probe_ram_marker PROBE_RESPONSIVE_CONTROL_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 8},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 0},
    {PROBE_RAM_FIRE_EDGES, 0},
    {PROBE_RAM_KEYPAD1_EDGES, 0},
    {PROBE_RAM_KEYPAD2_SEEN, 0},
    {PROBE_RAM_FIRE_LATCH, 0},
    {PROBE_RAM_KEYPAD1_LATCH, 0},
    {PROBE_RAM_LAST_JOYSTICK, UINT8_C(0x7F)},
    {PROBE_RAM_LAST_KEYPAD, UINT8_C(0x7F)}
};

static const probe_ram_marker PROBE_RESPONSIVE_FIRE_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 8},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 1},
    {PROBE_RAM_FIRE_EDGES, 1},
    {PROBE_RAM_KEYPAD1_EDGES, 0},
    {PROBE_RAM_KEYPAD2_SEEN, 0},
    {PROBE_RAM_FIRE_LATCH, 1},
    {PROBE_RAM_KEYPAD1_LATCH, 0},
    {PROBE_RAM_LAST_JOYSTICK, UINT8_C(0x3F)},
    {PROBE_RAM_LAST_KEYPAD, UINT8_C(0x7F)}
};

static const probe_ram_marker PROBE_RESPONSIVE_KEYPAD1_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 8},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 1},
    {PROBE_RAM_FIRE_EDGES, 0},
    {PROBE_RAM_KEYPAD1_EDGES, 1},
    {PROBE_RAM_KEYPAD2_SEEN, 0},
    {PROBE_RAM_FIRE_LATCH, 0},
    {PROBE_RAM_KEYPAD1_LATCH, 1},
    {PROBE_RAM_LAST_JOYSTICK, UINT8_C(0x7F)},
    {PROBE_RAM_LAST_KEYPAD, UINT8_C(0x7D)}
};

static const probe_ram_marker PROBE_RESPONSIVE_KEYPAD2_MARKERS[] = {
    {PROBE_RAM_SETUP_MARKER, UINT8_C(0xA5)},
    {PROBE_RAM_FIELD_COUNT_LOW, 8},
    {PROBE_RAM_FIELD_COUNT_HIGH, 0},
    {PROBE_RAM_PATTERN_STATE, 0},
    {PROBE_RAM_FIRE_EDGES, 0},
    {PROBE_RAM_KEYPAD1_EDGES, 0},
    {PROBE_RAM_KEYPAD2_SEEN, 5},
    {PROBE_RAM_FIRE_LATCH, 0},
    {PROBE_RAM_KEYPAD1_LATCH, 0},
    {PROBE_RAM_LAST_JOYSTICK, UINT8_C(0x7F)},
    {PROBE_RAM_LAST_KEYPAD, UINT8_C(0x77)}
};

static void report_failure(const char *message) {
    fprintf(stderr, "probe fixture consumer assertion failed: %s\n", message);
}

/* A zero first-change field means the trial never changed; keep the "none"
 * label but derive it from the observed variable rather than hardcoding it. */
static const char *first_change_label(unsigned first, char *buffer, size_t size) {
    if (first == 0) {
        return "none";
    }
    snprintf(buffer, size, "%u", first);
    return buffer;
}

static int read_exact_file(const char *directory, const char *name, size_t expected_size,
                           uint8_t **out_bytes) {
    char path[PROBE_FIXTURE_PATH_BYTES];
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
        report_failure("could not open an installed probe fixture");
        return 0;
    }
    bytes = (uint8_t *)malloc(expected_size);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate an installed probe fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, expected_size, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != expected_size || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        report_failure("installed probe fixture does not have its exact admitted extent");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int make_machine(const uint8_t *firmware, const uint8_t *cartridge,
                        cv_machine **out_machine) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    *out_machine = NULL;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){firmware, CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        report_failure("exact copied firmware did not create a normal-route probe machine");
        return 0;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        report_failure("could not load the exact-size installed probe cartridge");
        cv_machine_destroy(machine);
        return 0;
    }
    *out_machine = machine;
    return 1;
}

static void neutral_inputs(cv_controller_inputs *inputs) {
    unsigned int port;
    for (port = 0; port < 2; ++port) {
        inputs->ports[port].directions = 0;
        inputs->ports[port].fire_buttons = 0;
        inputs->ports[port].keypad_keys = 0;
    }
}

static void build_trial_inputs(cv_controller_inputs *inputs, const probe_trial *trial) {
    neutral_inputs(inputs);
    inputs->ports[0].fire_buttons = trial->fire_buttons;
    inputs->ports[0].keypad_keys = trial->keypad_keys;
}

static int set_inputs(cv_machine *machine, const cv_controller_inputs *inputs,
                      const char *when) {
    if (cv_machine_set_controller_inputs(machine, inputs) != CV_STATUS_OK) {
        fprintf(stderr, "probe fixture consumer assertion failed: setter %s failed\n", when);
        return 0;
    }
    return 1;
}

static int advance_exact(cv_machine *machine, uint64_t ticks, work_counter *work,
                         const char *when) {
    cv_advance_result result;
    if (ticks == 0 || ticks > CV_MAX_ADVANCE_TICKS) {
        fprintf(stderr, "probe fixture consumer assertion failed: %s requested an invalid budget\n",
                when);
        return 0;
    }
    if (work->guest_ticks > (uint64_t)PROBE_FIXTURE_MAX_GUEST_TICKS - ticks) {
        report_failure("aggregate probe guest work would exceed 25000000 T-states");
        return 0;
    }
    if (cv_machine_advance(machine, ticks, &result) != CV_STATUS_OK ||
        result.ticks_advanced != ticks ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        fprintf(stderr, "probe fixture consumer assertion failed: %s advance failed\n", when);
        return 0;
    }
    work->guest_ticks += ticks;
    return 1;
}

static int copy_frame(cv_machine *machine, uint8_t *pixels, unsigned field,
                      const char *label) {
    cv_video_frame_info info;
    if (cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, &info) !=
            CV_STATUS_OK) {
        fprintf(stderr, "probe fixture consumer assertion failed: %s frame copy failed\n", label);
        return 0;
    }
    if (info.width != CV_VIDEO_WIDTH || info.height != CV_VIDEO_HEIGHT ||
        info.row_bytes != CV_VIDEO_ROW_BYTES || info.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info.frame_number != (uint64_t)field ||
        info.completed_at_tick != (uint64_t)field * PROBE_FIXTURE_FIELD_TICKS) {
        fprintf(stderr,
                "probe fixture consumer assertion failed: %s field %u frame metadata mismatch frame=%llu tick=%llu\n",
                label, field, (unsigned long long)info.frame_number,
                (unsigned long long)info.completed_at_tick);
        return 0;
    }
    return 1;
}

static int copy_audio(cv_machine *machine, int16_t *samples, unsigned field,
                      uint64_t *out_nonzero, const char *label) {
    cv_audio_block_info info;
    const uint64_t begin = (uint64_t)(field - 1) * PROBE_FIXTURE_FIELD_TICKS;
    const uint64_t end = (uint64_t)field * PROBE_FIXTURE_FIELD_TICKS;
    const uint64_t first = begin * PROBE_FIXTURE_SAMPLE_RATE / PROBE_FIXTURE_CLOCK_HZ;
    const uint64_t count = end * PROBE_FIXTURE_SAMPLE_RATE / PROBE_FIXTURE_CLOCK_HZ - first;
    uint64_t index;
    uint64_t nonzero = 0;
    if (cv_machine_copy_audio_block(machine, samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &info) != CV_STATUS_OK) {
        fprintf(stderr, "probe fixture consumer assertion failed: %s audio copy failed\n", label);
        return 0;
    }
    if (count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        info.sample_rate_hz != PROBE_FIXTURE_SAMPLE_RATE ||
        info.format != CV_AUDIO_FORMAT_S16_MONO || info.reserved != 0 ||
        info.sample_count != count || info.first_sample_index != first ||
        info.guest_tick_begin != begin || info.guest_tick_end != end ||
        count != PROBE_FIXTURE_SAMPLES_PER_FIELD) {
        fprintf(stderr,
                "probe fixture consumer assertion failed: %s field %u audio block mismatch count=%u expected=%llu\n",
                label, field, (unsigned int)info.sample_count, (unsigned long long)count);
        return 0;
    }
    for (index = 0; index < count; ++index) {
        if (samples[index] != 0) ++nonzero;
    }
    *out_nonzero = nonzero;
    return 1;
}

static int uniform_index(const uint8_t *pixels, uint8_t expected, unsigned field,
                         const char *label) {
    size_t index;
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        if (pixels[index] != expected) {
            fprintf(stderr,
                    "probe fixture consumer assertion failed: %s field %u pixel %zu expected index %u got %u\n",
                    label, field, index, (unsigned int)expected, (unsigned int)pixels[index]);
            return 0;
        }
    }
    return 1;
}

static int byte_is(const cv_machine *machine, uint16_t address, uint8_t expected,
                   const char *label) {
    uint8_t actual = UINT8_C(0xFF);
    if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK) {
        fprintf(stderr, "probe fixture consumer assertion failed: RAM peek $%04X failed for %s\n",
                (unsigned int)address, label);
        return 0;
    }
    if (actual != expected) {
        fprintf(stderr,
                "probe fixture consumer assertion failed: %s RAM $%04X expected $%02X got $%02X\n",
                label, (unsigned int)address, (unsigned int)expected, (unsigned int)actual);
        return 0;
    }
    return 1;
}

static unsigned count_pairs(const uint8_t *image, size_t size, uint8_t opcode, uint8_t port) {
    unsigned count = 0;
    size_t index;
    for (index = 0; index + 1u < size; ++index) {
        if (image[index] == opcode && image[index + 1u] == port) ++count;
    }
    return count;
}

static int run_pair(const uint8_t *firmware, const uint8_t *cartridge,
                    const cv_controller_inputs *trial_input, unsigned press_after,
                    const probe_expectation *expectation, probe_pair_result *out,
                    work_counter *work) {
    cv_machine *control = NULL;
    cv_machine *trial = NULL;
    cv_controller_inputs neutral;
    uint8_t *control_pixels = NULL;
    uint8_t *trial_pixels = NULL;
    uint8_t *previous_pixels = NULL;
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    unsigned field;
    size_t marker_index;
    int result = 0;

    memset(out, 0, sizeof(*out));
    control_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    trial_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    previous_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (control_pixels == NULL || trial_pixels == NULL || previous_pixels == NULL) {
        report_failure("could not allocate probe frame comparison buffers");
        goto cleanup;
    }
    if (!make_machine(firmware, cartridge, &control) ||
        !make_machine(firmware, cartridge, &trial)) {
        goto cleanup;
    }
    neutral_inputs(&neutral);
    if (!set_inputs(control, &neutral, "control neutral") ||
        !set_inputs(trial, &neutral, "trial neutral")) {
        goto cleanup;
    }

    for (field = 1; field <= PROBE_FIXTURE_FIELDS; ++field) {
        uint64_t control_nonzero = 0;
        uint64_t trial_nonzero = 0;
        if (field == press_after + 1u &&
            !set_inputs(trial, trial_input, "trial held snapshot")) {
            goto cleanup;
        }
        if (!advance_exact(control, PROBE_FIXTURE_FIELD_TICKS, work, "control field") ||
            !advance_exact(trial, PROBE_FIXTURE_FIELD_TICKS, work, "trial field") ||
            !copy_frame(control, control_pixels, field, "control") ||
            !copy_frame(trial, trial_pixels, field, "trial") ||
            !copy_audio(control, samples, field, &control_nonzero, "control") ||
            !copy_audio(trial, samples, field, &trial_nonzero, "trial")) {
            goto cleanup;
        }
        out->nonzero_samples += trial_nonzero;
        if (field == 1) out->nonzero_field1 = trial_nonzero;
        if (field >= 2) {
            if (expectation->control_uniform[field] != 0 &&
                !uniform_index(control_pixels, expectation->control_uniform[field], field,
                               "control")) {
                goto cleanup;
            }
            if (expectation->trial_uniform[field] != 0 &&
                !uniform_index(trial_pixels, expectation->trial_uniform[field], field,
                               "trial")) {
                goto cleanup;
            }
            if (memcmp(control_pixels, trial_pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
                if (out->first_changed == 0) out->first_changed = field;
                ++out->changed;
            }
        }
        if (field >= 3 &&
            memcmp(previous_pixels, trial_pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
            ++out->self_changed;
        }
        memcpy(previous_pixels, trial_pixels, CV_VIDEO_PIXEL_BYTES);
    }
    for (marker_index = 0; marker_index < expectation->marker_count; ++marker_index) {
        if (!byte_is(trial, expectation->markers[marker_index].address,
                     expectation->markers[marker_index].value, "trial marker")) {
            goto cleanup;
        }
    }
    out->guest_ticks = work->guest_ticks;
    result = 1;

cleanup:
    cv_machine_destroy(control);
    cv_machine_destroy(trial);
    free(previous_pixels);
    free(trial_pixels);
    free(control_pixels);
    return result;
}

static int run_fixture_matrix(const uint8_t *firmware, const uint8_t *cartridge,
                              const uint8_t *control_uniform,
                              const uint8_t *trial_uniform,
                              const probe_ram_marker *markers, size_t marker_count,
                              unsigned expected_changed, unsigned expected_self_changed,
                              unsigned *out_changed, unsigned *out_self_changed,
                              uint64_t *out_nonzero, work_counter *work) {
    unsigned trial_index;
    for (trial_index = 0; trial_index < PROBE_FIXTURE_TRIAL_COUNT; ++trial_index) {
        cv_controller_inputs trial_input;
        probe_expectation expectation;
        probe_pair_result pair;
        build_trial_inputs(&trial_input, &PROBE_TRIALS[trial_index]);
        expectation.control_uniform = control_uniform;
        expectation.trial_uniform = trial_uniform;
        expectation.markers = markers;
        expectation.marker_count = marker_count;
        if (!run_pair(firmware, cartridge, &trial_input, PROBE_FIXTURE_PRESS_AFTER,
                      &expectation, &pair, work)) {
            return 0;
        }
        if (pair.changed != expected_changed || pair.self_changed != expected_self_changed ||
            pair.nonzero_samples != 0) {
            fprintf(stderr,
                    "probe fixture consumer assertion failed: %s trial changed=%u self_changed=%u nonzero=%llu\n",
                    PROBE_TRIALS[trial_index].name, pair.changed, pair.self_changed,
                    (unsigned long long)pair.nonzero_samples);
            return 0;
        }
        *out_changed += pair.changed;
        *out_self_changed = pair.self_changed;
        *out_nonzero += pair.nonzero_samples;
    }
    return 1;
}

static int run_responsive_trial(const uint8_t *firmware, const uint8_t *responsive,
                                const probe_trial *trial, const uint8_t *trial_uniform,
                                const probe_ram_marker *markers, size_t marker_count,
                                unsigned expected_first, unsigned expected_changed,
                                unsigned *out_first, unsigned *out_changed,
                                uint64_t *out_nonzero, uint64_t *out_field1_nonzero,
                                work_counter *work) {
    cv_controller_inputs trial_input;
    probe_expectation expectation;
    probe_pair_result pair;
    build_trial_inputs(&trial_input, trial);
    expectation.control_uniform = PROBE_UNIFORM_TWO;
    expectation.trial_uniform = trial_uniform;
    expectation.markers = markers;
    expectation.marker_count = marker_count;
    if (!run_pair(firmware, responsive, &trial_input, PROBE_FIXTURE_PRESS_AFTER,
                  &expectation, &pair, work)) {
        return 0;
    }
    if (pair.first_changed != expected_first || pair.changed != expected_changed ||
        pair.nonzero_samples == 0 || pair.nonzero_field1 == 0) {
        fprintf(stderr,
                "probe fixture consumer assertion failed: responsive %s trial first_changed=%u changed=%u nonzero=%llu field1_nonzero=%llu\n",
                trial->name, pair.first_changed, pair.changed,
                (unsigned long long)pair.nonzero_samples,
                (unsigned long long)pair.nonzero_field1);
        return 0;
    }
    *out_first = pair.first_changed;
    *out_changed = pair.changed;
    *out_nonzero = pair.nonzero_samples;
    *out_field1_nonzero = pair.nonzero_field1;
    return 1;
}

int main(int argc, char **argv) {
    int exit_status = EXIT_FAILURE;
    uint8_t *firmware = NULL;
    uint8_t *responsive = NULL;
    uint8_t *static_image = NULL;
    uint8_t *animated = NULL;
    work_counter work;
    unsigned static_changed = 0;
    unsigned animated_changed = 0;
    unsigned static_self = 0;
    unsigned animated_self = 0;
    uint64_t nonzero_static = 0;
    uint64_t nonzero_animated = 0;
    unsigned responsive_fire_first = 0;
    unsigned responsive_fire_changed = 0;
    unsigned responsive_keypad1_first = 0;
    unsigned responsive_keypad1_changed = 0;
    unsigned responsive_keypad2_first = 0;
    unsigned responsive_keypad2_changed = 0;
    unsigned responsive_control_first = 0;
    unsigned responsive_control_changed = 0;
    uint64_t nonzero_responsive = 0;
    uint64_t responsive_field1_nonzero = 0;
    uint64_t responsive_other_nonzero = 0;
    uint64_t responsive_other_field1 = 0;
    unsigned opcode_psg[3];
    unsigned opcode_read[3];
    char keypad2_first_label[16];

    memset(&work, 0, sizeof(work));
    if (argc != 2) {
        report_failure("expected one installed diagnostic data directory");
        return EXIT_FAILURE;
    }
    if (!read_exact_file(argv[1], "firmware.bin", CV_FIRMWARE_SIZE_BYTES, &firmware) ||
        !read_exact_file(argv[1], "probe-responsive.bin", CV_CARTRIDGE_SIZE_BYTES, &responsive) ||
        !read_exact_file(argv[1], "probe-static.bin", CV_CARTRIDGE_SIZE_BYTES, &static_image) ||
        !read_exact_file(argv[1], "probe-animated.bin", CV_CARTRIDGE_SIZE_BYTES, &animated)) {
        goto cleanup;
    }

    if (!run_fixture_matrix(firmware, static_image, PROBE_UNIFORM_TWO, PROBE_UNIFORM_TWO,
                            PROBE_STATIC_MARKERS,
                            sizeof(PROBE_STATIC_MARKERS) / sizeof(PROBE_STATIC_MARKERS[0]),
                            0, 0, &static_changed, &static_self, &nonzero_static, &work)) {
        goto cleanup;
    }
    if (!run_fixture_matrix(firmware, animated, PROBE_UNIFORM_ANIMATED, PROBE_UNIFORM_ANIMATED,
                            PROBE_ANIMATED_MARKERS,
                            sizeof(PROBE_ANIMATED_MARKERS) / sizeof(PROBE_ANIMATED_MARKERS[0]),
                            0, 6, &animated_changed, &animated_self, &nonzero_animated, &work)) {
        goto cleanup;
    }

    if (!run_responsive_trial(firmware, responsive, &PROBE_TRIALS[0], PROBE_UNIFORM_TWO,
                              PROBE_RESPONSIVE_CONTROL_MARKERS,
                              sizeof(PROBE_RESPONSIVE_CONTROL_MARKERS) /
                                  sizeof(PROBE_RESPONSIVE_CONTROL_MARKERS[0]),
                              0, 0, &responsive_control_first, &responsive_control_changed,
                              &responsive_other_nonzero, &responsive_other_field1, &work) ||
        !run_responsive_trial(firmware, responsive, &PROBE_TRIALS[1],
                              PROBE_UNIFORM_RESPONSIVE_TRIAL,
                              PROBE_RESPONSIVE_FIRE_MARKERS,
                              sizeof(PROBE_RESPONSIVE_FIRE_MARKERS) /
                                  sizeof(PROBE_RESPONSIVE_FIRE_MARKERS[0]),
                              5, 4, &responsive_fire_first, &responsive_fire_changed,
                              &nonzero_responsive, &responsive_field1_nonzero, &work) ||
        !run_responsive_trial(firmware, responsive, &PROBE_TRIALS[2],
                              PROBE_UNIFORM_RESPONSIVE_TRIAL,
                              PROBE_RESPONSIVE_KEYPAD1_MARKERS,
                              sizeof(PROBE_RESPONSIVE_KEYPAD1_MARKERS) /
                                  sizeof(PROBE_RESPONSIVE_KEYPAD1_MARKERS[0]),
                              5, 4, &responsive_keypad1_first, &responsive_keypad1_changed,
                              &responsive_other_nonzero, &responsive_other_field1, &work) ||
        !run_responsive_trial(firmware, responsive, &PROBE_TRIALS[3], PROBE_UNIFORM_TWO,
                              PROBE_RESPONSIVE_KEYPAD2_MARKERS,
                              sizeof(PROBE_RESPONSIVE_KEYPAD2_MARKERS) /
                                  sizeof(PROBE_RESPONSIVE_KEYPAD2_MARKERS[0]),
                              0, 0, &responsive_keypad2_first, &responsive_keypad2_changed,
                              &responsive_other_nonzero, &responsive_other_field1, &work)) {
        goto cleanup;
    }

    opcode_psg[0] = count_pairs(responsive, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xD3), UINT8_C(0xE0));
    opcode_read[0] = count_pairs(responsive, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xDB), UINT8_C(0xE0));
    opcode_psg[1] = count_pairs(static_image, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xD3), UINT8_C(0xE0));
    opcode_read[1] = count_pairs(static_image, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xDB), UINT8_C(0xE0));
    opcode_psg[2] = count_pairs(animated, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xD3), UINT8_C(0xE0));
    opcode_read[2] = count_pairs(animated, CV_CARTRIDGE_SIZE_BYTES, UINT8_C(0xDB), UINT8_C(0xE0));
    if (opcode_psg[0] != 4 || opcode_read[0] != 2 ||
        opcode_psg[1] != 0 || opcode_read[1] != 0 ||
        opcode_psg[2] != 0 || opcode_read[2] != 0) {
        report_failure("installed probe opcode pairs differ from the admitted oracle");
        goto cleanup;
    }
    if (static_changed != 0 || nonzero_static != 0 || animated_changed != 0 ||
        nonzero_animated != 0 || animated_self != 6 ||
        responsive_fire_first != 5 || responsive_fire_changed != 4 ||
        responsive_keypad1_first != 5 || responsive_keypad1_changed != 4 ||
        responsive_keypad2_first != 0 || responsive_keypad2_changed != 0 ||
        responsive_control_first != 0 || responsive_control_changed != 0 ||
        nonzero_responsive == 0 || responsive_field1_nonzero == 0) {
        report_failure("probe matrix totals differ from the admitted oracle");
        goto cleanup;
    }

    printf("PROBE_FIXTURE_RESULT responsive_fire=%u/%u responsive_keypad1=%u/%u "
           "responsive_keypad2=%s/%u responsive_control=%u static=%u animated=%u "
           "animated_self_changed=%u nonzero_responsive=%llu nonzero_static=%llu "
           "nonzero_animated=%llu opcodes=%u/%u,%u/%u,%u/%u guest_ticks=%llu\n",
           responsive_fire_first, responsive_fire_changed,
           responsive_keypad1_first, responsive_keypad1_changed,
           first_change_label(responsive_keypad2_first, keypad2_first_label,
                              sizeof(keypad2_first_label)),
           responsive_keypad2_changed,
           responsive_control_changed, static_changed, animated_changed, animated_self,
           (unsigned long long)nonzero_responsive,
           (unsigned long long)nonzero_static, (unsigned long long)nonzero_animated,
           opcode_psg[0], opcode_read[0], opcode_psg[1], opcode_read[1],
           opcode_psg[2], opcode_read[2], (unsigned long long)work.guest_ticks);
    puts("PROBE_FIXTURE_PROOF original-probe-fixtures:passed");
    exit_status = EXIT_SUCCESS;

cleanup:
    free(animated);
    free(static_image);
    free(responsive);
    free(firmware);
    return exit_status;
}

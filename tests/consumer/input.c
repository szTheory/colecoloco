#include <colecoloco.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    INPUT_RAM_P1_JOYSTICK = 0x6080,
    INPUT_RAM_P2_JOYSTICK = 0x6081,
    INPUT_RAM_P1_KEYPAD = 0x6082,
    INPUT_RAM_P2_KEYPAD = 0x6083,
    INPUT_RAM_PROGRESS_LOW = 0x6084,
    INPUT_RAM_PROGRESS_HIGH = 0x6085,
    INPUT_PROBE_MARKER = 0x6100,
    INPUT_PROBE_RESULT = 0x6080,
    INPUT_CONTROL_COUNT = 48,
    INPUT_MAX_GUEST_TICKS = 25000000,
    INPUT_PROBE_NOP_COUNT = 2048
};

static const uint64_t INPUT_FIELD_TICKS = UINT64_C(59736);

typedef struct work_counter {
    uint64_t guest_ticks;
} work_counter;

typedef struct input_control {
    const char *name;
    unsigned int port;
    cv_controller_state state;
    uint8_t scan_bytes[4];
} input_control;

typedef struct phase_counts {
    unsigned int controls;
    unsigned int press;
    unsigned int hold;
    unsigned int release;
    unsigned int paired;
} phase_counts;

static void report_failure(const char *message) {
    fprintf(stderr, "input consumer assertion failed: %s\n", message);
}

static int fail_status(const char *operation, cv_status status) {
    fprintf(stderr, "input consumer assertion failed: %s returned status %d\n",
            operation, (int)status);
    return 0;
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
        report_failure("could not open the explicit input fixture path");
        return 0;
    }
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        fclose(file);
        report_failure("could not allocate input fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        report_failure("input fixture must contain exactly 32768 bytes");
        return 0;
    }
    *out_bytes = bytes;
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

static int set_inputs(cv_machine *machine, const cv_controller_inputs *inputs,
                      const char *when) {
    cv_status status = cv_machine_set_controller_inputs(machine, inputs);
    if (status != CV_STATUS_OK) {
        fprintf(stderr,
                "input consumer assertion failed: setter %s returned status %d\n",
                when, (int)status);
        return 0;
    }
    return 1;
}

static int advance_ticks_result(cv_machine *machine, uint64_t ticks,
                                work_counter *work, const char *when,
                                cv_advance_result *out_result) {
    cv_advance_result result;
    cv_status status;

    if (ticks == 0 || ticks > CV_MAX_ADVANCE_TICKS) {
        fprintf(stderr,
                "input consumer assertion failed: %s requested %llu ticks outside the public per-call bound\n",
                when, (unsigned long long)ticks);
        return 0;
    }
    if (work->guest_ticks > INPUT_MAX_GUEST_TICKS - ticks) {
        report_failure("aggregate guest work would exceed 25000000 T-states");
        return 0;
    }
    status = cv_machine_advance(machine, ticks, &result);
    if (status != CV_STATUS_OK || result.ticks_advanced != ticks ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        fprintf(stderr,
                "input consumer assertion failed: %s advance of %llu returned status %d and %llu ticks\n",
                when, (unsigned long long)ticks, (int)status,
                (unsigned long long)(status == CV_STATUS_OK ? result.ticks_advanced : 0));
        return 0;
    }
    work->guest_ticks += ticks;
    if (out_result != NULL) *out_result = result;
    return 1;
}

static int advance_ticks(cv_machine *machine, uint64_t ticks,
                         work_counter *work, const char *when) {
    return advance_ticks_result(machine, ticks, work, when, NULL);
}

static int advance_fields(cv_machine *machine, unsigned int fields,
                          work_counter *work, const char *when) {
    unsigned int field;
    for (field = 0; field < fields; ++field) {
        if (!advance_ticks(machine, INPUT_FIELD_TICKS, work, when)) return 0;
    }
    return 1;
}

static int read_byte(const cv_machine *machine, uint16_t address, uint8_t *out) {
    cv_status status = cv_machine_peek_ram(machine, address, out);
    if (status != CV_STATUS_OK) {
        fprintf(stderr,
                "input consumer assertion failed: RAM peek $%04X returned status %d\n",
                (unsigned int)address, (int)status);
        return 0;
    }
    return 1;
}

static int read_scan(const cv_machine *machine, uint8_t bytes[4], uint16_t *progress) {
    uint8_t low;
    uint8_t high;
    if (!read_byte(machine, INPUT_RAM_P1_JOYSTICK, &bytes[0]) ||
        !read_byte(machine, INPUT_RAM_P2_JOYSTICK, &bytes[1]) ||
        !read_byte(machine, INPUT_RAM_P1_KEYPAD, &bytes[2]) ||
        !read_byte(machine, INPUT_RAM_P2_KEYPAD, &bytes[3]) ||
        !read_byte(machine, INPUT_RAM_PROGRESS_LOW, &low) ||
        !read_byte(machine, INPUT_RAM_PROGRESS_HIGH, &high)) {
        return 0;
    }
    *progress = (uint16_t)((uint16_t)low | ((uint16_t)high << 8));
    return 1;
}

static int scan_matches(const uint8_t actual[4], const uint8_t expected[4]) {
    unsigned int index;
    for (index = 0; index < 4; ++index) {
        if (actual[index] != expected[index]) {
            fprintf(stderr,
                    "INPUT_SCAN port=P%u mode=%s expected=%02X actual=%02X\n",
                    index % 2u + 1u, index < 2u ? "joystick" : "keypad",
                    (unsigned int)expected[index], (unsigned int)actual[index]);
            return 0;
        }
    }
    return 1;
}

static int frame_metadata_is_valid(const cv_video_frame_info *info) {
    if (info->width != CV_VIDEO_WIDTH || info->height != CV_VIDEO_HEIGHT ||
        info->row_bytes != CV_VIDEO_ROW_BYTES ||
        info->pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info->format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info->frame_number == 0 || info->completed_at_tick == 0) {
        fprintf(stderr,
                "input consumer assertion failed: invalid frame metadata %ux%u stride %u bytes %u format %u frame %llu tick %llu\n",
                (unsigned int)info->width, (unsigned int)info->height,
                (unsigned int)info->row_bytes, (unsigned int)info->pixel_bytes,
                (unsigned int)info->format,
                (unsigned long long)info->frame_number,
                (unsigned long long)info->completed_at_tick);
        return 0;
    }
    return 1;
}

static int check_pixels(const cv_machine *machine, const uint8_t expected[4],
                        uint8_t *pixels, cv_video_frame_info *info) {
    unsigned int y;
    unsigned int x;
    cv_status status = cv_machine_copy_video_frame(machine, pixels,
                                                    CV_VIDEO_PIXEL_BYTES, info);
    if (status != CV_STATUS_OK) return fail_status("copy completed input frame", status);
    if (!frame_metadata_is_valid(info)) return 0;

    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t wanted = UINT8_C(4);
            const uint8_t actual = pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x];
            if (y < 8u && x < 32u) {
                const unsigned int tile = x / 8u;
                const unsigned int bit = 7u - (x % 8u);
                if ((expected[tile] & (uint8_t)(1u << bit)) != 0) {
                    wanted = UINT8_C(2);
                }
            }
            if (actual != wanted) {
                fprintf(stderr,
                        "input pixel mismatch at (%u,%u): expected %u got %u from scan byte %u\n",
                        x, y, (unsigned int)wanted, (unsigned int)actual,
                        (y < 8u && x < 32u) ? x / 8u : 4u);
                return 0;
            }
        }
    }
    return 1;
}

static int check_observation(cv_machine *machine, const uint8_t expected[4],
                             uint16_t *previous_progress, int require_fresh,
                             int with_pixels, uint8_t *pixels,
                             cv_video_frame_info *info) {
    uint8_t actual[4];
    uint16_t progress;
    if (!read_scan(machine, actual, &progress)) return 0;
    if (!scan_matches(actual, expected)) return 0;
    if (progress == 0 || (require_fresh && progress == *previous_progress)) {
        fprintf(stderr,
                "input scan progress did not advance: previous %u actual %u\n",
                (unsigned int)*previous_progress, (unsigned int)progress);
        return 0;
    }
    *previous_progress = progress;
    if (with_pixels && !check_pixels(machine, expected, pixels, info)) return 0;
    return 1;
}

static int make_machine(const uint8_t *fixture, cv_machine **out_machine) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;

    *out_machine = NULL;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        return fail_status("create input machine", status);
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        cv_machine_destroy(machine);
        return fail_status("load input fixture", status);
    }
    *out_machine = machine;
    return 1;
}

static cv_controller_state controller_state(uint8_t directions,
                                            uint8_t fire_buttons,
                                            uint16_t keypad_keys) {
    cv_controller_state state;
    state.directions = directions;
    state.fire_buttons = fire_buttons;
    state.keypad_keys = keypad_keys;
    return state;
}

static void add_control(input_control controls[INPUT_CONTROL_COUNT],
                        unsigned int *count, const char *name,
                        unsigned int port, cv_controller_state state,
                        uint8_t joystick_byte, uint8_t keypad_byte) {
    input_control *control = &controls[*count];
    control->name = name;
    control->port = port;
    control->state = state;
    control->scan_bytes[0] = UINT8_C(0x7F);
    control->scan_bytes[1] = UINT8_C(0x7F);
    control->scan_bytes[2] = UINT8_C(0x7F);
    control->scan_bytes[3] = UINT8_C(0x7F);
    control->scan_bytes[port] = joystick_byte;
    control->scan_bytes[port + 2u] = keypad_byte;
    ++*count;
}

static int build_controls(input_control controls[INPUT_CONTROL_COUNT]) {
    static const uint8_t direction_masks[8] = {
        CV_DIRECTION_NORTH,
        CV_DIRECTION_NORTH | CV_DIRECTION_EAST,
        CV_DIRECTION_EAST,
        CV_DIRECTION_EAST | CV_DIRECTION_SOUTH,
        CV_DIRECTION_SOUTH,
        CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
        CV_DIRECTION_WEST,
        CV_DIRECTION_NORTH | CV_DIRECTION_WEST
    };
    static const uint8_t direction_bytes[8] = {
        0x7E, 0x7C, 0x7D, 0x79, 0x7B, 0x73, 0x77, 0x76
    };
    static const char *const direction_names[8] = {
        "north", "north-east", "east", "south-east",
        "south", "south-west", "west", "north-west"
    };
    static const uint16_t key_masks[12] = {
        CV_KEYPAD_0, CV_KEYPAD_1, CV_KEYPAD_2, CV_KEYPAD_3,
        CV_KEYPAD_4, CV_KEYPAD_5, CV_KEYPAD_6, CV_KEYPAD_7,
        CV_KEYPAD_8, CV_KEYPAD_9, CV_KEYPAD_STAR, CV_KEYPAD_HASH
    };
    static const uint8_t key_bytes[12] = {
        0x7A, 0x7D, 0x77, 0x7C, 0x72, 0x73,
        0x7E, 0x75, 0x71, 0x7B, 0x79, 0x76
    };
    static const char *const key_names[12] = {
        "key-0", "key-1", "key-2", "key-3", "key-4", "key-5",
        "key-6", "key-7", "key-8", "key-9", "key-star", "key-hash"
    };
    unsigned int count = 0;
    unsigned int port;
    unsigned int index;

    for (port = 0; port < 2; ++port) {
        for (index = 0; index < 8; ++index) {
            add_control(controls, &count, direction_names[index], port,
                        controller_state(direction_masks[index], 0, 0),
                        direction_bytes[index], 0x7F);
        }
        add_control(controls, &count, "left-fire", port,
                    controller_state(0, CV_FIRE_LEFT, 0), 0x3F, 0x7F);
        add_control(controls, &count, "right-fire", port,
                    controller_state(0, CV_FIRE_RIGHT, 0), 0x7F, 0x3F);
        add_control(controls, &count, "purple-fire", port,
                    controller_state(0, CV_FIRE_PURPLE, 0), 0x7F, 0x78);
        add_control(controls, &count, "blue-fire", port,
                    controller_state(0, CV_FIRE_BLUE, 0), 0x7F, 0x74);
        for (index = 0; index < 12; ++index) {
            add_control(controls, &count, key_names[index], port,
                        controller_state(0, 0, key_masks[index]), 0x7F,
                        key_bytes[index]);
        }
    }
    if (count != INPUT_CONTROL_COUNT) {
        report_failure("control table did not contain exactly 48 named inputs");
        return 0;
    }
    return 1;
}

static int run_single_control_matrix(cv_machine *machine,
                                     work_counter *work,
                                     phase_counts *counts,
                                     uint16_t *progress,
                                     uint8_t *pixels,
                                     cv_video_frame_info *info) {
    input_control controls[INPUT_CONTROL_COUNT];
    cv_controller_inputs inputs;
    const uint8_t neutral[4] = {0x7F, 0x7F, 0x7F, 0x7F};
    unsigned int control_index;

    if (!build_controls(controls)) return 0;
    neutral_inputs(&inputs);
    if (!advance_fields(machine, 2, work, "initial neutral settling") ||
        !check_observation(machine, neutral, progress, 1, 1, pixels, info)) {
        return 0;
    }

    for (control_index = 0; control_index < INPUT_CONTROL_COUNT; ++control_index) {
        const input_control *control = &controls[control_index];
        const unsigned int port = control->port;

        inputs.ports[port].directions = control->state.directions;
        inputs.ports[port].fire_buttons = control->state.fire_buttons;
        inputs.ports[port].keypad_keys = control->state.keypad_keys;
        if (!set_inputs(machine, &inputs, control->name) ||
            !advance_fields(machine, 2, work, "control press") ||
            !check_observation(machine, control->scan_bytes, progress, 1, 1,
                               pixels, info)) {
            fprintf(stderr,
                    "input control phase failed: port %u %s press\n",
                    port + 1u, control->name);
            return 0;
        }
        ++counts->press;

        if (!advance_fields(machine, 1, work, "unchanged control hold") ||
            !check_observation(machine, control->scan_bytes, progress, 1, 1,
                               pixels, info)) {
            fprintf(stderr,
                    "input control phase failed: port %u %s hold\n",
                    port + 1u, control->name);
            return 0;
        }
        ++counts->hold;

        inputs.ports[port].directions = 0;
        inputs.ports[port].fire_buttons = 0;
        inputs.ports[port].keypad_keys = 0;
        if (!set_inputs(machine, &inputs, "control release") ||
            !advance_fields(machine, 2, work, "control release") ||
            !check_observation(machine, neutral, progress, 1, 1, pixels, info)) {
            fprintf(stderr,
                    "input control phase failed: port %u %s release\n",
                    port + 1u, control->name);
            return 0;
        }
        ++counts->release;
        ++counts->controls;
    }
    return 1;
}

static int run_paired_scenario(cv_machine *machine,
                               const cv_controller_inputs *pressed,
                               const uint8_t expected[4],
                               const char *name,
                               work_counter *work,
                               phase_counts *counts,
                               uint16_t *progress,
                               uint8_t *pixels,
                               cv_video_frame_info *info) {
    const uint8_t neutral[4] = {0x7F, 0x7F, 0x7F, 0x7F};
    if (!set_inputs(machine, pressed, name) ||
        !advance_fields(machine, 2, work, "paired input press") ||
        !check_observation(machine, expected, progress, 1, 1, pixels, info)) {
        fprintf(stderr, "paired input scenario failed: %s press\n", name);
        return 0;
    }
    if (!advance_fields(machine, 1, work, "paired unchanged hold") ||
        !check_observation(machine, expected, progress, 1, 1, pixels, info)) {
        fprintf(stderr, "paired input scenario failed: %s hold\n", name);
        return 0;
    }
    {
        cv_controller_inputs released;
        neutral_inputs(&released);
        if (!set_inputs(machine, &released, "paired release") ||
            !advance_fields(machine, 2, work, "paired input release") ||
            !check_observation(machine, neutral, progress, 1, 1, pixels, info)) {
            fprintf(stderr, "paired input scenario failed: %s release\n", name);
            return 0;
        }
    }
    ++counts->paired;
    return 1;
}

static int expect_invalid_preserves(cv_machine *machine,
                                    const cv_controller_inputs *invalid,
                                    const uint8_t expected[4],
                                    uint16_t *progress,
                                    work_counter *work,
                                    const char *label) {
    cv_status status = cv_machine_set_controller_inputs(machine, invalid);
    if (status != CV_STATUS_INPUT_INVALID) {
        fprintf(stderr,
                "input consumer assertion failed: %s expected INPUT_INVALID, got %d\n",
                label, (int)status);
        return 0;
    }
    if (!advance_fields(machine, 1, work, label)) return 0;
    return check_observation(machine, expected, progress, 1, 0, NULL, NULL);
}

static int run_public_refusal_and_copy_contracts(cv_machine *machine,
                                                 work_counter *work,
                                                 uint16_t *progress,
                                                 uint8_t *pixels,
                                                 cv_video_frame_info *info) {
    cv_controller_inputs baseline;
    cv_controller_inputs invalid;
    cv_controller_inputs copied;
    cv_controller_inputs padding_a;
    cv_controller_inputs padding_b;
    const uint8_t expected_baseline[4] = {0x3D, 0x77, 0x7A, 0x31};
    const uint8_t expected_copy[4] = {0x33, 0x7E, 0x76, 0x33};
    unsigned int variant;
    static const struct {
        const char *label;
        unsigned int port;
        unsigned int field;
        uint16_t value;
    } invalid_cases[] = {
        {"P1 unknown direction", 0, 0, 0x80},
        {"P2 unknown direction", 1, 0, 0x80},
        {"P1 unknown fire", 0, 1, 0x80},
        {"P2 unknown fire", 1, 1, 0x80},
        {"P1 unknown keypad bit", 0, 2, 0x1000},
        {"P2 unknown keypad bit", 1, 2, 0x1000},
        {"P1 opposing north/south", 0, 0,
            CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH},
        {"P2 opposing east/west", 1, 0,
            CV_DIRECTION_EAST | CV_DIRECTION_WEST},
        {"P1 keypad chord", 0, 2, CV_KEYPAD_0 | CV_KEYPAD_1},
        {"P2 keypad chord", 1, 2, CV_KEYPAD_STAR | CV_KEYPAD_HASH}
    };

    neutral_inputs(&baseline);
    baseline.ports[0] = controller_state(CV_DIRECTION_EAST, CV_FIRE_LEFT, CV_KEYPAD_0);
    baseline.ports[1] = controller_state(CV_DIRECTION_WEST, CV_FIRE_RIGHT, CV_KEYPAD_8);
    if (!set_inputs(machine, &baseline, "refusal baseline") ||
        !advance_fields(machine, 2, work, "refusal baseline scan") ||
        !check_observation(machine, expected_baseline, progress, 1, 1,
                           pixels, info)) {
        return 0;
    }

    if (cv_machine_set_controller_inputs(machine, NULL) != CV_STATUS_INVALID_ARGUMENT) {
        report_failure("null input did not return INVALID_ARGUMENT");
        return 0;
    }
    if (!advance_fields(machine, 1, work, "null input refusal") ||
        !check_observation(machine, expected_baseline, progress, 1, 0,
                           NULL, NULL)) return 0;

    for (variant = 0; variant < sizeof(invalid_cases) / sizeof(invalid_cases[0]);
         ++variant) {
        const unsigned int port = invalid_cases[variant].port;
        neutral_inputs(&invalid);
        invalid.ports[0] = baseline.ports[0];
        invalid.ports[1] = baseline.ports[1];
        if (invalid_cases[variant].field == 0) {
            invalid.ports[port].directions = (uint8_t)invalid_cases[variant].value;
        } else if (invalid_cases[variant].field == 1) {
            invalid.ports[port].fire_buttons = (uint8_t)invalid_cases[variant].value;
        } else {
            invalid.ports[port].keypad_keys = invalid_cases[variant].value;
        }
        if (!expect_invalid_preserves(machine, &invalid, expected_baseline,
                                      progress, work,
                                      invalid_cases[variant].label)) return 0;
    }

    invalid = baseline;
    invalid.ports[0] = controller_state(CV_DIRECTION_NORTH, 0, 0);
    invalid.ports[1].directions = UINT8_C(0x80);
    if (!expect_invalid_preserves(machine, &invalid, expected_baseline,
                                  progress, work,
                                  "valid P1 plus invalid P2 atomic refusal")) {
        return 0;
    }
    if (cv_machine_set_controller_inputs(NULL, &baseline) != CV_STATUS_INVALID_ARGUMENT) {
        report_failure("null machine did not return INVALID_ARGUMENT");
        return 0;
    }

    memset(&padding_a, 0xA5, sizeof(padding_a));
    padding_a.ports[0].directions = baseline.ports[0].directions;
    padding_a.ports[0].fire_buttons = baseline.ports[0].fire_buttons;
    padding_a.ports[0].keypad_keys = baseline.ports[0].keypad_keys;
    padding_a.ports[1].directions = baseline.ports[1].directions;
    padding_a.ports[1].fire_buttons = baseline.ports[1].fire_buttons;
    padding_a.ports[1].keypad_keys = baseline.ports[1].keypad_keys;
    memset(&padding_b, 0x5A, sizeof(padding_b));
    padding_b.ports[0].directions = baseline.ports[0].directions;
    padding_b.ports[0].fire_buttons = baseline.ports[0].fire_buttons;
    padding_b.ports[0].keypad_keys = baseline.ports[0].keypad_keys;
    padding_b.ports[1].directions = baseline.ports[1].directions;
    padding_b.ports[1].fire_buttons = baseline.ports[1].fire_buttons;
    padding_b.ports[1].keypad_keys = baseline.ports[1].keypad_keys;
    if (!set_inputs(machine, &padding_a, "first named-field padding pattern") ||
        !set_inputs(machine, &padding_b, "second named-field padding pattern") ||
        !advance_fields(machine, 1, work, "named-field padding observation") ||
        !check_observation(machine, expected_baseline, progress, 1, 1,
                           pixels, info)) {
        return 0;
    }

    copied.ports[0] = controller_state(CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
                                       CV_FIRE_LEFT, CV_KEYPAD_HASH);
    copied.ports[1] = controller_state(CV_DIRECTION_NORTH, CV_FIRE_RIGHT,
                                       CV_KEYPAD_5);
    if (!set_inputs(machine, &copied, "caller-copy acceptance")) return 0;
    copied.ports[0].directions = UINT8_C(0x80);
    copied.ports[0].fire_buttons = 0;
    copied.ports[0].keypad_keys = 0;
    copied.ports[1].directions = 0;
    copied.ports[1].fire_buttons = 0;
    copied.ports[1].keypad_keys = UINT16_C(0xFFFF);
    if (!advance_fields(machine, 2, work, "caller-copy observation") ||
        !check_observation(machine, expected_copy, progress, 1, 1,
                           pixels, info)) {
        return 0;
    }
    return 1;
}

static int compare_noop_setter_handles(const uint8_t *fixture,
                                       work_counter *work) {
    cv_machine *control = NULL;
    cv_machine *subject = NULL;
    cv_controller_inputs neutral;
    uint8_t control_scan[4];
    uint8_t subject_scan[4];
    uint16_t control_progress;
    uint16_t subject_progress;
    uint8_t *control_pixels = NULL;
    uint8_t *subject_pixels = NULL;
    cv_video_frame_info control_info;
    cv_video_frame_info subject_info;
    cv_advance_result control_result;
    cv_advance_result subject_result;
    int result = 0;

    neutral_inputs(&neutral);
    control_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    subject_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (control_pixels == NULL || subject_pixels == NULL) {
        report_failure("could not allocate paired setter-contract pixels");
        goto cleanup;
    }
    if (!make_machine(fixture, &control) || !make_machine(fixture, &subject)) goto cleanup;
    if (!advance_ticks(control, UINT64_C(20000), work, "setter-control prefix") ||
        !advance_ticks(subject, UINT64_C(20000), work, "setter-subject prefix") ||
        !set_inputs(subject, &neutral, "same-value no-effect contract") ||
        !advance_ticks_result(control, UINT64_C(50000), work,
                              "setter-control suffix", &control_result) ||
        !advance_ticks_result(subject, UINT64_C(50000), work,
                              "setter-subject suffix", &subject_result)) {
        goto cleanup;
    }
    if (control_result.cpu_state != subject_result.cpu_state) {
        report_failure("accepted same-value setter changed public CPU running state");
        goto cleanup;
    }
    if (!read_scan(control, control_scan, &control_progress) ||
        !read_scan(subject, subject_scan, &subject_progress) ||
        !scan_matches(control_scan, subject_scan) ||
        control_progress != subject_progress) {
        report_failure("accepted same-value setter changed guest CPU or scan timing");
        goto cleanup;
    }
    if (cv_machine_copy_video_frame(control, control_pixels, CV_VIDEO_PIXEL_BYTES,
                                    &control_info) != CV_STATUS_OK ||
        cv_machine_copy_video_frame(subject, subject_pixels, CV_VIDEO_PIXEL_BYTES,
                                    &subject_info) != CV_STATUS_OK ||
        !frame_metadata_is_valid(&control_info) ||
        !frame_metadata_is_valid(&subject_info) ||
        control_info.frame_number != subject_info.frame_number ||
        control_info.completed_at_tick != subject_info.completed_at_tick ||
        memcmp(control_pixels, subject_pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
        report_failure("accepted same-value setter changed VDP pixels or timing");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(subject_pixels);
    free(control_pixels);
    cv_machine_destroy(subject);
    cv_machine_destroy(control);
    return result;
}

static int compare_two_machine_isolation(const uint8_t *fixture,
                                         work_counter *work) {
    cv_machine *first = NULL;
    cv_machine *second = NULL;
    cv_controller_inputs first_input;
    cv_controller_inputs second_input;
    const uint8_t first_expected[4] = {0x7D, 0x7F, 0x7A, 0x7F};
    const uint8_t second_expected[4] = {0x7F, 0x73, 0x7F, 0x36};
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    uint16_t first_progress = 0;
    uint16_t second_progress = 0;
    int result = 0;

    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate two-handle input pixels");
        goto cleanup;
    }
    if (!make_machine(fixture, &first) || !make_machine(fixture, &second)) goto cleanup;
    neutral_inputs(&first_input);
    neutral_inputs(&second_input);
    first_input.ports[0] = controller_state(CV_DIRECTION_EAST, 0, CV_KEYPAD_0);
    second_input.ports[1] = controller_state(CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
                                              CV_FIRE_RIGHT, CV_KEYPAD_HASH);
    if (!set_inputs(first, &first_input, "first live handle") ||
        !set_inputs(second, &second_input, "second live handle") ||
        !advance_fields(first, 1, work, "first interleaved field") ||
        !advance_fields(second, 1, work, "second interleaved field") ||
        !advance_fields(first, 1, work, "first second interleaved field") ||
        !advance_fields(second, 1, work, "second second interleaved field") ||
        !check_observation(first, first_expected, &first_progress, 1, 1,
                           pixels, &info) ||
        !check_observation(second, second_expected, &second_progress, 1, 1,
                           pixels, &info)) {
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(second);
    cv_machine_destroy(first);
    free(pixels);
    return result;
}

static int compare_saved_extra_fire_restore(const uint8_t *fixture,
                                            work_counter *work) {
    cv_machine *source = NULL;
    cv_machine *restored = NULL;
    cv_controller_inputs inputs;
    const uint8_t expected[4] = {0x3F, 0x7F, 0x38, 0x70};
    uint8_t *source_pixels = NULL;
    uint8_t *restored_pixels = NULL;
    uint8_t *state = NULL;
    cv_video_frame_info source_info;
    cv_video_frame_info restored_info;
    size_t state_size = 0;
    size_t written = 0;
    uint16_t saved_progress = 0;
    uint16_t source_progress;
    uint16_t restored_progress;
    int result = 0;

    source_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    restored_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (source_pixels == NULL || restored_pixels == NULL) {
        report_failure("could not allocate restored-button pixels");
        goto cleanup;
    }
    if (!make_machine(fixture, &source) || !make_machine(fixture, &restored)) goto cleanup;
    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(
        0, CV_FIRE_PURPLE | CV_FIRE_LEFT | CV_FIRE_RIGHT, 0);
    inputs.ports[1] = controller_state(0, CV_FIRE_BLUE, CV_KEYPAD_0);
    if (!set_inputs(source, &inputs, "extra fire buttons before save") ||
        !advance_fields(source, 2, work, "extra-button prefix") ||
        !advance_ticks(source, UINT64_C(20000), work, "extra-button mid-scan") ||
        !check_observation(source, expected, &saved_progress, 1, 1,
                           source_pixels, &source_info)) {
        goto cleanup;
    }
    if (cv_machine_get_state_size(source, &state_size) != CV_STATUS_OK || state_size == 0 ||
        (state = (uint8_t *)malloc(state_size)) == NULL ||
        cv_machine_save_state(source, state, state_size, &written) != CV_STATUS_OK ||
        written != state_size) {
        report_failure("could not save the extra-button state");
        goto cleanup;
    }
    /* No input call on this handle: the buttons must come from the state. */
    if (cv_machine_load_state(restored, state, written) != CV_STATUS_OK) {
        report_failure("could not restore the extra-button state into a second machine");
        goto cleanup;
    }
    source_progress = saved_progress;
    restored_progress = saved_progress;
    if (!advance_fields(source, 2, work, "extra-button source suffix") ||
        !advance_fields(restored, 2, work, "extra-button restored suffix") ||
        !check_observation(source, expected, &source_progress, 1, 1,
                           source_pixels, &source_info) ||
        !check_observation(restored, expected, &restored_progress, 1, 1,
                           restored_pixels, &restored_info)) {
        goto cleanup;
    }
    if (source_progress != restored_progress ||
        memcmp(source_pixels, restored_pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
        report_failure("restored extra-button machine diverged from the saved one");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(state);
    free(restored_pixels);
    free(source_pixels);
    cv_machine_destroy(restored);
    cv_machine_destroy(source);
    return result;
}

static void make_selector_probe(uint8_t *cartridge) {
    static const uint8_t prefix[] = {
        0x3A, 0x00, 0x61,       /* LD A,($6100) */
        0xB7,                   /* OR A */
        0x20, 0x09,             /* JR NZ,$800F */
        0x3E, 0x00,             /* LD A,$00 */
        0xD3, 0x80,             /* OUT ($80),A: select keypad */
        0x3E, 0x01,             /* LD A,$01 */
        0x32, 0x00, 0x61        /* LD ($6100),A */
    };
    const size_t read_position = sizeof(prefix) + INPUT_PROBE_NOP_COUNT;
    memset(cartridge, 0, CV_CARTRIDGE_SIZE_BYTES);
    memcpy(cartridge, prefix, sizeof(prefix));
    memset(cartridge + sizeof(prefix), 0x00, INPUT_PROBE_NOP_COUNT);
    cartridge[read_position + 0u] = 0xDB; /* IN A,($E0) */
    cartridge[read_position + 1u] = 0xE0;
    cartridge[read_position + 2u] = 0x32; /* LD ($6080),A */
    cartridge[read_position + 3u] = 0x80;
    cartridge[read_position + 4u] = 0x60;
    cartridge[read_position + 5u] = 0x76; /* HALT */
}

static void make_read_probe(uint8_t *cartridge) {
    memset(cartridge, 0, CV_CARTRIDGE_SIZE_BYTES);
    cartridge[0] = 0xDB; /* IN A,($E0) */
    cartridge[1] = 0xE0;
    cartridge[2] = 0x32; /* LD ($6080),A */
    cartridge[3] = 0x80;
    cartridge[4] = 0x60;
    cartridge[5] = 0x76; /* HALT */
}

static int run_probe_to_halt(cv_machine *machine, work_counter *work,
                             uint64_t budget, const char *label) {
    cv_advance_result result;
    if (!advance_ticks(machine, budget, work, label)) return 0;
    if (work->guest_ticks >= INPUT_MAX_GUEST_TICKS) {
        report_failure("aggregate guest-work cap leaves no bounded probe poll");
        return 0;
    }
    if (cv_machine_advance(machine, 1, &result) != CV_STATUS_OK ||
        result.ticks_advanced != 1 ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        report_failure("probe HALT poll failed");
        return 0;
    }
    ++work->guest_ticks;
    if (result.cpu_state == CV_CPU_HALTED) return 1;
    report_failure("original input probe did not reach HALT within its bounded budget");
    return 0;
}

static int run_lifecycle_and_selector_probes(const uint8_t *fixture,
                                             work_counter *work) {
    uint8_t *selector_cart = NULL;
    uint8_t *read_cart = NULL;
    cv_machine *machine = NULL;
    cv_machine_config config;
    cv_controller_inputs inputs;
    uint8_t value = 0;
    cv_status status;
    int result = 0;

    selector_cart = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    read_cart = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (selector_cart == NULL || read_cart == NULL) {
        report_failure("could not allocate original public selector probe carts");
        goto cleanup;
    }
    make_selector_probe(selector_cart);
    make_read_probe(read_cart);

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fail_status("create public selector probe", status);
        goto cleanup;
    }
    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){selector_cart, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        report_failure("could not load original selector probe");
        goto cleanup;
    }

    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(CV_DIRECTION_EAST, 0, CV_KEYPAD_0);
    if (!set_inputs(machine, &inputs, "selector-probe initial state") ||
        !advance_ticks(machine, UINT64_C(100), work, "selector-probe strobe prefix")) {
        goto cleanup;
    }
    inputs.ports[0] = controller_state(CV_DIRECTION_WEST, 0, CV_KEYPAD_HASH);
    if (!set_inputs(machine, &inputs, "input update while keypad selector is held")) goto cleanup;

    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){fixture, 0u});
    if (status != CV_STATUS_CONTENT_INVALID) {
        fprintf(stderr,
                "input consumer assertion failed: short replacement expected CONTENT_INVALID, got %d\n",
                (int)status);
        goto cleanup;
    }
    if (!run_probe_to_halt(machine, work, UINT64_C(20000),
                           "selector-probe refused-replacement suffix") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value) || value != UINT8_C(0x76)) {
        if (value != UINT8_C(0x76)) {
            fprintf(stderr,
                    "input selector probe after refused replacement expected $76 (keypad hash), got $%02X\n",
                    (unsigned int)value);
        }
        goto cleanup;
    }

    if (cv_machine_reset(machine) != CV_STATUS_OK ||
        !run_probe_to_halt(machine, work, UINT64_C(20000),
                           "reset neutralization probe") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value) || value != UINT8_C(0x7F)) {
        if (value != UINT8_C(0x7F)) {
            fprintf(stderr,
                    "input selector probe after reset expected neutral $7F, got $%02X\n",
                    (unsigned int)value);
        }
        goto cleanup;
    }

    if (cv_machine_reset(machine) != CV_STATUS_OK) {
        report_failure("second input probe reset failed");
        goto cleanup;
    }
    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(CV_DIRECTION_EAST, 0, CV_KEYPAD_0);
    if (!set_inputs(machine, &inputs, "setter after reset preserves reset selector") ||
        !run_probe_to_halt(machine, work, UINT64_C(20000),
                           "reset selector default probe") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value) || value != UINT8_C(0x7D)) {
        if (value != UINT8_C(0x7D)) {
            fprintf(stderr,
                    "input selector probe after reset expected joystick east $7D, got $%02X\n",
                    (unsigned int)value);
        }
        goto cleanup;
    }

    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){selector_cart, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        report_failure("could not reload fresh-RAM selector probe before replacement");
        goto cleanup;
    }
    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(CV_DIRECTION_WEST, 0, CV_KEYPAD_HASH);
    if (!set_inputs(machine, &inputs, "keypad selector before successful replacement") ||
        !run_probe_to_halt(machine, work, UINT64_C(20000),
                           "successful-replacement keypad precondition") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value)) {
        goto cleanup;
    }
    if (value != UINT8_C(0x76)) {
        fprintf(stderr,
                "input selector probe before successful replacement expected keypad hash $76, got $%02X\n",
                (unsigned int)value);
        goto cleanup;
    }

    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){read_cart, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK ||
        !advance_ticks(machine, UINT64_C(100), work, "successful replacement neutral scan") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value) || value != UINT8_C(0x7F)) {
        if (value != UINT8_C(0x7F)) {
            fprintf(stderr,
                    "input selector probe after successful replacement expected neutral $7F, got $%02X\n",
                    (unsigned int)value);
        }
        goto cleanup;
    }

    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){read_cart, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        report_failure("second successful public probe replacement failed");
        goto cleanup;
    }
    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(CV_DIRECTION_EAST, 0, CV_KEYPAD_0);
    if (!set_inputs(machine, &inputs, "setter after successful replacement") ||
        !advance_ticks(machine, UINT64_C(100), work, "replacement selector default") ||
        !read_byte(machine, INPUT_PROBE_RESULT, &value) || value != UINT8_C(0x7D)) {
        if (value != UINT8_C(0x7D)) {
            fprintf(stderr,
                    "input selector probe after replacement expected joystick east $7D, got $%02X\n",
                    (unsigned int)value);
        }
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(read_cart);
    free(selector_cart);
    return result;
}

static int check_preset_before_content(const uint8_t *fixture,
                                      work_counter *work,
                                      uint8_t *pixels,
                                      cv_video_frame_info *info) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_controller_inputs inputs;
    const uint8_t neutral[4] = {0x7F, 0x7F, 0x7F, 0x7F};
    uint16_t progress = 0;
    cv_status status;
    int result = 0;

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fail_status("create pre-content machine", status);
        goto cleanup;
    }
    neutral_inputs(&inputs);
    inputs.ports[0] = controller_state(CV_DIRECTION_EAST, CV_FIRE_LEFT, CV_KEYPAD_0);
    inputs.ports[1] = controller_state(CV_DIRECTION_WEST, CV_FIRE_RIGHT, CV_KEYPAD_HASH);
    if (!set_inputs(machine, &inputs, "before-content acceptance") ||
        cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK ||
        !advance_fields(machine, 2, work, "successful load neutralization") ||
        !check_observation(machine, neutral, &progress, 1, 1, pixels, info)) {
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int run_contracts(const uint8_t *fixture, cv_machine *matrix_machine,
                         work_counter *work, uint16_t *progress,
                         uint8_t *pixels, cv_video_frame_info *info) {
    if (!run_public_refusal_and_copy_contracts(matrix_machine, work, progress,
                                               pixels, info) ||
        !compare_noop_setter_handles(fixture, work) ||
        !compare_two_machine_isolation(fixture, work) ||
        !compare_saved_extra_fire_restore(fixture, work) ||
        !run_lifecycle_and_selector_probes(fixture, work) ||
        !check_preset_before_content(fixture, work, pixels, info)) {
        return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    uint8_t *fixture = NULL;
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    cv_machine *machine = NULL;
    cv_capability_mask capabilities = 0;
    work_counter work = {0};
    phase_counts counts = {0};
    uint16_t progress = 0;
    cv_controller_inputs paired_one;
    cv_controller_inputs paired_two;
    const uint8_t paired_one_expected[4] = {0x3E, 0x73, 0x7D, 0x36};
    const uint8_t paired_two_expected[4] = {0x3C, 0x36, 0x3A, 0x31};
    int exit_status = EXIT_FAILURE;

    if (argc != 2) {
        report_failure("expected one explicit input.bin path");
        return EXIT_FAILURE;
    }
    if (!read_exact_fixture(argv[1], &fixture)) goto cleanup;
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate complete indexed frame buffer");
        goto cleanup;
    }
    if (!make_machine(fixture, &machine)) goto cleanup;
    if (cv_machine_get_capabilities(machine, &capabilities) != CV_STATUS_OK ||
        (capabilities & CV_CAP_STANDARD_CONTROLLER_INPUT) == 0) {
        report_failure("installed package did not advertise standard controller input");
        goto cleanup;
    }

    neutral_inputs(&paired_one);
    paired_one.ports[0] = controller_state(CV_DIRECTION_NORTH, CV_FIRE_LEFT,
                                            CV_KEYPAD_1);
    paired_one.ports[1] = controller_state(CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
                                            CV_FIRE_RIGHT, CV_KEYPAD_HASH);
    neutral_inputs(&paired_two);
    paired_two.ports[0] = controller_state(CV_DIRECTION_NORTH | CV_DIRECTION_EAST,
                                            CV_FIRE_LEFT | CV_FIRE_RIGHT, CV_KEYPAD_0);
    paired_two.ports[1] = controller_state(CV_DIRECTION_NORTH | CV_DIRECTION_WEST,
                                            CV_FIRE_LEFT | CV_FIRE_RIGHT, CV_KEYPAD_8);

    if (!run_single_control_matrix(machine, &work, &counts, &progress,
                                   pixels, &info) ||
        !run_paired_scenario(machine, &paired_one, paired_one_expected,
                             "P1 north+left-fire+key1 / P2 south-west+right-fire+hash",
                             &work, &counts, &progress, pixels, &info) ||
        !run_paired_scenario(machine, &paired_two, paired_two_expected,
                             "both ports diagonal+both-fires+distinct-key",
                             &work, &counts, &progress, pixels, &info) ||
        !run_contracts(fixture, machine, &work, &progress, pixels, &info)) {
        goto cleanup;
    }

    if (counts.controls != INPUT_CONTROL_COUNT || counts.press != 48u ||
        counts.hold != 48u || counts.release != 48u || counts.paired != 2u ||
        work.guest_ticks == 0 || work.guest_ticks > INPUT_MAX_GUEST_TICKS) {
        report_failure("completed input evidence did not satisfy exact phase/work totals");
        goto cleanup;
    }

    printf("INPUT_RESULT controls=%u press=%u hold=%u release=%u paired=%u setter_contracts=1 pixel_bytes=%u guest_ticks=%llu\n",
           counts.controls, counts.press, counts.hold, counts.release,
           counts.paired, (unsigned int)CV_VIDEO_PIXEL_BYTES,
           (unsigned long long)work.guest_ticks);
    puts("INPUT_PROOF two-port-scans-and-pixels:passed");
    exit_status = EXIT_SUCCESS;

cleanup:
    cv_machine_destroy(machine);
    free(pixels);
    free(fixture);
    return exit_status;
}

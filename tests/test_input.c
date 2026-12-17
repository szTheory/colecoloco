#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int test_neutral_real_cpu_scan(void) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t scanned = 0;
    cv_advance_result advanced;
    cv_status status;
    int result = 0;

    if (cartridge == NULL) {
        fprintf(stderr, "input contract failure: could not allocate CPU scan cartridge\n");
        return 0;
    }
    cartridge[0] = UINT8_C(0xC3); /* JP $8100 */
    cartridge[1] = UINT8_C(0x00);
    cartridge[2] = UINT8_C(0x81);
    {
        static const uint8_t program[] = {
            UINT8_C(0x31), UINT8_C(0xFF), UINT8_C(0x7F), /* LD SP,$7FFF */
            UINT8_C(0x3E), UINT8_C(0x00),               /* LD A,$00 */
            UINT8_C(0xDB), UINT8_C(0xE0),               /* IN A,($E0) */
            UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
            UINT8_C(0x76)                                /* HALT */
        };
        memcpy(cartridge + 0x0100, program, sizeof(program));
    }

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fprintf(stderr, "input contract failure: machine creation failed (%d)\n", (int)status);
        goto cleanup;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        fprintf(stderr, "input contract failure: cartridge load failed (%d)\n", (int)status);
        goto cleanup;
    }
    status = cv_machine_advance(machine, UINT64_C(256), &advanced);
    if (status != CV_STATUS_OK || advanced.ticks_advanced != UINT64_C(256)) {
        fprintf(stderr, "input contract failure: real CPU scan did not advance\n");
        goto cleanup;
    }
    status = cv_machine_peek_ram(machine, UINT16_C(0x6080), &scanned);
    if (status != CV_STATUS_OK) {
        fprintf(stderr, "input contract failure: scanned byte is not readable RAM\n");
        goto cleanup;
    }
    if (scanned != UINT8_C(0x7F)) {
        fprintf(stderr,
                "INPUT_SCAN port=P1 mode=joystick neutral expected=7F actual=%02X\n",
                (unsigned int)scanned);
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(cartridge);
    return result;
}

static cv_machine_config input_test_config(void) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    return config;
}

static int create_test_machine(cv_machine **out) {
    const cv_machine_config config = input_test_config();
    return cv_machine_create(&config, out) == CV_STATUS_OK && *out != NULL;
}

static uint64_t input_service_io(cv_machine *machine, uint16_t port, bool write,
                                 uint8_t value, bool acknowledge) {
    uint64_t control = Z80_IORQ | (write ? Z80_WR : Z80_RD);
    uint64_t pins;
    if (acknowledge) control |= Z80_M1;
    pins = Z80_MAKE_PINS(control, port, value);
    (void)cv_bus_service(machine, 0);
    pins = cv_bus_service(machine, pins);
    (void)cv_bus_service(machine, 0);
    return pins;
}

static int set_controller_pair(cv_machine *machine,
                               uint8_t p1_directions, uint8_t p1_fires, uint16_t p1_keys,
                               uint8_t p2_directions, uint8_t p2_fires, uint16_t p2_keys) {
    cv_controller_inputs inputs;
    inputs.ports[0].directions = p1_directions;
    inputs.ports[0].fire_buttons = p1_fires;
    inputs.ports[0].keypad_keys = p1_keys;
    inputs.ports[1].directions = p2_directions;
    inputs.ports[1].fire_buttons = p2_fires;
    inputs.ports[1].keypad_keys = p2_keys;
    return cv_machine_set_controller_inputs(machine, &inputs) == CV_STATUS_OK;
}

static int expect_port_byte(cv_machine *machine, uint16_t port, uint8_t expected,
                            const char *label) {
    const uint8_t actual = Z80_GET_DATA(input_service_io(machine, port, false, 0, false));
    if (actual != expected) {
        fprintf(stderr, "input contract failure: %s expected %02X actual %02X\n",
                label, (unsigned int)expected, (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int same_cpu_state(const z80_t *left, const z80_t *right) {
    return left->pc == right->pc && left->step == right->step && left->addr == right->addr &&
           left->pins == right->pins && left->int_bits == right->int_bits &&
           left->af == right->af && left->bc == right->bc && left->de == right->de &&
           left->hl == right->hl && left->ix == right->ix && left->iy == right->iy &&
           left->wz == right->wz && left->sp == right->sp && left->ir == right->ir &&
           left->af2 == right->af2 && left->bc2 == right->bc2 && left->de2 == right->de2 &&
           left->hl2 == right->hl2 && left->im == right->im && left->iff1 == right->iff1 &&
           left->iff2 == right->iff2;
}

/* The extra-button bytes follow the MAME and Gearcoleco models, not hardware. */
static int test_extra_fire_buttons(void) {
    static const uint8_t held[3] = {CV_FIRE_BLUE, CV_FIRE_PURPLE,
                                    CV_FIRE_PURPLE | CV_FIRE_BLUE};
    static const char *const labels[3] = {
        "blue keypad composition",
        "purple keypad composition",
        "both extra buttons keypad composition"
    };
    /* none, 0..9, star, hash */
    static const uint8_t expected[3][13] = {
        {0x74, 0x70, 0x74, 0x74, 0x74, 0x70, 0x70, 0x74, 0x74, 0x70, 0x70, 0x70, 0x74},
        {0x78, 0x78, 0x78, 0x70, 0x78, 0x70, 0x70, 0x78, 0x70, 0x70, 0x78, 0x78, 0x70},
        {0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70, 0x70}
    };
    static const uint8_t keypad_by_fires[16] = {
        0x7F, 0x7F, 0x3F, 0x3F, 0x78, 0x78, 0x38, 0x38,
        0x74, 0x74, 0x34, 0x34, 0x70, 0x70, 0x30, 0x30
    };
    const uint8_t all_fires = CV_FIRE_LEFT | CV_FIRE_RIGHT | CV_FIRE_PURPLE | CV_FIRE_BLUE;
    int result = 0;
    cv_machine *machine = NULL;
    unsigned int row;
    unsigned int key;
    unsigned int port;
    unsigned int fires;

    if (!create_test_machine(&machine)) {
        fprintf(stderr, "input contract failure: could not create extra button machine\n");
        return 0;
    }
    if (CV_FIRE_PURPLE != 4 || CV_FIRE_BLUE != 8 ||
        !set_controller_pair(machine, 0, all_fires, 0, 0, all_fires, 0)) {
        fprintf(stderr, "input contract failure: extra fire button snapshot refused\n");
        goto cleanup;
    }

    (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
    for (row = 0; row < 3; ++row) {
        for (key = 0; key < 13; ++key) {
            const uint16_t keys = key == 0 ? 0 : (uint16_t)(UINT16_C(1) << (key - 1u));
            for (port = 0; port < 2; ++port) {
                if (!set_controller_pair(machine,
                                         0, port == 0 ? held[row] : 0, port == 0 ? keys : 0,
                                         0, port == 1 ? held[row] : 0, port == 1 ? keys : 0) ||
                    !expect_port_byte(machine, UINT16_C(0x00E0),
                                      port == 0 ? expected[row][key] : UINT8_C(0x7F),
                                      labels[row]) ||
                    !expect_port_byte(machine, UINT16_C(0x00E2),
                                      port == 1 ? expected[row][key] : UINT8_C(0x7F),
                                      labels[row])) {
                    goto cleanup;
                }
            }
        }
    }

    if (!set_controller_pair(machine, 0, CV_FIRE_BLUE | CV_FIRE_RIGHT, 0,
                             0, CV_FIRE_PURPLE | CV_FIRE_RIGHT, 0) ||
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x34), "blue with right fire") ||
        !expect_port_byte(machine, UINT16_C(0x00E2), UINT8_C(0x38), "purple with right fire")) {
        goto cleanup;
    }

    for (fires = 0; fires < 16; ++fires) {
        const uint8_t joystick_expected = (fires & CV_FIRE_LEFT) != 0 ? 0x3F : 0x7F;
        if (!set_controller_pair(machine, 0, (uint8_t)fires, 0, 0, (uint8_t)fires, 0)) {
            fprintf(stderr, "input contract failure: fire value %u was refused\n", fires);
            goto cleanup;
        }
        (void)input_service_io(machine, UINT16_C(0x00C0), true, 0, false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), joystick_expected,
                              "all fire values joystick policy") ||
            !expect_port_byte(machine, UINT16_C(0x00E2), joystick_expected,
                              "all fire values joystick policy on P2")) {
            goto cleanup;
        }
        (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), keypad_by_fires[fires],
                              "all fire values keypad policy") ||
            !expect_port_byte(machine, UINT16_C(0x00E2), keypad_by_fires[fires],
                              "all fire values keypad policy on P2")) {
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_snapshot_masks_and_encodings(void) {
    int result = 0;
    cv_machine *machine = NULL;
    cv_controller_inputs inputs;
    cv_capability_mask capabilities = 0;
    static const uint8_t direction_masks[8] = {
        CV_DIRECTION_NORTH,
        CV_DIRECTION_NORTH | CV_DIRECTION_EAST,
        CV_DIRECTION_EAST,
        CV_DIRECTION_EAST | CV_DIRECTION_SOUTH,
        CV_DIRECTION_SOUTH,
        CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
        CV_DIRECTION_WEST,
        CV_DIRECTION_WEST | CV_DIRECTION_NORTH
    };
    static const uint8_t direction_bytes[8] = {
        0x7E, 0x7C, 0x7D, 0x79, 0x7B, 0x73, 0x77, 0x76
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
    unsigned int index;

    if (!create_test_machine(&machine)) {
        fprintf(stderr, "input contract failure: could not create mask test machine\n");
        return 0;
    }
    if (cv_machine_set_controller_inputs(NULL, &inputs) != CV_STATUS_INVALID_ARGUMENT ||
        cv_machine_set_controller_inputs(machine, NULL) != CV_STATUS_INVALID_ARGUMENT ||
        CV_STATUS_VIDEO_UNSUPPORTED != 13 || CV_STATUS_INPUT_INVALID != 14) {
        fprintf(stderr, "input contract failure: null setter arguments were not refused\n");
        goto cleanup;
    }
    if (cv_machine_get_capabilities(machine, &capabilities) != CV_STATUS_OK ||
        (capabilities & CV_CAP_STANDARD_CONTROLLER_INPUT) == 0) {
        fprintf(stderr, "input contract failure: controller capability was not advertised\n");
        goto cleanup;
    }

    /* Initialize every scalar after poisoning the caller's representation. */
    memset(&inputs, 0xA5, sizeof(inputs));
    inputs.ports[0].directions = CV_DIRECTION_NORTH | CV_DIRECTION_EAST;
    inputs.ports[0].fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
    inputs.ports[0].keypad_keys = CV_KEYPAD_0;
    inputs.ports[1].directions = CV_DIRECTION_SOUTH | CV_DIRECTION_WEST;
    inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
    inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) {
        fprintf(stderr, "input contract failure: valid distinct port snapshot refused\n");
        goto cleanup;
    }
    inputs.ports[0].directions = 0;
    inputs.ports[0].fire_buttons = 0;
    inputs.ports[0].keypad_keys = 0;
    inputs.ports[1].directions = 0;
    inputs.ports[1].fire_buttons = 0;
    inputs.ports[1].keypad_keys = 0;
    (void)input_service_io(machine, UINT16_C(0xFFC0), true, UINT8_C(0xFE), false);
    if (!expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3C),
                          "P1 NE plus both joystick fires") ||
        !expect_port_byte(machine, UINT16_C(0x00E2), UINT8_C(0x73),
                          "P2 SW with right fire only")) {
        goto cleanup;
    }
    (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
    if (
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3A),
                          "P1 key 0 and right keypad fire") ||
        !expect_port_byte(machine, UINT16_C(0x00E2), UINT8_C(0x36),
                          "P2 hash and right keypad fire")) {
        goto cleanup;
    }

    (void)input_service_io(machine, UINT16_C(0x00C0), true, 0, false);
    for (index = 0; index < 8; ++index) {
        if (!set_controller_pair(machine, direction_masks[index], 0, 0, 0, 0, 0) ||
            !expect_port_byte(machine, UINT16_C(0x00E0), direction_bytes[index],
                              "qualified direction byte")) {
            goto cleanup;
        }
    }
    (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
    for (index = 0; index < 12; ++index) {
        if (!set_controller_pair(machine, 0, 0, key_masks[index], 0, 0, 0) ||
            !expect_port_byte(machine, UINT16_C(0x00E0), key_bytes[index],
                              "single keypad key byte")) {
            goto cleanup;
        }
    }
    (void)input_service_io(machine, UINT16_C(0x00C0), true, 0, false);
    if (!set_controller_pair(machine, 0, 0, 0, 0, 0, 0)) goto cleanup;
    for (index = 0; index < 4; ++index) {
        const uint8_t fires = (uint8_t)index;
        const uint8_t joystick_expected = (fires & CV_FIRE_LEFT) != 0 ? 0x3F : 0x7F;
        const uint8_t keypad_expected = (fires & CV_FIRE_RIGHT) != 0 ? 0x3F : 0x7F;
        if (!set_controller_pair(machine, 0, fires, 0, 0, fires, 0) ||
            !expect_port_byte(machine, UINT16_C(0x00E0), joystick_expected,
                              "left and right fire joystick policy") ||
            !expect_port_byte(machine, UINT16_C(0x00E2), joystick_expected,
                              "shared joystick mode on P2") ) {
            goto cleanup;
        }
        (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), keypad_expected,
                              "left and right fire keypad policy") ||
            !expect_port_byte(machine, UINT16_C(0x00E2), keypad_expected,
                              "shared keypad mode on P2")) {
            goto cleanup;
        }
        (void)input_service_io(machine, UINT16_C(0x00C0), true, 0, false);
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_invalid_snapshots_are_atomic(void) {
    static const cv_controller_state invalid_states[] = {
        {UINT8_C(0x10), 0, 0}, {UINT8_C(0x20), 0, 0},
        {UINT8_C(0x40), 0, 0}, {UINT8_C(0x80), 0, 0},
        {0, UINT8_C(0x10), 0}, {0, UINT8_C(0x20), 0},
        {0, UINT8_C(0x40), 0}, {0, UINT8_C(0x80), 0},
        {0, 0, UINT16_C(0x1000)}, {0, 0, UINT16_C(0x2000)},
        {0, 0, UINT16_C(0x4000)}, {0, 0, UINT16_C(0x8000)},
        {CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH, 0, 0},
        {CV_DIRECTION_EAST | CV_DIRECTION_WEST, 0, 0},
        {0, 0, CV_KEYPAD_1 | CV_KEYPAD_2}
    };
    int result = 0;
    cv_machine *machine = NULL;
    cv_controller_inputs inputs;
    size_t index;

    if (!create_test_machine(&machine)) return 0;
    if (!set_controller_pair(machine, CV_DIRECTION_NORTH, CV_FIRE_LEFT,
                             CV_KEYPAD_1, CV_DIRECTION_WEST, CV_FIRE_RIGHT,
                             CV_KEYPAD_HASH)) {
        fprintf(stderr, "input contract failure: could not establish pre-refusal state\n");
        goto cleanup;
    }
    for (index = 0; index < sizeof(invalid_states) / sizeof(invalid_states[0]); ++index) {
        unsigned int port;
        for (port = 0; port < 2; ++port) {
            inputs.ports[0].directions = CV_DIRECTION_SOUTH;
            inputs.ports[0].fire_buttons = CV_FIRE_RIGHT;
            inputs.ports[0].keypad_keys = CV_KEYPAD_8;
            inputs.ports[1].directions = CV_DIRECTION_EAST;
            inputs.ports[1].fire_buttons = CV_FIRE_LEFT;
            inputs.ports[1].keypad_keys = CV_KEYPAD_4;
            inputs.ports[port].directions = invalid_states[index].directions;
            inputs.ports[port].fire_buttons = invalid_states[index].fire_buttons;
            inputs.ports[port].keypad_keys = invalid_states[index].keypad_keys;
            if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_INPUT_INVALID ||
                !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3E),
                                  "atomic refusal preserved P1 joystick") ||
                !expect_port_byte(machine, UINT16_C(0x00E2), UINT8_C(0x77),
                                  "atomic refusal preserved P2 joystick")) {
                fprintf(stderr, "input contract failure: malformed snapshot partly committed\n");
                goto cleanup;
            }
        }
    }
    inputs.ports[0].directions = CV_DIRECTION_EAST;
    inputs.ports[0].fire_buttons = 0;
    inputs.ports[0].keypad_keys = CV_KEYPAD_9;
    inputs.ports[1].directions = CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH;
    inputs.ports[1].fire_buttons = 0;
    inputs.ports[1].keypad_keys = 0;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_INPUT_INVALID ||
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3E),
                          "invalid second port did not commit valid first port")) {
        fprintf(stderr, "input contract failure: invalid second port was not atomic\n");
        goto cleanup;
    }

    /* Reject every possible two-key chord on either controller. */
    {
        unsigned int first_key;
        for (first_key = 0; first_key < 12; ++first_key) {
            unsigned int second_key;
            for (second_key = first_key + 1; second_key < 12; ++second_key) {
                unsigned int port;
                const uint16_t chord = (uint16_t)((UINT16_C(1) << first_key) |
                                                  (UINT16_C(1) << second_key));
                for (port = 0; port < 2; ++port) {
                    inputs.ports[0].directions = CV_DIRECTION_SOUTH;
                    inputs.ports[0].fire_buttons = CV_FIRE_RIGHT;
                    inputs.ports[0].keypad_keys = CV_KEYPAD_8;
                    inputs.ports[1].directions = CV_DIRECTION_EAST;
                    inputs.ports[1].fire_buttons = CV_FIRE_LEFT;
                    inputs.ports[1].keypad_keys = CV_KEYPAD_4;
                    inputs.ports[port].keypad_keys = chord;
                    if (cv_machine_set_controller_inputs(machine, &inputs) !=
                            CV_STATUS_INPUT_INVALID ||
                        machine->controller_ports[0].directions != CV_DIRECTION_NORTH ||
                        machine->controller_ports[0].fire_buttons != CV_FIRE_LEFT ||
                        machine->controller_ports[0].keypad_keys != CV_KEYPAD_1 ||
                        machine->controller_ports[1].directions != CV_DIRECTION_WEST ||
                        machine->controller_ports[1].fire_buttons != CV_FIRE_RIGHT ||
                        machine->controller_ports[1].keypad_keys != CV_KEYPAD_HASH ||
                        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3E),
                                          "two-key refusal preserved P1") ||
                        !expect_port_byte(machine, UINT16_C(0x00E2), UINT8_C(0x77),
                                          "two-key refusal preserved P2")) {
                        fprintf(stderr,
                                "input contract failure: keypad chord %u+%u on port %u was not refused atomically\n",
                                first_key, second_key, port + 1u);
                        goto cleanup;
                    }
                }
            }
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_io_aliases_and_read_transactions(void) {
    int result = 0;
    cv_machine *machine = NULL;
    uint64_t read_pins;
    uint32_t before;
    uint8_t mode_byte;
    unsigned int low;

    if (!create_test_machine(&machine) ||
        !set_controller_pair(machine, CV_DIRECTION_NORTH, CV_FIRE_LEFT, CV_KEYPAD_1,
                             CV_DIRECTION_EAST, CV_FIRE_RIGHT, CV_KEYPAD_HASH)) {
        fprintf(stderr, "input contract failure: could not create alias test state\n");
        goto cleanup;
    }
    cv_test_reset_observations(machine);
    for (low = 0xE0; low <= 0xFF; ++low) {
        const uint16_t port = (uint16_t)(((low * 257u) & UINT16_C(0xFF00)) | low);
        const uint8_t expected = (low & 0x02u) == 0 ? UINT8_C(0x3E) : UINT8_C(0x7D);
        if (!expect_port_byte(machine, port, expected, "E0-FF/high-byte alias")) goto cleanup;
    }
    if (machine->test_io_dispatches[CV_TEST_IO_E0_READ] != 32) {
        fprintf(stderr, "input contract failure: E0 aliases missed dispatch accounting\n");
        goto cleanup;
    }
    for (low = 0x80; low <= 0x9F; ++low) {
        const uint16_t port = (uint16_t)(((low * 149u) & UINT16_C(0xFF00)) | low);
        (void)input_service_io(machine, port, true, (uint8_t)(low ^ 0xA5u), false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x7D),
                              "$80-$9F global keypad strobe")) goto cleanup;
    }
    for (low = 0xC0; low <= 0xDF; ++low) {
        const uint16_t port = (uint16_t)(((low * 173u) & UINT16_C(0xFF00)) | low);
        (void)input_service_io(machine, port, true, (uint8_t)(low ^ 0x5Au), false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3E),
                              "$C0-$DF global joystick strobe")) goto cleanup;
    }
    for (low = 0xE0; low <= 0xFF; ++low) {
        const uint16_t port = (uint16_t)(((low * 197u) & UINT16_C(0xFF00)) | low);
        (void)input_service_io(machine, port, true, (uint8_t)(low ^ 0x3Cu), false);
        if (!expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x3E),
                              "$E0-$FF writes leave input selector unchanged")) goto cleanup;
    }
    if (machine->test_io_dispatches[CV_TEST_IO_80_WRITE] != 32 ||
        machine->test_io_dispatches[CV_TEST_IO_C0_WRITE] != 32 ||
        machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] != 32) {
        fprintf(stderr, "input contract failure: strobe aliases lost dispatch accounting\n");
        goto cleanup;
    }
    {
        const uint32_t before_ack = machine->test_io_dispatches[CV_TEST_IO_E0_READ];
        const uint64_t ack = Z80_MAKE_PINS(Z80_IORQ | Z80_M1 | Z80_RD,
                                           UINT16_C(0x55E0), 0);
        (void)cv_bus_service(machine, 0);
        (void)cv_bus_service(machine, ack);
        (void)cv_bus_service(machine, 0);
        if (machine->test_io_dispatches[CV_TEST_IO_E0_READ] != before_ack) {
            fprintf(stderr, "input contract failure: interrupt acknowledge dispatched as input read\n");
            goto cleanup;
        }
    }
    (void)input_service_io(machine, UINT16_C(0x0020), true, UINT8_C(0x33), false);
    if (Z80_GET_DATA(input_service_io(machine, UINT16_C(0x0020), false, 0, false)) !=
        UINT8_C(0xFF)) {
        fprintf(stderr, "input contract failure: unrelated I/O port was intercepted\n");
        goto cleanup;
    }

    /* A setter changes only the next transaction, not a read already held by the bus. */
    read_pins = Z80_MAKE_PINS(Z80_IORQ | Z80_RD, UINT16_C(0xE0), 0);
    (void)cv_bus_service(machine, 0);
    read_pins = cv_bus_service(machine, read_pins);
    mode_byte = (uint8_t)Z80_GET_DATA(read_pins);
    if (mode_byte != UINT8_C(0x3E)) {
        fprintf(stderr, "input contract failure: held-read setup returned %02X\n", mode_byte);
        goto cleanup;
    }
    before = machine->test_io_dispatches[CV_TEST_IO_E0_READ];
    {
        const uint64_t ticks = machine->guest_ticks;
        const z80_t cpu_before = machine->cpu;
        const uint64_t pins_before = machine->pins;
        const uint8_t vdp_status = machine->vdp.status;
        const uint16_t raster_line = machine->vdp.raster_line;
        const uint16_t raster_dot = machine->vdp.raster_dot;
        const uint8_t pixel_subphase = machine->vdp.pixel_subphase;
        const uint64_t completed_frame = machine->vdp.completed_frame_number;
        const uint64_t completed_tick = machine->vdp.completed_at_tick;
        uint8_t registers_before[8];
        uint8_t vram_before[CV_VDP_VRAM_SIZE];
        uint8_t frames_before[2][CV_VIDEO_PIXEL_BYTES];
        cv_controller_inputs malformed;
        const uint8_t selected = machine->controller_keypad_selected ? 1u : 0u;
        memcpy(registers_before, machine->vdp.registers, sizeof(registers_before));
        memcpy(vram_before, machine->vdp.vram, sizeof(vram_before));
        memcpy(frames_before, machine->vdp.frames, sizeof(frames_before));
        if (!set_controller_pair(machine, CV_DIRECTION_SOUTH, 0, 0,
                                 CV_DIRECTION_WEST, 0, 0) ||
            machine->guest_ticks != ticks || !same_cpu_state(&machine->cpu, &cpu_before) ||
            machine->pins != pins_before ||
            machine->vdp.status != vdp_status || machine->vdp.raster_line != raster_line ||
            machine->vdp.raster_dot != raster_dot ||
            machine->vdp.pixel_subphase != pixel_subphase ||
            machine->vdp.completed_frame_number != completed_frame ||
            machine->vdp.completed_at_tick != completed_tick ||
            memcmp(registers_before, machine->vdp.registers, sizeof(registers_before)) != 0 ||
            memcmp(vram_before, machine->vdp.vram, sizeof(vram_before)) != 0 ||
            memcmp(frames_before, machine->vdp.frames, sizeof(frames_before)) != 0 ||
            (machine->controller_keypad_selected ? 1u : 0u) != selected) {
            fprintf(stderr, "input contract failure: setter altered time/CPU/VDP/selector\n");
            goto cleanup;
        }
        malformed.ports[0].directions = CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH;
        malformed.ports[0].fire_buttons = 0;
        malformed.ports[0].keypad_keys = 0;
        malformed.ports[1].directions = 0;
        malformed.ports[1].fire_buttons = 0;
        malformed.ports[1].keypad_keys = 0;
        if (cv_machine_set_controller_inputs(machine, &malformed) != CV_STATUS_INPUT_INVALID) {
            fprintf(stderr, "input contract failure: malformed held-read update was accepted\n");
            goto cleanup;
        }
    }
    if (Z80_GET_DATA(cv_bus_service(machine, Z80_MAKE_PINS(Z80_IORQ | Z80_RD,
                                                           UINT16_C(0xE0), 0))) !=
            UINT8_C(0x3E) ||
        machine->test_io_dispatches[CV_TEST_IO_E0_READ] != before) {
        fprintf(stderr, "input contract failure: held read changed or redispatched\n");
        goto cleanup;
    }
    (void)cv_bus_service(machine, 0);
    if (!expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x7B),
                          "new transaction samples accepted snapshot")) goto cleanup;
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_lifecycle_neutralization(void) {
    int result = 0;
    cv_machine *machine = NULL;
    uint8_t *replacement = NULL;
    cv_controller_inputs inputs;

    if (!create_test_machine(&machine) ||
        !set_controller_pair(machine, CV_DIRECTION_NORTH, CV_FIRE_LEFT, CV_KEYPAD_2,
                             CV_DIRECTION_SOUTH, CV_FIRE_RIGHT, CV_KEYPAD_8)) {
        fprintf(stderr, "input contract failure: could not create lifecycle state\n");
        goto cleanup;
    }
    (void)input_service_io(machine, UINT16_C(0x1280), true, UINT8_C(0x55), false);
    if (cv_machine_load_flat_cartridge(machine, (cv_byte_span){NULL, 0}) !=
            CV_STATUS_CONTENT_INVALID ||
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x77),
                          "refused replacement preserved selected input") ) {
        fprintf(stderr, "input contract failure: refused replacement changed input state\n");
        goto cleanup;
    }
    replacement = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    if (replacement == NULL ||
        cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){replacement, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK ||
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x7F),
                          "successful replacement neutralized joystick") ) {
        fprintf(stderr, "input contract failure: successful replacement did not neutralize\n");
        goto cleanup;
    }
    inputs.ports[0].directions = CV_DIRECTION_EAST;
    inputs.ports[0].fire_buttons = 0;
    inputs.ports[0].keypad_keys = CV_KEYPAD_5;
    inputs.ports[1].directions = CV_DIRECTION_WEST;
    inputs.ports[1].fire_buttons = 0;
    inputs.ports[1].keypad_keys = CV_KEYPAD_6;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) goto cleanup;
    (void)input_service_io(machine, UINT16_C(0x0080), true, 0, false);
    if (cv_machine_reset(machine) != CV_STATUS_OK ||
        !expect_port_byte(machine, UINT16_C(0x00E0), UINT8_C(0x7F),
                          "reset selected neutral joystick mode")) {
        fprintf(stderr, "input contract failure: reset did not neutralize controls/mode\n");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(replacement);
    cv_machine_destroy(machine);
    return result;
}

static void prepare_cpu_input_read_cartridge(uint8_t *cartridge) {
    static const uint8_t program[] = {
        UINT8_C(0x3E), UINT8_C(0x00),               /* LD A,$00 */
        UINT8_C(0xDB), UINT8_C(0xE0),               /* IN A,($E0) */
        UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
        UINT8_C(0x76)                                /* HALT */
    };
    memset(cartridge, 0, CV_CARTRIDGE_SIZE_BYTES);
    cartridge[0] = UINT8_C(0xC3); /* JP $8100 */
    cartridge[1] = UINT8_C(0x00);
    cartridge[2] = UINT8_C(0x81);
    memcpy(cartridge + 0x0100, program, sizeof(program));
}

static int create_cpu_input_machine(const uint8_t *cartridge, cv_machine **out) {
    if (!create_test_machine(out)) return 0;
    if (cv_machine_load_flat_cartridge(
            *out, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    return 1;
}

static int advance_cpu_input_to_halt(cv_machine *machine) {
    unsigned int tick;
    for (tick = 0; tick < 1000; ++tick) {
        cv_advance_result advanced;
        if (cv_machine_advance(machine, 1, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != 1) {
            fprintf(stderr, "input contract failure: one-tick CPU sample split failed\n");
            return 0;
        }
        if (advanced.cpu_state == CV_CPU_HALTED) return 1;
    }
    fprintf(stderr, "input contract failure: CPU sample probe did not halt\n");
    return 0;
}

static int test_cpu_sampling_split_boundaries(void) {
    int result = 0;
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *reference = NULL;
    cv_machine *before_sample = NULL;
    cv_machine *after_sample = NULL;
    cv_advance_result advanced;
    uint8_t value = 0;
    uint64_t sample_tick = 0;
    unsigned int tick;

    if (cartridge == NULL) return 0;
    prepare_cpu_input_read_cartridge(cartridge);
    if (!create_cpu_input_machine(cartridge, &reference)) goto cleanup;
    cv_test_reset_observations(reference);
    for (tick = 0; tick < 1000; ++tick) {
        if (cv_machine_advance(reference, 1, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != 1) goto cleanup;
        if (reference->test_io_dispatches[CV_TEST_IO_E0_READ] == 1) {
            sample_tick = reference->guest_ticks;
            break;
        }
    }
    if (sample_tick < 2 || sample_tick >= UINT64_C(1000)) {
        fprintf(stderr, "input contract failure: could not establish CPU read sample tick\n");
        goto cleanup;
    }

    if (!create_cpu_input_machine(cartridge, &before_sample) ||
        cv_machine_advance(before_sample, sample_tick - 1, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != sample_tick - 1 ||
        before_sample->test_io_dispatches[CV_TEST_IO_E0_READ] != 0 ||
        !set_controller_pair(before_sample, CV_DIRECTION_NORTH, 0, 0, 0, 0, 0) ||
        cv_machine_advance(before_sample, 1, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != 1 ||
        before_sample->test_io_dispatches[CV_TEST_IO_E0_READ] != 1 ||
        !advance_cpu_input_to_halt(before_sample) ||
        cv_machine_peek_ram(before_sample, UINT16_C(0x6080), &value) != CV_STATUS_OK ||
        value != UINT8_C(0x7E)) {
        fprintf(stderr,
                "input contract failure: setter one T-state before sample was not observed\n");
        goto cleanup;
    }

    value = 0;
    if (!create_cpu_input_machine(cartridge, &after_sample) ||
        cv_machine_advance(after_sample, sample_tick, &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != sample_tick ||
        after_sample->test_io_dispatches[CV_TEST_IO_E0_READ] != 1 ||
        !set_controller_pair(after_sample, CV_DIRECTION_SOUTH, 0, 0, 0, 0, 0) ||
        !advance_cpu_input_to_halt(after_sample) ||
        cv_machine_peek_ram(after_sample, UINT16_C(0x6080), &value) != CV_STATUS_OK ||
        value != UINT8_C(0x7F)) {
        fprintf(stderr,
                "input contract failure: setter one T-state after sample changed held result\n");
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(after_sample);
    cv_machine_destroy(before_sample);
    cv_machine_destroy(reference);
    free(cartridge);
    return result;
}

static int test_original_guest_strobe_delays(const char *fixture_path) {
    int result = 0;
    cv_machine *machine = NULL;
    uint8_t *fixture = NULL;
    FILE *file = NULL;
    size_t count;
    uint8_t marker = 0;
    uint64_t elapsed = 0;
    cv_advance_result advanced;
    unsigned int mode = 0;
    unsigned int reads = 0;
    uint64_t strobe_tick = 0;
    size_t index;

    file = fopen(fixture_path, "rb");
    if (file == NULL) {
        fprintf(stderr, "input contract failure: cannot open original input fixture\n");
        goto cleanup;
    }
    fixture = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (fixture == NULL) {
        fprintf(stderr, "input contract failure: fixture buffer allocation failed\n");
        goto cleanup;
    }
    count = fread(fixture, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || fgetc(file) != EOF || fclose(file) != 0) {
        file = NULL;
        fprintf(stderr, "input contract failure: input fixture extent is not 32 KiB\n");
        goto cleanup;
    }
    file = NULL;
    if (!create_test_machine(&machine) ||
        cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        fprintf(stderr, "input contract failure: original input guest could not be loaded\n");
        goto cleanup;
    }
    while (elapsed < UINT64_C(1000000)) {
        uint64_t budget = UINT64_C(5000);
        if (cv_machine_peek_ram(machine, UINT16_C(0x60FF), &marker) != CV_STATUS_OK) {
            fprintf(stderr, "input contract failure: input guest marker query failed\n");
            goto cleanup;
        }
        if (marker == UINT8_C(0xA5)) break;
        if (budget > UINT64_C(1000000) - elapsed) budget = UINT64_C(1000000) - elapsed;
        if (cv_machine_advance(machine, budget, &advanced) != CV_STATUS_OK ||
            advanced.ticks_advanced != budget) {
            fprintf(stderr, "input contract failure: input guest setup advance failed\n");
            goto cleanup;
        }
        elapsed += budget;
    }
    if (marker != UINT8_C(0xA5)) {
        fprintf(stderr, "input contract failure: input guest did not reach setup marker\n");
        goto cleanup;
    }

    cv_test_reset_observations(machine);
    if (cv_machine_advance(machine, UINT64_C(5000), &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != UINT64_C(5000) || machine->test_bus_trace_overflow) {
        fprintf(stderr, "input contract failure: input guest scan trace was unavailable\n");
        goto cleanup;
    }
    for (index = 0; index < machine->test_bus_trace_count &&
                    !(mode == 2 && reads == 2); ++index) {
        const uint64_t pins = machine->test_bus_trace[index].pins;
        const bool io = (pins & Z80_IORQ) != 0;
        const uint8_t low = (uint8_t)Z80_GET_ADDR(pins);
        const bool write = (pins & Z80_WR) != 0;
        const bool read = (pins & Z80_RD) != 0;
        const uint64_t tick = machine->test_bus_trace[index].guest_tick;

        if (io && write && (low & UINT8_C(0xE0)) == UINT8_C(0xC0) && mode == 0 && reads == 0) {
            mode = 1;
            strobe_tick = tick;
            continue;
        }
        if (io && write && (low & UINT8_C(0xE0)) == UINT8_C(0x80) && mode == 1 && reads == 2) {
            mode = 2;
            reads = 0;
            strobe_tick = tick;
            continue;
        }
        if (io && read && (low & UINT8_C(0xE0)) == UINT8_C(0xE0) && mode != 0 &&
            ((low & UINT8_C(0x02)) == 0 || reads == 1)) {
            if (tick < strobe_tick || tick - strobe_tick < UINT64_C(36)) {
                fprintf(stderr,
                        "input contract failure: guest strobe-to-read interval was below 36 T-states\n");
                goto cleanup;
            }
            ++reads;
            if (reads == 2) mode = mode == 1 ? 1u : 2u;
        }
    }
    if (mode != 2 || reads != 2) {
        fprintf(stderr,
                "input contract failure: real guest trace did not contain two delayed port pairs\n");
        goto cleanup;
    }
    result = 1;

cleanup:
    if (file != NULL) fclose(file);
    free(fixture);
    cv_machine_destroy(machine);
    return result;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "input contract failure: expected original input fixture path\n");
        return EXIT_FAILURE;
    }
    if (!test_neutral_real_cpu_scan()) return EXIT_FAILURE;
    if (!test_extra_fire_buttons()) return EXIT_FAILURE;
    if (!test_snapshot_masks_and_encodings()) return EXIT_FAILURE;
    if (!test_invalid_snapshots_are_atomic()) return EXIT_FAILURE;
    if (!test_io_aliases_and_read_transactions()) return EXIT_FAILURE;
    if (!test_lifecycle_neutralization()) return EXIT_FAILURE;
    if (!test_cpu_sampling_split_boundaries()) return EXIT_FAILURE;
    if (!test_original_guest_strobe_delays(argv[1])) return EXIT_FAILURE;
    puts("EVIDENCE input.contract:passed");
    return EXIT_SUCCESS;
}

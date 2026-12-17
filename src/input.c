#include "internal.h"

#include <stdint.h>

enum {
    CV_INPUT_DIRECTION_MASK = CV_DIRECTION_NORTH | CV_DIRECTION_EAST |
                              CV_DIRECTION_SOUTH | CV_DIRECTION_WEST,
    CV_INPUT_FIRE_MASK = CV_FIRE_LEFT | CV_FIRE_RIGHT | CV_FIRE_PURPLE | CV_FIRE_BLUE,
    CV_INPUT_KEY_MASK = CV_KEYPAD_0 | CV_KEYPAD_1 | CV_KEYPAD_2 | CV_KEYPAD_3 |
                        CV_KEYPAD_4 | CV_KEYPAD_5 | CV_KEYPAD_6 | CV_KEYPAD_7 |
                        CV_KEYPAD_8 | CV_KEYPAD_9 | CV_KEYPAD_STAR | CV_KEYPAD_HASH
};

static bool cv_input_state_is_valid(const cv_controller_state *state) {
    const uint8_t directions = state->directions;
    const uint16_t keys = state->keypad_keys;

    if ((directions & (uint8_t)~CV_INPUT_DIRECTION_MASK) != 0 ||
        (state->fire_buttons & (uint8_t)~CV_INPUT_FIRE_MASK) != 0 ||
        (keys & (uint16_t)~CV_INPUT_KEY_MASK) != 0) {
        return false;
    }
    if ((directions & (CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH)) ==
            (CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH) ||
        (directions & (CV_DIRECTION_EAST | CV_DIRECTION_WEST)) ==
            (CV_DIRECTION_EAST | CV_DIRECTION_WEST)) {
        return false;
    }
    return keys == 0 || (keys & (uint16_t)(keys - 1u)) == 0;
}

cv_status cv_machine_set_controller_inputs(cv_machine *machine,
                                           const cv_controller_inputs *inputs) {
    if (machine == NULL || inputs == NULL) return CV_STATUS_INVALID_ARGUMENT;
    if (!cv_input_state_is_valid(&inputs->ports[0]) ||
        !cv_input_state_is_valid(&inputs->ports[1])) {
        return CV_STATUS_INPUT_INVALID;
    }

    machine->controller_ports[0].directions = inputs->ports[0].directions;
    machine->controller_ports[0].fire_buttons = inputs->ports[0].fire_buttons;
    machine->controller_ports[0].keypad_keys = inputs->ports[0].keypad_keys;
    machine->controller_ports[1].directions = inputs->ports[1].directions;
    machine->controller_ports[1].fire_buttons = inputs->ports[1].fire_buttons;
    machine->controller_ports[1].keypad_keys = inputs->ports[1].keypad_keys;
    return CV_STATUS_OK;
}

void cv_input_reset(cv_machine *machine) {
    if (machine == NULL) return;
    machine->controller_ports[0].directions = 0;
    machine->controller_ports[0].fire_buttons = 0;
    machine->controller_ports[0].keypad_keys = 0;
    machine->controller_ports[1].directions = 0;
    machine->controller_ports[1].fire_buttons = 0;
    machine->controller_ports[1].keypad_keys = 0;
    machine->controller_keypad_selected = false;
}

static uint8_t cv_input_key_nibble(uint16_t keys) {
    static const uint8_t key_nibbles[12] = {
        UINT8_C(0x0A), UINT8_C(0x0D), UINT8_C(0x07), UINT8_C(0x0C),
        UINT8_C(0x02), UINT8_C(0x03), UINT8_C(0x0E), UINT8_C(0x05),
        UINT8_C(0x01), UINT8_C(0x0B), UINT8_C(0x09), UINT8_C(0x06)
    };
    unsigned int index;

    for (index = 0; index < 12; ++index) {
        if ((keys & (uint16_t)(UINT16_C(1) << index)) != 0) return key_nibbles[index];
    }
    return UINT8_C(0x0F);
}

uint8_t cv_input_read_port(cv_machine *machine, uint16_t port) {
    const unsigned int index = ((uint8_t)port & UINT8_C(0x02)) != 0 ? 1u : 0u;
    const cv_controller_state *state = &machine->controller_ports[index];
    uint8_t nibble;
    bool fire_pressed;

    if (machine->controller_keypad_selected) {
        nibble = cv_input_key_nibble(state->keypad_keys);
        if ((state->fire_buttons & CV_FIRE_PURPLE) != 0) nibble &= UINT8_C(0x08);
        if ((state->fire_buttons & CV_FIRE_BLUE) != 0) nibble &= UINT8_C(0x04);
        fire_pressed = (state->fire_buttons & CV_FIRE_RIGHT) != 0;
    } else {
        nibble = (uint8_t)(~state->directions & UINT8_C(0x0F));
        fire_pressed = (state->fire_buttons & CV_FIRE_LEFT) != 0;
    }

    return (uint8_t)((fire_pressed ? UINT8_C(0x30) : UINT8_C(0x70)) | nibble);
}

void cv_input_write_port(cv_machine *machine, uint16_t port, uint8_t value) {
    const uint8_t low = (uint8_t)port;
    (void)value;
    switch (low & UINT8_C(0xE0)) {
        case UINT8_C(0x80):
            machine->controller_keypad_selected = true;
            break;
        case UINT8_C(0xC0):
            machine->controller_keypad_selected = false;
            break;
        default:
            break;
    }
}

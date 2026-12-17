/*
 * Headless libretro adapter input test. It drives the public adapter through
 * the original header-bearing adapter-input.bin guest and decodes the four
 * controller scan bytes from the presented frame, without RetroArch, a window
 * or an audio device.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "libretro.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define EXPECTED_FIELDS 4u
#define FRAME_WIDTH 256u
#define FRAME_HEIGHT 192u
#define FRAME_PITCH (FRAME_WIDTH * 2u)

static const char *system_dir;
static uint16_t last_frame[FRAME_WIDTH * FRAME_HEIGHT];
static int have_frame;

static int joypad[2][16];
static int keyboard[512];
/* What the adapter can read: the values latched by its last poll. */
static int latched_joypad[2][16];
static int latched_keyboard[512];
static int polled;
static unsigned early_reads;

static const char *option_modifier;
static const char *option_layout;
static const char *option_suppress;
static int options_dirty;
static unsigned options_registered;
static const struct retro_core_option_v2_definition *registered_options;
static const struct retro_input_descriptor *descriptors;
static unsigned descriptor_count;

static int failures;

/* A frontend keeps one label per port and button, and a later entry replaces an
 * earlier one, so each pair has exactly one entry with this whole label. */
static const struct {
    unsigned id;
    const char *label;
} expected_labels[] = {
    {RETRO_DEVICE_ID_JOYPAD_UP, "D-pad Up / Keypad 8 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_DOWN, "D-pad Down / Keypad 9 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_LEFT, "D-pad Left / Keypad * (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-pad Right / Keypad # (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_B, "Left Fire / Keypad 1 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_A, "Right Fire / Keypad 0 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_X, "Keypad 2 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_Y, "Keypad 3 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_L, "Purple Fire / Keypad 4 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_R, "Blue Fire / Keypad 5 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_L2, "Keypad 6 (hold L3)"},
    {RETRO_DEVICE_ID_JOYPAD_R2, "Keypad 7 (hold L3)"},
};

static void check_descriptors(void) {
    const unsigned labels = sizeof(expected_labels) / sizeof(expected_labels[0]);
    unsigned i;
    unsigned j;
    unsigned port;

    if (!descriptors) {
        fprintf(stderr, "FAIL: no input descriptors were registered\n");
        failures++;
        return;
    }
    for (i = 0; i < descriptor_count; i++) {
        for (j = 0; j < i; j++) {
            if (descriptors[i].port == descriptors[j].port &&
                descriptors[i].device == descriptors[j].device &&
                descriptors[i].index == descriptors[j].index &&
                descriptors[i].id == descriptors[j].id) {
                fprintf(stderr, "FAIL: descriptor port=%u id=%u repeats\n",
                        descriptors[i].port, descriptors[i].id);
                failures++;
            }
        }
    }
    for (port = 0; port < 2; port++) {
        for (j = 0; j < labels; j++) {
            for (i = 0; i < descriptor_count; i++) {
                if (descriptors[i].port == port &&
                    descriptors[i].device == RETRO_DEVICE_JOYPAD &&
                    descriptors[i].id == expected_labels[j].id &&
                    strcmp(descriptors[i].description, expected_labels[j].label) == 0)
                    break;
            }
            if (i == descriptor_count) {
                fprintf(stderr, "FAIL: port %u has no descriptor \"%s\"\n",
                        port, expected_labels[j].label);
                failures++;
            }
        }
    }
    if (descriptor_count != 2u * labels) {
        fprintf(stderr, "FAIL: %u descriptors, expected %u\n",
                descriptor_count, 2u * labels);
        failures++;
    }
}

static uint16_t rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)b >> 3));
}

static uint16_t color_index2;
static uint16_t color_index4;

/* Capture every adapter log line so the input diagnostic can be asserted. */
static char log_text[32768];
static size_t log_used;

static void log_sink(enum retro_log_level level, const char *fmt, ...) {
    va_list args;
    int written;
    (void)level;
    if (log_used + 1 >= sizeof(log_text))
        return;
    va_start(args, fmt);
    written = vsnprintf(log_text + log_used, sizeof(log_text) - log_used, fmt, args);
    va_end(args);
    if (written > 0) {
        size_t add = (size_t)written;
        if (add >= sizeof(log_text) - log_used)
            add = sizeof(log_text) - log_used - 1;
        log_used += add;
    }
}

static unsigned log_count(const char *needle) {
    unsigned count = 0;
    const char *cursor = log_text;
    size_t length = strlen(needle);
    while ((cursor = strstr(cursor, needle)) != NULL) {
        count++;
        cursor += length;
    }
    return count;
}

static bool environment_cb(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *(const char **)data = system_dir;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
        case RETRO_ENVIRONMENT_GET_CAN_DUPE:
            *(bool *)data = true;
            return true;
        case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
            *(unsigned *)data = 2;
            return true;
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: {
            const struct retro_core_options_v2 *options_v2 =
                (const struct retro_core_options_v2 *)data;
            unsigned i = 0;
            registered_options = options_v2 ? options_v2->definitions : NULL;
            if (registered_options) {
                while (registered_options[i].key)
                    i++;
            }
            options_registered = i;
            return true;
        }
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
            descriptors = (const struct retro_input_descriptor *)data;
            descriptor_count = 0;
            if (descriptors) {
                while (descriptors[descriptor_count].description)
                    descriptor_count++;
            }
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            struct retro_variable *var = (struct retro_variable *)data;
            if (!var || !var->key)
                return false;
            if (strcmp(var->key, "colecoloco_keypad_modifier") == 0)
                var->value = option_modifier;
            else if (strcmp(var->key, "colecoloco_keypad_layout") == 0)
                var->value = option_layout;
            else if (strcmp(var->key, "colecoloco_keypad_suppress") == 0)
                var->value = option_suppress;
            else
                var->value = NULL;
            return var->value != NULL;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool *)data = options_dirty != 0;
            options_dirty = 0;
            return true;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE: {
            struct retro_log_callback *logger = (struct retro_log_callback *)data;
            logger->log = log_sink;
            return true;
        }
        default:
            return false;
    }
}

static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
    if (!data || width != FRAME_WIDTH || height != FRAME_HEIGHT || pitch != FRAME_PITCH)
        return;
    memcpy(last_frame, data, sizeof(last_frame));
    have_frame = 1;
}

static void audio_cb(int16_t left, int16_t right) {
    (void)left;
    (void)right;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames) {
    (void)data;
    return frames;
}

static void input_poll_cb(void) {
    memcpy(latched_joypad, joypad, sizeof(latched_joypad));
    memcpy(latched_keyboard, keyboard, sizeof(latched_keyboard));
    polled = 1;
}

static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (!polled)
        early_reads++;
    if (device == RETRO_DEVICE_JOYPAD && index == 0 && port < 2 && id < 16)
        return latched_joypad[port][id] ? 1 : 0;
    if (device == RETRO_DEVICE_KEYBOARD && id < 512)
        return latched_keyboard[id] ? 1 : 0;
    return 0;
}

static void clear_input(void) {
    memset(joypad, 0, sizeof(joypad));
    memset(keyboard, 0, sizeof(keyboard));
}

static void press(unsigned port, unsigned id) {
    if (port < 2 && id < 16)
        joypad[port][id] = 1;
}

static void press_key(unsigned key) {
    if (key < 512)
        keyboard[key] = 1;
}

static void set_options(const char *modifier, const char *layout, const char *suppress) {
    option_modifier = modifier;
    option_layout = layout;
    option_suppress = suppress;
    options_dirty = 1;
}

static void run_fields(void) {
    unsigned i;
    for (i = 0; i < EXPECTED_FIELDS; i++) {
        retro_run();
        polled = 0;
    }
}

static int decode_unexpected;

static uint8_t decode_scan_byte(unsigned tile) {
    uint8_t value = 0;
    unsigned bit;
    decode_unexpected = 0;
    for (bit = 0; bit < 8; bit++) {
        unsigned x = tile * 8u + (7u - bit);
        uint16_t pixel = last_frame[x];
        if (pixel == color_index2)
            value |= (uint8_t)(1u << bit);
        else if (pixel != color_index4)
            decode_unexpected = 1;
    }
    return value;
}

static void check_scan(const char *name, uint8_t p1_joy, uint8_t p1_keypad,
                       uint8_t p2_keypad) {
    uint8_t actual_joy = decode_scan_byte(0);
    uint8_t actual_keypad = decode_scan_byte(2);
    uint8_t actual_p2 = decode_scan_byte(3);

    if (decode_unexpected) {
        fprintf(stderr, "FAIL: %s: unexpected indicator pixel\n", name);
        failures++;
    }
    if (p1_joy != 0xFF && actual_joy != p1_joy) {
        fprintf(stderr, "FAIL: %s: P1 joystick %02X, expected %02X\n",
                name, actual_joy, p1_joy);
        failures++;
    }
    if (p1_keypad != 0xFF && actual_keypad != p1_keypad) {
        fprintf(stderr, "FAIL: %s: P1 keypad %02X, expected %02X\n",
                name, actual_keypad, p1_keypad);
        failures++;
    }
    if (p2_keypad != 0xFF && actual_p2 != p2_keypad) {
        fprintf(stderr, "FAIL: %s: P2 keypad %02X, expected %02X\n",
                name, actual_p2, p2_keypad);
        failures++;
    }
}

int main(int argc, char **argv) {
    struct retro_system_info system_info;
    struct retro_game_info game;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <system-dir> <adapter-input-cartridge>\n", argv[0]);
        return 2;
    }
    system_dir = argv[1];
    color_index2 = rgb565(33, 200, 66);
    color_index4 = rgb565(84, 85, 237);

    retro_set_environment(environment_cb);
    retro_set_video_refresh(video_cb);
    retro_set_audio_sample(audio_cb);
    retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);
    retro_init();

    if (options_registered != 3) {
        fprintf(stderr, "FAIL: expected 3 registered core options, got %u\n",
                options_registered);
        failures++;
    }
    check_descriptors();

    retro_get_system_info(&system_info);
    printf("library=%s version=%s options=%u descriptors=%u\n",
           system_info.library_name, system_info.library_version,
           options_registered, descriptor_count);

    memset(&game, 0, sizeof(game));
    game.path = argv[2];
    if (!retro_load_game(&game)) {
        fprintf(stderr, "retro_load_game failed\n");
        retro_deinit();
        return 1;
    }

    /* Defaults: missing option values fall back to L3 / Shoulder / On. */
    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    run_fields();
    check_scan("defaults L3+B suppress On", 0x7F, 0x7D, 0x7F);

    /* Port 1 input proves the adapter reports activity on the second port. */
    clear_input();
    set_options(NULL, NULL, "On");
    press(1, RETRO_DEVICE_ID_JOYPAD_B);
    run_fields();
    check_scan("port 1 activity", 0x7F, 0x7F, 0x7F);

    /* Suppression Off keeps the B fire bit while submitting keypad 1. */
    clear_input();
    set_options(NULL, NULL, "Off");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    run_fields();
    check_scan("suppress Off L3+B", 0x3F, 0x7D, 0x7F);

    /* Lowest set bit: B (keypad 1) wins over X (keypad 2). */
    clear_input();
    set_options(NULL, NULL, "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    press(0, RETRO_DEVICE_ID_JOYPAD_X);
    run_fields();
    check_scan("precedence L3+B+X", 0xFF, 0x7D, 0x7F);

    /* Modifier Disabled submits no keypad key. */
    clear_input();
    set_options("Disabled", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    run_fields();
    check_scan("modifier Disabled B", 0xFF, 0x7F, 0x7F);

    /* The R3 modifier selects the same Shoulder map. */
    clear_input();
    set_options("R3", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_R3);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    run_fields();
    check_scan("modifier R3+B", 0xFF, 0x7D, 0x7F);

    /* Keyboard keypad is Port 1 only and is not suppressed. */
    clear_input();
    set_options(NULL, NULL, "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_UP);
    press_key(RETROK_1);
    run_fields();
    check_scan("keyboard key 1 with direction", 0x7E, 0x7D, 0x7F);

    /* Select layout maps Select/Start to keypad 6/7. */
    clear_input();
    set_options(NULL, "Select", "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_SELECT);
    run_fields();
    check_scan("Select layout L3+Select", 0x7F, 0x7E, 0x7F);

    clear_input();
    set_options(NULL, "Select", "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_START);
    run_fields();
    check_scan("Select layout L3+Start", 0x7F, 0x75, 0x7F);

    /* Numeric layout maps A to keypad 1. */
    clear_input();
    set_options(NULL, "Numeric", "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_A);
    run_fields();
    check_scan("Numeric layout L3+A", 0x7F, 0x7D, 0x7F);

    /* Every documented keyboard alias maps to star or hash. */
    clear_input();
    set_options(NULL, NULL, "On");
    press_key(RETROK_ASTERISK);
    run_fields();
    check_scan("keyboard asterisk", 0x7F, 0x79, 0x7F);

    clear_input();
    set_options(NULL, NULL, "On");
    press_key(RETROK_MINUS);
    run_fields();
    check_scan("keyboard minus alias", 0x7F, 0x79, 0x7F);

    clear_input();
    set_options(NULL, NULL, "On");
    press_key(RETROK_KP_MULTIPLY);
    run_fields();
    check_scan("keyboard keypad multiply alias", 0x7F, 0x79, 0x7F);

    clear_input();
    set_options(NULL, NULL, "On");
    press_key(RETROK_HASH);
    run_fields();
    check_scan("keyboard hash", 0x7F, 0x76, 0x7F);

    clear_input();
    set_options(NULL, NULL, "On");
    press_key(RETROK_EQUALS);
    run_fields();
    check_scan("keyboard equals alias", 0x7F, 0x76, 0x7F);

    /* L and R are the two extra fire buttons; under the keypad modifier they
     * stay keypad 4 and 5 whatever the suppress option says. */
    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("port 0 L", 0x7F, 0x78, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("port 0 R", 0x7F, 0x74, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("port 0 L+R", 0x7F, 0x70, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(1, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("port 1 L", 0x7F, 0x7F, 0x78);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(1, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("port 1 R", 0x7F, 0x7F, 0x74);

    clear_input();
    set_options(NULL, NULL, "On");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("suppress On L3+L", 0x7F, 0x72, 0x7F);

    clear_input();
    set_options(NULL, NULL, "Off");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("suppress Off L3+L", 0x7F, 0x72, 0x7F);

    clear_input();
    set_options(NULL, NULL, "Off");
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("suppress Off L3+R", 0x7F, 0x73, 0x7F);

    /* Fire, keyboard keypad and modifier combinations with L and R. */
    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_B);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("B+L", 0x3F, 0x78, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_A);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("A+L", 0x7F, 0x38, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_A);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("A+R", 0x7F, 0x34, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    press_key(RETROK_0);
    run_fields();
    check_scan("keyboard 0 with pad R", 0x7F, 0x70, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    press_key(RETROK_2);
    run_fields();
    check_scan("keyboard 2 with pad L", 0x7F, 0x70, 0x7F);

    clear_input();
    set_options(NULL, NULL, NULL);
    press(1, RETRO_DEVICE_ID_JOYPAD_L3);
    press(1, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("port 1 L3+L", 0x7F, 0x7F, 0x72);

    clear_input();
    set_options("Disabled", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("modifier Disabled L", 0x7F, 0x78, 0x7F);

    clear_input();
    set_options("Disabled", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_R);
    run_fields();
    check_scan("modifier Disabled R", 0x7F, 0x74, 0x7F);

    clear_input();
    set_options("R3", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_R3);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("modifier R3+L", 0x7F, 0x72, 0x7F);

    clear_input();
    set_options("R3", NULL, NULL);
    press(0, RETRO_DEVICE_ID_JOYPAD_L3);
    press(0, RETRO_DEVICE_ID_JOYPAD_L);
    run_fields();
    check_scan("modifier R3 L3+L", 0x7F, 0x78, 0x7F);

    /* The adapter logs the active options once per load, the first input per
     * port once, and the first gamepad keypad chord once. */
    if (log_count("input options modifier=") != 1) {
        fprintf(stderr, "FAIL: expected one input options line, got %u\n",
                log_count("input options modifier="));
        failures++;
    }
    if (log_count("input active port=0") != 1) {
        fprintf(stderr, "FAIL: expected one port 0 activity line, got %u\n",
                log_count("input active port=0"));
        failures++;
    }
    if (log_count("input active port=1") != 1) {
        fprintf(stderr, "FAIL: expected one port 1 activity line, got %u\n",
                log_count("input active port=1"));
        failures++;
    }
    if (log_count("keypad chord") != 1 ||
        !strstr(log_text, "keypad chord port=0 key=1 modifier=L3")) {
        fprintf(stderr, "FAIL: expected one L3 keypad 1 chord line\n");
        failures++;
    }

    retro_unload_game();
    retro_deinit();

    if (!have_frame) {
        fprintf(stderr, "FAIL: no frame was presented\n");
        failures++;
    }
    if (early_reads != 0) {
        fprintf(stderr, "FAIL: input state read before poll (%u reads)\n", early_reads);
        failures++;
    }
    if (failures != 0) {
        fprintf(stderr, "libretro adapter input test: %d failure(s)\n", failures);
        return 1;
    }
    puts("libretro adapter input test: passed");
    return 0;
}

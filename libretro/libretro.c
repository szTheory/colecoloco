/*
 * ColecoLoco libretro core
 *
 * Thin adapter over the installed ColecoLoco C11 core. It owns no guest
 * semantics: the machine advances one nominal field per retro_run, and the
 * adapter converts the core's index-8 frame and S16 mono PCM for libretro.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "libretro.h"
#include "colecoloco.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#endif

#define FRAME_WIDTH CV_VIDEO_WIDTH
#define FRAME_HEIGHT CV_VIDEO_HEIGHT
#define FRAME_PITCH (FRAME_WIDTH * (unsigned)sizeof(uint16_t))
#define AUDIO_MAX CV_AUDIO_MAX_SAMPLES_PER_ADVANCE
#define DEADZONE 8000

static retro_environment_t environ_cb;
static retro_video_refresh_t video_cb;
static retro_audio_sample_t audio_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t input_poll_cb;
static retro_input_state_t input_state_cb;
static retro_log_printf_t log_cb;

static cv_machine *machine;
static uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
static uint16_t rgb565[FRAME_WIDTH * FRAME_HEIGHT];
static uint16_t black[FRAME_WIDTH * FRAME_HEIGHT];
static int16_t mono[AUDIO_MAX];
static int16_t stereo[AUDIO_MAX * 2];
static uint16_t palette565[CV_PALETTE_ENTRY_COUNT];
static int logged_first_field;
static int logged_first_pixel;
static uint64_t logged_refusals;
static int logged_audio_not_ready;
static int logged_input_options;
static int logged_input_active[2];
static int logged_keypad_chord;
static int cheat_warning_logged;

/* Discoverable keypad options. Values are the documented default first, so a
 * missing or unknown frontend string falls back to L3/Shoulder/On without
 * indexing any array with the raw string. */
enum {
    OPTION_MODIFIER_L3 = 0,
    OPTION_MODIFIER_R3 = 1,
    OPTION_MODIFIER_DISABLED = 2,
    OPTION_LAYOUT_SHOULDER = 0,
    OPTION_LAYOUT_SELECT = 1,
    OPTION_LAYOUT_NUMERIC = 2
};

typedef struct adapter_options {
    unsigned modifier;
    unsigned layout;
    int suppress;
} adapter_options;

typedef struct keypad_map_entry {
    unsigned id;
    uint16_t bit;
} keypad_map_entry;

static adapter_options options = {
    OPTION_MODIFIER_L3, OPTION_LAYOUT_SHOULDER, 1
};

static struct retro_core_option_v2_definition core_options[] = {
    {
        "colecoloco_keypad_modifier",
        "Keypad Modifier",
        NULL,
        "Hold this button to turn the face, D-pad and shoulder buttons into the "
        "12-key keypad. Use R3 or Disabled if a frontend hotkey intercepts L3. "
        "When the modifier is not held, L and R are the two extra Super Action "
        "fire buttons (purple and blue).",
        NULL,
        NULL,
        {
            {"L3", "L3 (left stick click)"},
            {"R3", "R3 (right stick click)"},
            {"Disabled", "Disabled (keyboard only)"},
            {NULL, NULL}
        },
        "L3"
    },
    {
        "colecoloco_keypad_layout",
        "Keypad Layout",
        NULL,
        "Shoulder: 0=A 1=B 2=X 3=Y 4=L 5=R 6=L2 7=R2 8=Up 9=Down *=Left #=Right. "
        "Select: 6=Select 7=Start. Numeric: 0=Down 1=A 2=B 3=X 4=Y 5=L 6=R 7=L2 "
        "8=R2 9=Up *=Left #=Right.",
        NULL,
        NULL,
        {
            {"Shoulder", "Shoulder (default)"},
            {"Select", "Select/Start for 6/7"},
            {"Numeric", "Numeric (1=A)"},
            {NULL, NULL}
        },
        "Shoulder"
    },
    {
        "colecoloco_keypad_suppress",
        "Suppress Direction/Fire While Keypad Held",
        NULL,
        "When On, holding the modifier and selecting a keypad key sends only that "
        "keypad key with no direction or fire. The keyboard keypad is not suppressed.",
        NULL,
        NULL,
        {
            {"On", "On"},
            {"Off", "Off"},
            {NULL, NULL}
        },
        "On"
    },
    {0}
};

static void log_msg(enum retro_log_level level, const char *fmt, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, args);
    va_end(args);
    if (log_cb)
        log_cb(level, "%s", buffer);
    else
        fputs(buffer, stderr);
}

static uint16_t to_rgb565(uint8_t r, uint8_t g, uint8_t b) {
    return (uint16_t)(((uint16_t)(r & 0xF8u) << 8) |
                      ((uint16_t)(g & 0xFCu) << 3) |
                      ((uint16_t)b >> 3));
}

/* The colors are the core's nominal palette, derived from the VDP data manual
 * and not measured on any console or display. */
static void init_palette(void) {
    uint8_t rgb[CV_PALETTE_RGB888_BYTES];
    int i;
    if (cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, rgb, sizeof(rgb)) != CV_STATUS_OK)
        return;
    for (i = 0; i < CV_PALETTE_ENTRY_COUNT; i++)
        palette565[i] = to_rgb565(rgb[i * 3], rgb[i * 3 + 1], rgb[i * 3 + 2]);
}

/* Fixed labels for the core's published enum values. The adapter never decodes
 * VDP register bits; it only formats the query result. */
static const char *video_mode_name(uint32_t mode) {
    switch (mode) {
        case CV_VIDEO_MODE_GRAPHICS_I: return "GraphicsI";
        case CV_VIDEO_MODE_GRAPHICS_II: return "GraphicsII";
        case CV_VIDEO_MODE_MULTICOLOR: return "Multicolor";
        case CV_VIDEO_MODE_TEXT: return "Text";
        case CV_VIDEO_MODE_ILLEGAL: return "IllegalMode";
        default: return "Unknown";
    }
}

static const char *video_refusal_name(uint32_t reason) {
    switch (reason) {
        case CV_VIDEO_REFUSAL_NONE: return "None";
        case CV_VIDEO_REFUSAL_TEXT: return "Text";
        case CV_VIDEO_REFUSAL_MULTICOLOR: return "Multicolor";
        case CV_VIDEO_REFUSAL_EXTERNAL_VIDEO: return "ExternalVideo";
        case CV_VIDEO_REFUSAL_ILLEGAL_MODE: return "IllegalMode";
        default: return "Unknown";
    }
}

/* Frontend paths are UTF-8. Windows fopen reads them in the ANSI code page, so
 * open by the wide name there. A path that is not UTF-8 or does not fit is
 * refused. _wfopen normally also fails from MAX_PATH (260 units) unless the
 * host process is long-path aware. */
static FILE *open_for_read(const char *path) {
#ifdef _WIN32
    wchar_t wide[4096];
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide,
                             (int)(sizeof(wide) / sizeof(wide[0])))) {
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: path refused: not valid UTF-8, or 4096 UTF-16 "
                "units or longer\n");
        return NULL;
    }
    return _wfopen(wide, L"rb");
#else
    return fopen(path, "rb");
#endif
}

static int read_file_exact(const char *path, uint8_t **out, size_t expected) {
    FILE *file;
    long size;
    uint8_t *bytes;

    *out = NULL;
    file = open_for_read(path);
    if (!file)
        return 0;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size < 0 || (size_t)size != expected) {
        fclose(file);
        return 0;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0;
    }
    bytes = (uint8_t *)malloc(expected);
    if (!bytes) {
        fclose(file);
        return 0;
    }
    if (fread(bytes, 1, expected, file) != expected) {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);
    *out = bytes;
    return 1;
}

static int read_file_bounded(const char *path, uint8_t **out, size_t *out_size,
                             size_t maximum) {
    FILE *file;
    long size;
    uint8_t *bytes;

    *out = NULL;
    *out_size = 0;
    file = open_for_read(path);
    if (!file)
        return 0;
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return 0;
    }
    size = ftell(file);
    if (size <= 0 || (size_t)size > maximum) {
        fclose(file);
        return 0;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return 0;
    }
    bytes = (uint8_t *)malloc((size_t)size);
    if (!bytes) {
        fclose(file);
        return 0;
    }
    if (fread(bytes, 1, (size_t)size, file) != (size_t)size) {
        free(bytes);
        fclose(file);
        return 0;
    }
    fclose(file);
    *out = bytes;
    *out_size = (size_t)size;
    return 1;
}

static int load_bios(const char *system_dir, uint8_t **out) {
    static const char *const names[] = {
        "colecovision.rom", "coleco.rom", "bios.bin", "coleco/bios.bin",
        "firmware.bin"
    };
    char path[4096];
    size_t i;

    *out = NULL;
    if (!system_dir)
        return 0;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        int written = snprintf(path, sizeof(path), "%s/%s", system_dir, names[i]);
        if (written < 0 || (size_t)written >= sizeof(path))
            continue;
        if (read_file_exact(path, out, CV_FIRMWARE_SIZE_BYTES))
            return 1;
    }
    return 0;
}

/* Controls-screen metadata for the default Shoulder layout. Descriptors label
 * the controls; they do not remap them. The option values change the runtime
 * mapping, while this list reflects the default. A frontend keeps one label per
 * port and button, so each button has one entry that names both its plain use
 * and its keypad chord. */
static struct retro_input_descriptor input_descriptors[] = {
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-pad Up / Keypad 8 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-pad Down / Keypad 9 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-pad Left / Keypad * (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-pad Right / Keypad # (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Left Fire / Keypad 1 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Right Fire / Keypad 0 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Keypad 2 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Keypad 3 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Purple Fire / Keypad 4 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Blue Fire / Keypad 5 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Keypad 6 (hold L3)"},
    {0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Keypad 7 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP, "D-pad Up / Keypad 8 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN, "D-pad Down / Keypad 9 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "D-pad Left / Keypad * (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "D-pad Right / Keypad # (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B, "Left Fire / Keypad 1 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Right Fire / Keypad 0 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Keypad 2 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_Y, "Keypad 3 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L, "Purple Fire / Keypad 4 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R, "Blue Fire / Keypad 5 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Keypad 6 (hold L3)"},
    {1, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Keypad 7 (hold L3)"},
    {0, 0, 0, 0, NULL}
};

static void register_input_descriptors(void) {
    if (environ_cb)
        (void)environ_cb(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, input_descriptors);
}

static unsigned option_index(const char *key, const char *const *names, unsigned count) {
    struct retro_variable var;
    unsigned i;

    var.key = key;
    var.value = NULL;
    if (!environ_cb || !environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) || !var.value)
        return 0;
    for (i = 0; i < count; i++) {
        if (strcmp(var.value, names[i]) == 0)
            return i;
    }
    return 0;
}

static void refresh_options(void) {
    static const char *const modifiers[] = {"L3", "R3", "Disabled"};
    static const char *const layouts[] = {"Shoulder", "Select", "Numeric"};
    static const char *const suppress_values[] = {"On", "Off"};

    options.modifier = option_index("colecoloco_keypad_modifier", modifiers, 3);
    options.layout = option_index("colecoloco_keypad_layout", layouts, 3);
    options.suppress = option_index("colecoloco_keypad_suppress", suppress_values, 2) == 0;
}

/* Fixed labels for the active option values. The input diagnostic logs these
 * names and numeric values only; it never interpolates a caller string. */
static const char *modifier_name(unsigned modifier) {
    switch (modifier) {
        case OPTION_MODIFIER_R3: return "R3";
        case OPTION_MODIFIER_DISABLED: return "Disabled";
        case OPTION_MODIFIER_L3:
        default: return "L3";
    }
}

static const char *layout_name(unsigned layout) {
    switch (layout) {
        case OPTION_LAYOUT_SELECT: return "Select";
        case OPTION_LAYOUT_NUMERIC: return "Numeric";
        case OPTION_LAYOUT_SHOULDER:
        default: return "Shoulder";
    }
}

static unsigned keypad_index(uint16_t keys) {
    unsigned index;
    for (index = 0; index < 12; index++) {
        if (keys & (uint16_t)(1u << index))
            return index;
    }
    return 0;
}

static void register_core_options(void) {
    unsigned version = 0;
    unsigned i;

    if (!environ_cb)
        return;
    if (!environ_cb(RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION, &version) || version == 0)
        return;
    if (version >= 2) {
        struct retro_core_options_v2 options_v2;
        options_v2.categories = NULL;
        options_v2.definitions = core_options;
        /* A false return means "no categories", not a failed registration. */
        (void)environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2, &options_v2);
        return;
    }
    {
        struct retro_core_option_definition options_v1[4];
        memset(options_v1, 0, sizeof(options_v1));
        for (i = 0; i < 3; i++) {
            options_v1[i].key = core_options[i].key;
            options_v1[i].desc = core_options[i].desc;
            options_v1[i].info = core_options[i].info;
            memcpy(options_v1[i].values, core_options[i].values,
                   sizeof(options_v1[i].values));
            options_v1[i].default_value = core_options[i].default_value;
        }
        (void)environ_cb(RETRO_ENVIRONMENT_SET_CORE_OPTIONS, options_v1);
    }
}

static int modifier_pressed(unsigned port) {
    unsigned id;

    if (!input_state_cb || options.modifier == OPTION_MODIFIER_DISABLED)
        return 0;
    id = options.modifier == OPTION_MODIFIER_R3 ? RETRO_DEVICE_ID_JOYPAD_R3
                                                : RETRO_DEVICE_ID_JOYPAD_L3;
    return input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, id) != 0;
}

static uint8_t normalize_directions(uint8_t directions) {
    if ((directions & CV_DIRECTION_NORTH) && (directions & CV_DIRECTION_SOUTH))
        directions = (uint8_t)(directions & ~CV_DIRECTION_SOUTH);
    if ((directions & CV_DIRECTION_EAST) && (directions & CV_DIRECTION_WEST))
        directions = (uint8_t)(directions & ~CV_DIRECTION_WEST);
    return directions;
}

static uint16_t normalize_keys(uint16_t keys) {
    int i;
    if (keys == 0)
        return 0;
    for (i = 0; i < 12; i++) {
        if (keys & (uint16_t)(1u << i))
            return (uint16_t)(1u << i);
    }
    return 0;
}

static uint16_t keyboard_keys(void) {
    static const struct {
        unsigned key;
        uint16_t bit;
    } map[] = {
        {RETROK_0, CV_KEYPAD_0}, {RETROK_1, CV_KEYPAD_1},
        {RETROK_2, CV_KEYPAD_2}, {RETROK_3, CV_KEYPAD_3},
        {RETROK_4, CV_KEYPAD_4}, {RETROK_5, CV_KEYPAD_5},
        {RETROK_6, CV_KEYPAD_6}, {RETROK_7, CV_KEYPAD_7},
        {RETROK_8, CV_KEYPAD_8}, {RETROK_9, CV_KEYPAD_9},
        /* The faithful star/hash keys plus common keyboard aliases. US layouts
         * may deliver Shift+8/Shift+3 as RETROK_8/RETROK_3, which are already
         * keypad 8/3, so these aliases are documented rather than universal. */
        {RETROK_ASTERISK, CV_KEYPAD_STAR}, {RETROK_MINUS, CV_KEYPAD_STAR},
        {RETROK_KP_MULTIPLY, CV_KEYPAD_STAR},
        {RETROK_HASH, CV_KEYPAD_HASH}, {RETROK_EQUALS, CV_KEYPAD_HASH}
    };
    uint16_t keys = 0;
    size_t i;

    if (!input_state_cb)
        return 0;
    for (i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (input_state_cb(0, RETRO_DEVICE_KEYBOARD, 0, map[i].key))
            keys |= map[i].bit;
    }
    return normalize_keys(keys);
}

/* Hold the configured modifier to turn the D-pad and face/shoulder buttons into
 * the 12-key keypad. This is a documented convenience mapping; the keyboard is
 * the faithful path. Keypad precedence is the lowest set bit in the documented
 * order 0,1,...,9,*, #, matching normalize_keys and the core's single-key rule.
 *
 * Shoulder (default): 0=A 1=B 2=X 3=Y 4=L 5=R 6=L2 7=R2 8=Up 9=Down *=Left #=Right
 * Select:             6=Select 7=Start (rest as Shoulder)
 * Numeric:            0=Down 1=A 2=B 3=X 4=Y 5=L 6=R 7=L2 8=R2 9=Up *=Left #=Right
 */
static uint16_t gamepad_keys(unsigned port) {
    static const keypad_map_entry shoulder_map[] = {
        {RETRO_DEVICE_ID_JOYPAD_A, CV_KEYPAD_0},
        {RETRO_DEVICE_ID_JOYPAD_B, CV_KEYPAD_1},
        {RETRO_DEVICE_ID_JOYPAD_X, CV_KEYPAD_2},
        {RETRO_DEVICE_ID_JOYPAD_Y, CV_KEYPAD_3},
        {RETRO_DEVICE_ID_JOYPAD_L, CV_KEYPAD_4},
        {RETRO_DEVICE_ID_JOYPAD_R, CV_KEYPAD_5},
        {RETRO_DEVICE_ID_JOYPAD_L2, CV_KEYPAD_6},
        {RETRO_DEVICE_ID_JOYPAD_R2, CV_KEYPAD_7},
        {RETRO_DEVICE_ID_JOYPAD_UP, CV_KEYPAD_8},
        {RETRO_DEVICE_ID_JOYPAD_DOWN, CV_KEYPAD_9},
        {RETRO_DEVICE_ID_JOYPAD_LEFT, CV_KEYPAD_STAR},
        {RETRO_DEVICE_ID_JOYPAD_RIGHT, CV_KEYPAD_HASH}
    };
    static const keypad_map_entry select_map[] = {
        {RETRO_DEVICE_ID_JOYPAD_A, CV_KEYPAD_0},
        {RETRO_DEVICE_ID_JOYPAD_B, CV_KEYPAD_1},
        {RETRO_DEVICE_ID_JOYPAD_X, CV_KEYPAD_2},
        {RETRO_DEVICE_ID_JOYPAD_Y, CV_KEYPAD_3},
        {RETRO_DEVICE_ID_JOYPAD_L, CV_KEYPAD_4},
        {RETRO_DEVICE_ID_JOYPAD_R, CV_KEYPAD_5},
        {RETRO_DEVICE_ID_JOYPAD_SELECT, CV_KEYPAD_6},
        {RETRO_DEVICE_ID_JOYPAD_START, CV_KEYPAD_7},
        {RETRO_DEVICE_ID_JOYPAD_UP, CV_KEYPAD_8},
        {RETRO_DEVICE_ID_JOYPAD_DOWN, CV_KEYPAD_9},
        {RETRO_DEVICE_ID_JOYPAD_LEFT, CV_KEYPAD_STAR},
        {RETRO_DEVICE_ID_JOYPAD_RIGHT, CV_KEYPAD_HASH}
    };
    static const keypad_map_entry numeric_map[] = {
        {RETRO_DEVICE_ID_JOYPAD_DOWN, CV_KEYPAD_0},
        {RETRO_DEVICE_ID_JOYPAD_A, CV_KEYPAD_1},
        {RETRO_DEVICE_ID_JOYPAD_B, CV_KEYPAD_2},
        {RETRO_DEVICE_ID_JOYPAD_X, CV_KEYPAD_3},
        {RETRO_DEVICE_ID_JOYPAD_Y, CV_KEYPAD_4},
        {RETRO_DEVICE_ID_JOYPAD_L, CV_KEYPAD_5},
        {RETRO_DEVICE_ID_JOYPAD_R, CV_KEYPAD_6},
        {RETRO_DEVICE_ID_JOYPAD_L2, CV_KEYPAD_7},
        {RETRO_DEVICE_ID_JOYPAD_R2, CV_KEYPAD_8},
        {RETRO_DEVICE_ID_JOYPAD_UP, CV_KEYPAD_9},
        {RETRO_DEVICE_ID_JOYPAD_LEFT, CV_KEYPAD_STAR},
        {RETRO_DEVICE_ID_JOYPAD_RIGHT, CV_KEYPAD_HASH}
    };
    const keypad_map_entry *map;
    size_t count;
    size_t i;
    uint16_t keys = 0;

    if (!input_state_cb || !modifier_pressed(port))
        return 0;
    if (options.layout == OPTION_LAYOUT_SELECT) {
        map = select_map;
        count = sizeof(select_map) / sizeof(select_map[0]);
    } else if (options.layout == OPTION_LAYOUT_NUMERIC) {
        map = numeric_map;
        count = sizeof(numeric_map) / sizeof(numeric_map[0]);
    } else {
        map = shoulder_map;
        count = sizeof(shoulder_map) / sizeof(shoulder_map[0]);
    }
    for (i = 0; i < count; i++) {
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, map[i].id))
            keys |= map[i].bit;
    }
    return normalize_keys(keys);
}

static void update_inputs(void) {
    cv_controller_inputs inputs;
    unsigned port;

    memset(&inputs, 0, sizeof(inputs));
    if (!machine || !input_state_cb)
        return;

    for (port = 0; port < 2; port++) {
        uint8_t directions = 0;
        uint8_t fire = 0;
        uint16_t keys;
        int chord = 0;
        int16_t axis_x;
        int16_t axis_y;

        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_UP))
            directions |= CV_DIRECTION_NORTH;
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_DOWN))
            directions |= CV_DIRECTION_SOUTH;
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT))
            directions |= CV_DIRECTION_WEST;
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT))
            directions |= CV_DIRECTION_EAST;

        axis_x = input_state_cb(port, RETRO_DEVICE_ANALOG,
                                RETRO_DEVICE_INDEX_ANALOG_LEFT,
                                RETRO_DEVICE_ID_ANALOG_X);
        axis_y = input_state_cb(port, RETRO_DEVICE_ANALOG,
                                RETRO_DEVICE_INDEX_ANALOG_LEFT,
                                RETRO_DEVICE_ID_ANALOG_Y);
        if (axis_x < -DEADZONE)
            directions |= CV_DIRECTION_WEST;
        else if (axis_x > DEADZONE)
            directions |= CV_DIRECTION_EAST;
        if (axis_y < -DEADZONE)
            directions |= CV_DIRECTION_NORTH;
        else if (axis_y > DEADZONE)
            directions |= CV_DIRECTION_SOUTH;

        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B))
            fire |= CV_FIRE_LEFT;
        if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A))
            fire |= CV_FIRE_RIGHT;
        /* Under the modifier L and R are keypad keys, with suppression On or
         * Off, so they add no extra fire button then. */
        if (!modifier_pressed(port)) {
            if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L))
                fire |= CV_FIRE_PURPLE;
            if (input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R))
                fire |= CV_FIRE_BLUE;
        }

        /* Read the keyboard keypad first (Port 1 only); then the gamepad chord.
         * Only the gamepad chord suppresses directions and fire, so a keyboard
         * keypad key stays simultaneous with movement. */
        keys = (port == 0) ? keyboard_keys() : 0;
        if (keys == 0) {
            keys = gamepad_keys(port);
            if (keys != 0) {
                chord = 1;
                if (options.suppress) {
                    directions = 0;
                    fire = 0;
                }
            }
        }

        /* One-time input diagnostics: the first non-zero input per port shows
         * which port the frontend actually drives, and the first gamepad
         * keypad chord shows which modifier and key reached the core. */
        if (!logged_input_active[port] &&
            (directions != 0 || fire != 0 || keys != 0)) {
            log_msg(RETRO_LOG_INFO, "ColecoLoco: input active port=%u\n", port);
            logged_input_active[port] = 1;
        }
        if (chord && !logged_keypad_chord) {
            log_msg(RETRO_LOG_INFO,
                    "ColecoLoco: keypad chord port=%u key=%u modifier=%s\n",
                    port, keypad_index(keys), modifier_name(options.modifier));
            logged_keypad_chord = 1;
        }

        inputs.ports[port].directions = normalize_directions(directions);
        inputs.ports[port].fire_buttons = fire;
        inputs.ports[port].keypad_keys = normalize_keys(keys);
    }

    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK)
        log_msg(RETRO_LOG_WARN, "ColecoLoco: input snapshot refused; keeping prior snapshot\n");
}

static void convert_frame(void) {
    int y;
    for (y = 0; y < FRAME_HEIGHT; y++) {
        const uint8_t *source = pixels + (size_t)y * CV_VIDEO_ROW_BYTES;
        uint16_t *destination = rgb565 + (size_t)y * FRAME_WIDTH;
        int x;
        for (x = 0; x < FRAME_WIDTH; x++)
            destination[x] = palette565[source[x] & 0x0Fu];
    }
}

static void present_frame(void) {
    cv_video_frame_info info;
    cv_status status;

    if (!video_cb)
        return;
    status = cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info);
    if (status == CV_STATUS_OK) {
        cv_video_status_info status_info;
        if (!logged_first_field &&
            cv_machine_get_video_status(machine, &status_info) == CV_STATUS_OK) {
            log_msg(RETRO_LOG_INFO,
                    "ColecoLoco: first field frame=%llu tick=%llu mode=%s supported=yes\n",
                    (unsigned long long)status_info.frame_number,
                    (unsigned long long)status_info.completed_at_tick,
                    video_mode_name(status_info.latched_mode));
            logged_first_field = 1;
        }
        if (!logged_first_pixel) {
            size_t index;
            /* A pixel is drawn when its palette index is above 1: index 0 is
             * transparent and 1 is black. The owner probe uses the same rule. */
            for (index = 0; index < sizeof(pixels); index++) {
                if (pixels[index] > 1) {
                    log_msg(RETRO_LOG_INFO,
                            "ColecoLoco: first non-black pixel frame=%llu tick=%llu index=%zu\n",
                            (unsigned long long)info.frame_number,
                            (unsigned long long)info.completed_at_tick,
                            index);
                    logged_first_pixel = 1;
                    break;
                }
            }
        }
        convert_frame();
        video_cb(rgb565, FRAME_WIDTH, FRAME_HEIGHT, FRAME_PITCH);
        return;
    }
    if (status == CV_STATUS_VIDEO_UNSUPPORTED) {
        cv_video_status_info status_info;
        if (cv_machine_get_video_status(machine, &status_info) == CV_STATUS_OK) {
            const unsigned key = (status_info.latched_mode << 3) |
                                 status_info.refusal_reason;
            if (key < 64 && (logged_refusals & (UINT64_C(1) << key)) == 0) {
                cv_profile_info profile;
                uint32_t cart = 0;
                if (cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK)
                    cart = profile.cartridge_size_bytes;
                logged_refusals |= UINT64_C(1) << key;
                log_msg(RETRO_LOG_WARN,
                        "ColecoLoco: refused field frame=%llu tick=%llu mode=%s "
                        "reason=%s cart=%u; showing black. The R1 bit 7 4 or 16 KiB "
                        "selector is accepted\n",
                        (unsigned long long)status_info.frame_number,
                        (unsigned long long)status_info.completed_at_tick,
                        video_mode_name(status_info.latched_mode),
                        video_refusal_name(status_info.refusal_reason),
                        cart);
            }
        }
    }
    /* VIDEO_NOT_READY before the first field and unsupported fields both
     * present black rather than a stale frame. */
    video_cb(black, FRAME_WIDTH, FRAME_HEIGHT, FRAME_PITCH);
}

static void present_audio(void) {
    cv_audio_block_info info;
    cv_status status;
    uint32_t i;
    size_t done, got;

    if (!audio_batch_cb)
        return;
    status = cv_machine_copy_audio_block(machine, mono, AUDIO_MAX, &info);
    if (status != CV_STATUS_OK) {
        if (status == CV_STATUS_AUDIO_NOT_READY && !logged_audio_not_ready) {
            log_msg(RETRO_LOG_INFO, "ColecoLoco: audio is not ready before the first advance\n");
            logged_audio_not_ready = 1;
        }
        return;
    }
    if (info.sample_count == 0)
        return;
    if (info.sample_count > AUDIO_MAX)
        return;
    for (i = 0; i < info.sample_count; i++) {
        stereo[i * 2u] = mono[i];
        stereo[i * 2u + 1u] = mono[i];
    }
    /* The frontend may accept part of a batch; 0 or more than asked ends it. */
    for (done = 0; done < info.sample_count; done += got) {
        got = audio_batch_cb(stereo + done * 2u, info.sample_count - done);
        if (got == 0 || got > info.sample_count - done)
            break;
    }
}

void retro_set_environment(retro_environment_t cb) { environ_cb = cb; }
void retro_set_video_refresh(retro_video_refresh_t cb) { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb) { audio_cb = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb) { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb) { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_get_system_info(struct retro_system_info *info) {
    memset(info, 0, sizeof(*info));
    info->library_name = "ColecoLoco";
    info->library_version = "0.8.0-preview.2";
    info->valid_extensions = "bin|rom|col|cv";
    info->need_fullpath = true;
    info->block_extract = false;
}

void retro_get_system_av_info(struct retro_system_av_info *info) {
    memset(info, 0, sizeof(*info));
    info->geometry.base_width = FRAME_WIDTH;
    info->geometry.base_height = FRAME_HEIGHT;
    info->geometry.max_width = FRAME_WIDTH;
    info->geometry.max_height = FRAME_HEIGHT;
    info->geometry.aspect_ratio = 4.0f / 3.0f;
    info->timing.fps = 59.9227434043;
    info->timing.sample_rate = (double)CV_AUDIO_SAMPLE_RATE_HZ;
}

void retro_init(void) {
    struct retro_log_callback logger;

    machine = NULL;
    log_cb = NULL;
    if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logger))
        log_cb = logger.log;
    register_core_options();
    register_input_descriptors();
    refresh_options();
    init_palette();
    memset(black, 0, sizeof(black));
    logged_first_field = 0;
    logged_first_pixel = 0;
    logged_refusals = 0;
    logged_audio_not_ready = 0;
    logged_input_options = 0;
    logged_input_active[0] = 0;
    logged_input_active[1] = 0;
    logged_keypad_chord = 0;
    cheat_warning_logged = 0;
}

void retro_deinit(void) {
    if (machine) {
        cv_machine_destroy(machine);
        machine = NULL;
    }
}

bool retro_load_game(const struct retro_game_info *game) {
    const char *system_dir = NULL;
    uint8_t *bios = NULL;
    uint8_t *cartridge = NULL;
    const uint8_t *cartridge_data = NULL;
    size_t cartridge_size = 0;
    bool megacart;
    cv_machine_config config;
    cv_status status;
    enum retro_pixel_format format = RETRO_PIXEL_FORMAT_RGB565;

    /* Every refusal below leaves no game loaded. */
    retro_unload_game();
    if (!game || (!game->path && (!game->data || game->size == 0))) {
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: no usable cartridge supplied; provide a path or "
                "nonzero-size data\n");
        return false;
    }
    if (!environ_cb ||
        !environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &system_dir) ||
        !system_dir) {
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: no system directory; place an 8 KiB ColecoVision "
                "BIOS in the system directory\n");
        return false;
    }
    if (!load_bios(system_dir, &bios)) {
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: missing or wrong-size BIOS. Expected exactly 8192 "
                "bytes named colecovision.rom in the system directory\n");
        return false;
    }

    if (game->data && game->size > 0) {
        cartridge_data = (const uint8_t *)game->data;
        cartridge_size = game->size;
    } else if (!read_file_bounded(game->path, &cartridge, &cartridge_size,
                                  CV_MEGACART_SIZE_1024K_BYTES)) {
        free(bios);
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: cartridge image is missing, unreadable or over the "
                "1048576-byte limit\n");
        return false;
    } else {
        cartridge_data = cartridge;
    }

    memset(&config, 0, sizeof(config));
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){bios, CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    free(bios);
    if (status != CV_STATUS_OK || !machine) {
        free(cartridge);
        log_msg(RETRO_LOG_ERROR, "ColecoLoco: machine creation failed (%d)\n", (int)status);
        return false;
    }

    /* Size alone chooses the loader; the core admits 1 to 32768 bytes flat and
       the exact MegaCart sizes. */
    megacart = cartridge_size >= CV_MEGACART_SIZE_64K_BYTES;
    status = (megacart ? cv_machine_load_megacart : cv_machine_load_flat_cartridge)(
        machine, (cv_byte_span){cartridge_data, cartridge_size});
    free(cartridge);
    if (status != CV_STATUS_OK) {
        cv_machine_destroy(machine);
        machine = NULL;
        log_msg(RETRO_LOG_ERROR,
                "ColecoLoco: cartridge refused (%d). Flat 1 to 32768 bytes, or "
                "MegaCart 65536, 131072, 262144, 524288 or 1048576 bytes only; "
                "other mappers and sizes are unsupported\n",
                (int)status);
        return false;
    }

    if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &format)) {
        cv_machine_destroy(machine);
        machine = NULL;
        log_msg(RETRO_LOG_ERROR, "ColecoLoco: frontend refused RGB565 video\n");
        return false;
    }

    init_palette();
    memset(black, 0, sizeof(black));
    logged_first_field = 0;
    logged_first_pixel = 0;
    logged_refusals = 0;
    logged_audio_not_ready = 0;
    logged_input_options = 0;
    logged_input_active[0] = 0;
    logged_input_active[1] = 0;
    logged_keypad_chord = 0;
    cheat_warning_logged = 0;
    log_msg(RETRO_LOG_INFO,
            "ColecoLoco: loaded %zu-byte %scartridge with the normal firmware route; "
            "one field = 59736 ticks, 59.9227 fields per second, 48 kHz mono PCM\n",
            cartridge_size, megacart ? "MegaCart " : "");
    refresh_options();
    if (!logged_input_options) {
        log_msg(RETRO_LOG_INFO,
                "ColecoLoco: input options modifier=%s layout=%s suppress=%s\n",
                modifier_name(options.modifier), layout_name(options.layout),
                options.suppress ? "On" : "Off");
        logged_input_options = 1;
    }
    return true;
}

void retro_unload_game(void) {
    if (machine) {
        cv_machine_destroy(machine);
        machine = NULL;
    }
    cheat_warning_logged = 0;
}

void retro_reset(void) {
    if (!machine)
        return;
    if (cv_machine_reset(machine) != CV_STATUS_OK)
        log_msg(RETRO_LOG_WARN, "ColecoLoco: reset refused\n");
    logged_first_field = 0;
    logged_first_pixel = 0;
    logged_refusals = 0;
    logged_audio_not_ready = 0;
    logged_input_active[0] = 0;
    logged_input_active[1] = 0;
    logged_keypad_chord = 0;
    cheat_warning_logged = 0;
}

void retro_run(void) {
    cv_advance_result result;
    cv_status status;
    bool options_updated = false;

    if (!machine) {
        if (video_cb)
            video_cb(black, FRAME_WIDTH, FRAME_HEIGHT, FRAME_PITCH);
        return;
    }
    if (environ_cb &&
        environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &options_updated) &&
        options_updated)
        refresh_options();
    if (input_poll_cb)
        input_poll_cb();
    update_inputs();
    status = cv_machine_advance(machine, CV_NTSC_FIELD_TICKS, &result);
    if (status != CV_STATUS_OK) {
        log_msg(RETRO_LOG_ERROR, "ColecoLoco: advance failed (%d)\n", (int)status);
        if (video_cb)
            video_cb(black, FRAME_WIDTH, FRAME_HEIGHT, FRAME_PITCH);
        return;
    }
    present_frame();
    present_audio();
}

static void reset_one_shot_logs(void) {
    logged_first_field = 0;
    logged_first_pixel = 0;
    logged_refusals = 0;
    logged_audio_not_ready = 0;
    logged_input_active[0] = 0;
    logged_input_active[1] = 0;
    logged_keypad_chord = 0;
}

size_t retro_serialize_size(void) {
    size_t required = 0;

    if (!machine || cv_machine_get_state_size(machine, &required) != CV_STATUS_OK)
        return 0;
    return required;
}

bool retro_serialize(void *data, size_t size) {
    size_t required = 0;
    size_t written = 0;

    if (!machine || !data)
        return false;
    if (cv_machine_get_state_size(machine, &required) != CV_STATUS_OK)
        return false;
    if (size < required)
        return false;
    if (cv_machine_save_state(machine, (uint8_t *)data, size, &written) != CV_STATUS_OK)
        return false;
    return written == required;
}

bool retro_unserialize(const void *data, size_t size) {
    if (!machine || !data)
        return false;
    if (cv_machine_load_state(machine, (const uint8_t *)data, size) != CV_STATUS_OK)
        return false;
    /* A loaded state publishes fresh output; allow the next field to log again
     * instead of staying silent behind a pre-import one-shot flag. */
    reset_one_shot_logs();
    return true;
}

void retro_cheat_reset(void) { cheat_warning_logged = 0; }

void retro_cheat_set(unsigned index, bool enabled, const char *code) {
    (void)index;
    (void)enabled;
    (void)code;
    if (cheat_warning_logged)
        return;
    cheat_warning_logged = 1;
    log_msg(RETRO_LOG_WARN,
            "ColecoLoco: emulator-handler cheats are ignored; only RetroArch-handled "
            "raw RAM cheats (handler = 1) work. This core exposes only 1 KiB of system "
            "RAM at offsets 0x0000-0x03FF; there is no core-side cheat engine.\n");
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info,
                             size_t num) {
    (void)type; (void)info; (void)num;
    return false;
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }

void *retro_get_memory_data(unsigned id) {
    cv_mutable_byte_span span;

    if (!machine || id != RETRO_MEMORY_SYSTEM_RAM)
        return NULL;
    if (cv_machine_get_memory_span(machine, CV_MEMORY_SYSTEM_RAM, &span) != CV_STATUS_OK)
        return NULL;
    return span.data;
}

size_t retro_get_memory_size(unsigned id) {
    cv_mutable_byte_span span;

    if (!machine || id != RETRO_MEMORY_SYSTEM_RAM)
        return 0;
    if (cv_machine_get_memory_span(machine, CV_MEMORY_SYSTEM_RAM, &span) != CV_STATUS_OK)
        return 0;
    return span.size;
}

void retro_set_controller_port_device(unsigned port, unsigned device) {
    if (device != RETRO_DEVICE_JOYPAD && device != RETRO_DEVICE_NONE)
        log_msg(RETRO_LOG_INFO,
                "ColecoLoco: port %u device %u ignored; standard logical "
                "controllers are used\n", port, device);
}

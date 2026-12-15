/*
 * Headless libretro adapter diagnostics test. It captures adapter log lines and
 * proves the query-driven refusal diagnostic, the first-field/first-non-black
 * lines and the absence of paths, byte dumps and protected content.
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

#define MAX_LOG_LINES 64
#define MAX_LOG_LINE 512
#define FRAME_WIDTH 256u
#define FRAME_HEIGHT 192u
#define FRAME_PITCH (FRAME_WIDTH * 2u)

static const char *system_dir;
static char log_lines[MAX_LOG_LINES][MAX_LOG_LINE];
static unsigned log_count;

static void reset_logs(void) {
    log_count = 0;
    memset(log_lines, 0, sizeof(log_lines));
}

static void log_sink(enum retro_log_level level, const char *fmt, ...) {
    va_list args;
    (void)level;
    if (log_count >= MAX_LOG_LINES)
        return;
    va_start(args, fmt);
    vsnprintf(log_lines[log_count], MAX_LOG_LINE, fmt, args);
    va_end(args);
    log_count++;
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
        case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
            return true;
        case RETRO_ENVIRONMENT_GET_VARIABLE:
            if (data)
                ((struct retro_variable *)data)->value = NULL;
            return false;
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool *)data = false;
            return true;
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
            return true;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *)data)->log = log_sink;
            return true;
        default:
            return false;
    }
}

static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
    (void)data;
    (void)width;
    (void)height;
    (void)pitch;
}

static void audio_cb(int16_t left, int16_t right) {
    (void)left;
    (void)right;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames) {
    (void)data;
    return frames;
}

static void input_poll_cb(void) {}

static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    (void)port;
    (void)device;
    (void)index;
    (void)id;
    return 0;
}

static unsigned count_lines(const char *needle) {
    unsigned count = 0;
    unsigned i;
    for (i = 0; i < log_count; i++) {
        if (strstr(log_lines[i], needle) != NULL)
            count++;
    }
    return count;
}

static const char *find_line(const char *needle) {
    unsigned i;
    for (i = 0; i < log_count; i++) {
        if (strstr(log_lines[i], needle) != NULL)
            return log_lines[i];
    }
    return NULL;
}

static int line_has_all(const char *line, const char *const *needles, size_t count) {
    size_t i;
    if (line == NULL)
        return 0;
    for (i = 0; i < count; i++) {
        if (strstr(line, needles[i]) == NULL) {
            fprintf(stderr, "diagnostic line is missing %s: %s\n", needles[i], line);
            return 0;
        }
    }
    return 1;
}

static int lines_are_redacted(void) {
    unsigned i;
    for (i = 0; i < log_count; i++) {
        if (strchr(log_lines[i], '/') != NULL || strchr(log_lines[i], '\\') != NULL ||
            strstr(log_lines[i], "0x") != NULL ||
            (system_dir && strstr(log_lines[i], system_dir) != NULL) ||
            strlen(log_lines[i]) >= 200) {
            fprintf(stderr, "diagnostic line is not redacted: %s\n", log_lines[i]);
            return 0;
        }
    }
    return 1;
}

static int load_and_run(const char *cartridge, unsigned fields) {
    struct retro_game_info game;
    unsigned i;
    memset(&game, 0, sizeof(game));
    game.path = cartridge;
    if (!retro_load_game(&game)) {
        fprintf(stderr, "retro_load_game failed for %s\n", cartridge);
        return 0;
    }
    for (i = 0; i < fields; i++)
        retro_run();
    retro_unload_game();
    return 1;
}

/* adapter-refused.bin selects external video with the R0 value at offset 0x101
 * and Graphics I with the R1 value at offset 0x109. Patch both to select a mode
 * the core draws. */
static int write_mode_cart(const char *source, const char *target, uint8_t r1) {
    static uint8_t cart[32768];
    FILE *file = fopen(source, "rb");
    size_t size;
    int extra;
    int written;

    if (file == NULL) {
        fprintf(stderr, "the refused fixture could not be opened\n");
        return 0;
    }
    size = fread(cart, 1, sizeof(cart), file);
    extra = fgetc(file);
    fclose(file);
    if (size != sizeof(cart) || extra != EOF || cart[0x101] != 0x01 || cart[0x109] != 0x40) {
        fprintf(stderr, "the refused fixture does not have the expected bytes\n");
        return 0;
    }
    cart[0x101] = 0x00; /* external video off */
    cart[0x109] = r1;
    file = fopen(target, "wb");
    if (file == NULL) {
        fprintf(stderr, "the mode fixture could not be created\n");
        return 0;
    }
    written = fwrite(cart, 1, sizeof(cart), file) == sizeof(cart);
    if (fclose(file) != 0 || !written) {
        fprintf(stderr, "the mode fixture could not be written\n");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv) {
    char refused_cart[4096];
    char input_cart[4096];
    char mode_cart[4096];
    char missing_bios[4096];
    static const char *const refusal_needles[] = {
        "mode=GraphicsI", "reason=ExternalVideo", "frame=1", "tick=59736", "cart=32768"
    };
    static const char *const first_field_needles[] = {
        "frame=1", "tick=59736", "mode=GraphicsI", "supported=yes"
    };
    static const struct {
        uint8_t r1;
        const char *mode;
    } drawn_modes[] = {
        {0x50, "mode=Text"},
        {0x48, "mode=Multicolor"}
    };
    size_t mode_index;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <system-dir> <wrong-size-cartridge>\n", argv[0]);
        return 2;
    }
    if (snprintf(refused_cart, sizeof(refused_cart), "%s/adapter-refused.bin", argv[1]) >=
            (int)sizeof(refused_cart) ||
        snprintf(input_cart, sizeof(input_cart), "%s/adapter-input.bin", argv[1]) >=
            (int)sizeof(input_cart) ||
        snprintf(mode_cart, sizeof(mode_cart), "%s/adapter-mode.bin", argv[1]) >=
            (int)sizeof(mode_cart) ||
        snprintf(missing_bios, sizeof(missing_bios), "%s/missing-bios", argv[1]) >=
            (int)sizeof(missing_bios)) {
        fprintf(stderr, "fixture path exceeded the diagnostic test bound\n");
        return 1;
    }

    retro_set_environment(environment_cb);
    retro_set_video_refresh(video_cb);
    retro_set_audio_sample(audio_cb);
    retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);
    retro_init();

    system_dir = argv[1];
    reset_logs();
    if (!load_and_run(refused_cart, 3))
        return 1;
    if (count_lines("refused field") != 1) {
        fprintf(stderr, "expected one refusal line, got %u\n", count_lines("refused field"));
        return 1;
    }
    if (!line_has_all(find_line("refused field"), refusal_needles,
                      sizeof(refusal_needles) / sizeof(refusal_needles[0])))
        return 1;
    if (count_lines("first field") != 0 || count_lines("first non-black") != 0) {
        fprintf(stderr, "a refused field produced a first-field or pixel line\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

    for (mode_index = 0; mode_index < sizeof(drawn_modes) / sizeof(drawn_modes[0]);
         mode_index++) {
        const char *const needles[] = {
            "frame=1", "tick=59736", drawn_modes[mode_index].mode, "supported=yes"
        };
        if (!write_mode_cart(refused_cart, mode_cart, drawn_modes[mode_index].r1))
            return 1;
        reset_logs();
        if (!load_and_run(mode_cart, 3))
            return 1;
        if (count_lines("refused field") != 0) {
            fprintf(stderr, "a mode the core draws was refused\n");
            return 1;
        }
        if (count_lines("first field") != 1) {
            fprintf(stderr, "expected one first-field line, got %u\n",
                    count_lines("first field"));
            return 1;
        }
        if (!line_has_all(find_line("first field"), needles,
                          sizeof(needles) / sizeof(needles[0])))
            return 1;
        if (!lines_are_redacted())
            return 1;
    }

    system_dir = argv[1];
    reset_logs();
    if (!load_and_run(input_cart, 3))
        return 1;
    if (count_lines("first field") != 1 || count_lines("first non-black pixel") != 1) {
        fprintf(stderr, "expected one first-field and one first-non-black line, got %u and %u\n",
                count_lines("first field"), count_lines("first non-black pixel"));
        return 1;
    }
    if (!line_has_all(find_line("first field"), first_field_needles,
                      sizeof(first_field_needles) / sizeof(first_field_needles[0])))
        return 1;
    if (count_lines("refused field") != 0) {
        fprintf(stderr, "a supported field produced a refusal line\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

    system_dir = missing_bios;
    reset_logs();
    {
        struct retro_game_info game;
        memset(&game, 0, sizeof(game));
        game.path = input_cart;
        if (retro_load_game(&game)) {
            fprintf(stderr, "missing BIOS was accepted\n");
            return 1;
        }
    }
    if (count_lines("missing or wrong-size BIOS") != 1 ||
        !line_has_all(find_line("missing or wrong-size BIOS"),
                      (const char *const[]){"system directory"}, 1)) {
        fprintf(stderr, "missing-BIOS message was not the fixed, path-free message\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

    system_dir = argv[1];
    reset_logs();
    {
        struct retro_game_info game;
        memset(&game, 0, sizeof(game));
        game.path = argv[2];
        if (retro_load_game(&game)) {
            fprintf(stderr, "wrong-size cartridge was accepted\n");
            return 1;
        }
    }
    if (count_lines("cartridge refused (5)") != 1 ||
        !line_has_all(find_line("cartridge refused (5)"),
                      (const char *const[]){"8192, 16384, 24576 or 32768 bytes"}, 1)) {
        fprintf(stderr, "wrong-size cartridge message was not the fixed, path-free message\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

    retro_deinit();
    puts("adapter diagnostics: passed");
    return 0;
}

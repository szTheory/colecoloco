/*
 * Headless libretro adapter diagnostics test. It captures adapter log lines and
 * proves the query-driven refusal diagnostic, the first-field/first-non-black
 * lines and the absence of paths, byte dumps and protected content. It also
 * proves pixels: a guest program draws one Text and one Multicolor scene, and
 * the frame the adapter hands to the video callback is compared with the
 * colors the TMS9918A data manual gives for those scenes. The expected colors
 * are written out below from the manual's rules, never from the core's drawing
 * code; only the palette is taken from the core, so the test fails if drawing
 * is wrong and passes if only the nominal colors change. A scene whose every
 * pixel is palette index 1 (black) must log no first-non-black-pixel line.
 * Manual: https://www.bitsavers.org/components/ti/TMS9900/TMS9918A_TMS9928A_TMS9929A_Video_Display_Processors_Data_Manual_Nov82.pdf
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "colecoloco.h"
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

static uint16_t last_frame[FRAME_WIDTH * FRAME_HEIGHT];
static int frame_seen;

/* Keep the most recent full frame. A NULL frame is a duplicate request and
 * keeps the previous one. */
static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
    unsigned y;
    if (data == NULL || width != FRAME_WIDTH || height != FRAME_HEIGHT || pitch != FRAME_PITCH)
        return;
    for (y = 0; y < FRAME_HEIGHT; y++)
        memcpy(last_frame + (size_t)y * FRAME_WIDTH,
               (const uint8_t *)data + (size_t)y * pitch, FRAME_WIDTH * 2u);
    frame_seen = 1;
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

/* Palette: the core's nominal colors converted exactly as the adapter converts
 * them. Only colors come from the core; the expected pixel indices below do not. */
static uint16_t palette565[CV_PALETTE_ENTRY_COUNT];

static int load_palette(void) {
    uint8_t rgb[CV_PALETTE_RGB888_BYTES];
    int i;
    if (cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, rgb, sizeof(rgb)) != CV_STATUS_OK)
        return 0;
    for (i = 0; i < CV_PALETTE_ENTRY_COUNT; i++)
        palette565[i] = (uint16_t)(((uint16_t)(rgb[i * 3] & 0xF8u) << 8) |
                                   ((uint16_t)(rgb[i * 3 + 1] & 0xFCu) << 3) |
                                   ((uint16_t)rgb[i * 3 + 2] >> 3));
    return 1;
}

/* A guest program, assembled by hand. The VDP is at ports 0xA0 (data) and 0xA1
 * (control); a register write is the value byte and then 0x80 plus the register
 * number on the control port; a VRAM write address is the low byte and then
 * 0x40 plus the high six bits. */
struct program {
    uint8_t bytes[160];
    size_t size;
};

static void emit(struct program *p, uint8_t byte) {
    if (p->size < sizeof(p->bytes))
        p->bytes[p->size++] = byte;
}

static void emit_register(struct program *p, uint8_t reg, uint8_t value) {
    emit(p, 0x3E); emit(p, value);           /* LD A,value */
    emit(p, 0xD3); emit(p, 0xA1);            /* OUT (0xA1),A: the value byte */
    emit(p, 0x3E); emit(p, 0x80u | reg);     /* LD A,0x80 + register */
    emit(p, 0xD3); emit(p, 0xA1);            /* OUT (0xA1),A: the register select */
}

static void emit_write_address(struct program *p, uint16_t address) {
    emit(p, 0x3E); emit(p, (uint8_t)(address & 0xFFu));       /* LD A,low byte */
    emit(p, 0xD3); emit(p, 0xA1);                             /* OUT (0xA1),A */
    emit(p, 0x3E); emit(p, (uint8_t)(0x40u | (address >> 8))); /* LD A,0x40 + high */
    emit(p, 0xD3); emit(p, 0xA1);                             /* OUT (0xA1),A */
}

/* Write chunks * per_chunk zero bytes to the data port. A per_chunk of 0 is 256. */
static void emit_zero_fill(struct program *p, uint8_t chunks, uint8_t per_chunk) {
    emit(p, 0xAF);                           /* XOR A: A = 0 */
    emit(p, 0x0E); emit(p, chunks);          /* LD C,chunks */
    emit(p, 0x06); emit(p, per_chunk);       /* outer: LD B,per_chunk */
    emit(p, 0xD3); emit(p, 0xA0);            /* inner: OUT (0xA0),A */
    emit(p, 0x10); emit(p, 0xFC);            /* DJNZ inner (-4) */
    emit(p, 0x0D);                           /* DEC C */
    emit(p, 0x20); emit(p, 0xF7);            /* JR NZ,outer (-9) */
}

static void emit_data_byte(struct program *p, uint8_t value) {
    emit(p, 0x3E); emit(p, value);           /* LD A,value */
    emit(p, 0xD3); emit(p, 0xA0);            /* OUT (0xA0),A */
}

static const uint8_t multicolor_bands[8] = {0xF4, 0x4F, 0x68, 0, 0, 0, 0, 0};

enum scene { SCENE_TEXT, SCENE_MULTICOLOR, SCENE_BLACK };

static void build_scene(struct program *p, enum scene scene) {
    unsigned i;
    memset(p, 0, sizeof(*p));
    emit_register(p, 2, 0x00);               /* name table at VRAM 0 */
    emit_register(p, 3, 0x00);
    emit_register(p, 4, 0x01);               /* pattern table at VRAM 0x0800 */
    if (scene == SCENE_TEXT || scene == SCENE_BLACK) {
        /* Black: foreground and background both color 1 and an all-zero pattern,
         * so every presented pixel, border included, is palette index 1. */
        emit_register(p, 7, scene == SCENE_BLACK ? 0x11 : 0xF4); /* Text: fg 15, bg 4 */
        emit_register(p, 0, 0x00);           /* external video off */
        emit_register(p, 1, 0x50);           /* Text mode, display on */
        emit_write_address(p, 0x0000);
        emit_zero_fill(p, 4, 240);           /* 960 name cells, all pattern 0 */
        emit_write_address(p, 0x0800);
        emit_data_byte(p, scene == SCENE_BLACK ? 0x00 : 0xFC); /* row 0: six set pixels */
        for (i = 1; i < 8; i++)
            emit_data_byte(p, 0x00);         /* rows 1-7 clear */
    } else {
        emit_register(p, 7, 0x0E);           /* backdrop 14 */
        emit_register(p, 0, 0x00);           /* external video off */
        emit_register(p, 1, 0x48);           /* Multicolor mode, display on */
        emit_write_address(p, 0x0000);
        emit_zero_fill(p, 3, 0);             /* 768 name cells, all pattern 0 */
        emit_write_address(p, 0x0800);
        for (i = 0; i < 8; i++)
            emit_data_byte(p, multicolor_bands[i]);
    }
    emit(p, 0x76);                           /* HALT */
}

/* adapter-refused.bin boots through the validated header and enters at 0x8100,
 * which is cartridge offset 0x100. Keep the header and replace the guest
 * program with one of the scenes above. */
static int write_scene_cart(const char *source, const char *target, enum scene scene) {
    static uint8_t cart[32768];
    struct program program;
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
    if (size != sizeof(cart) || extra != EOF || cart[0] != 0x55 || cart[1] != 0xAA ||
        cart[0x0A] != 0x00 || cart[0x0B] != 0x81 || cart[0x100] != 0x3E ||
        cart[0x101] != 0x01) {
        fprintf(stderr, "the refused fixture does not have the expected bytes\n");
        return 0;
    }
    build_scene(&program, scene);
    if (program.size >= 0x100) {
        fprintf(stderr, "the scene program is too long\n");
        return 0;
    }
    memset(cart + 0x100, 0, 0x100);
    memcpy(cart + 0x100, program.bytes, program.size);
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

/* Expected color indices, from the TMS9918A data manual.
 * Text: 40 cells of 6 by 8 pixels (240 wide) between a 6 pixel left border and
 * a 10 pixel right border; the border shows the backdrop, R7 low (4). Pattern 0
 * has only row 0 set, so every cell's top row is foreground (R7 high, 15) across
 * x = 6..245 and every other row is background (4). */
static unsigned expected_text(unsigned x, unsigned y) {
    if (x < 6u || x >= 246u)
        return 4;
    return (y % 8u) == 0 ? 15 : 4;
}

/* Multicolor: 4 by 4 blocks. Pattern 0 supplies every cell; its byte (y / 4) % 8
 * colors the 4-line band, the high nibble the left four pixels of each 8-pixel
 * cell and the low nibble the right four. A zero nibble shows the backdrop (14). */
static unsigned expected_multicolor(unsigned x, unsigned y) {
    uint8_t byte = multicolor_bands[(y / 4u) % 8u];
    unsigned nibble = (x % 8u) < 4u ? (unsigned)(byte >> 4) : (unsigned)(byte & 0x0Fu);
    return nibble == 0 ? 14 : nibble;
}

static unsigned expected_black(unsigned x, unsigned y) {
    (void)x;
    (void)y;
    return 1;
}

static int check_pixels(enum scene scene, const char *name) {
    unsigned x;
    unsigned y;
    if (!frame_seen) {
        fprintf(stderr, "FAIL: %s scene produced no video frame\n", name);
        return 0;
    }
    for (y = 0; y < FRAME_HEIGHT; y++) {
        for (x = 0; x < FRAME_WIDTH; x++) {
            unsigned index = scene == SCENE_TEXT ? expected_text(x, y)
                           : scene == SCENE_BLACK ? expected_black(x, y)
                                                  : expected_multicolor(x, y);
            uint16_t actual = last_frame[(size_t)y * FRAME_WIDTH + x];
            if (actual != palette565[index]) {
                fprintf(stderr, "FAIL: %s pixel x=%u y=%u expected=%04X actual=%04X\n",
                        name, x, y, (unsigned)palette565[index], (unsigned)actual);
                return 0;
            }
        }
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
        enum scene scene;
        const char *mode;
        const char *name;
    } drawn_modes[] = {
        {SCENE_TEXT, "mode=Text", "Text"},
        {SCENE_MULTICOLOR, "mode=Multicolor", "Multicolor"}
    };
    size_t mode_index;

    if (argc != 2) {
        fprintf(stderr, "usage: %s <system-dir>\n", argv[0]);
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
    if (!load_palette()) {
        fprintf(stderr, "the core palette could not be read\n");
        return 1;
    }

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
        if (!write_scene_cart(refused_cart, mode_cart, drawn_modes[mode_index].scene))
            return 1;
        reset_logs();
        frame_seen = 0;
        /* The guest finishes drawing inside the first field (under 25000 of the
         * 59736 ticks); the third field is a stable frame of the finished scene. */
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
        if (!check_pixels(drawn_modes[mode_index].scene, drawn_modes[mode_index].name))
            return 1;
        if (count_lines("first non-black pixel") != 1) {
            fprintf(stderr,
                    "FAIL: expected one first-non-black line for the %s scene, got %u\n",
                    drawn_modes[mode_index].name, count_lines("first non-black pixel"));
            return 1;
        }
    }

    /* An all-black frame (every pixel palette index 1) is not a drawn pixel. */
    if (!write_scene_cart(refused_cart, mode_cart, SCENE_BLACK))
        return 1;
    reset_logs();
    frame_seen = 0;
    if (!load_and_run(mode_cart, 3))
        return 1;
    if (count_lines("first field") != 1) {
        fprintf(stderr, "expected one first-field line for the black scene, got %u\n",
                count_lines("first field"));
        return 1;
    }
    if (!check_pixels(SCENE_BLACK, "Black"))
        return 1;
    if (count_lines("first non-black pixel") != 0) {
        fprintf(stderr, "FAIL: an all-black frame logged a first non-black pixel line\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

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
        static const uint8_t oversized[32769];
        struct retro_game_info game;
        FILE *file = fopen(mode_cart, "wb");
        size_t written = file ? fwrite(oversized, 1, sizeof(oversized), file) : 0;
        bool accepted;

        if (file == NULL || fclose(file) != 0 || written != sizeof(oversized)) {
            fprintf(stderr, "the wrong-size cartridge could not be written\n");
            return 1;
        }
        memset(&game, 0, sizeof(game));
        game.path = mode_cart;
        accepted = retro_load_game(&game);
        remove(mode_cart);
        if (accepted) {
            fprintf(stderr, "wrong-size cartridge was accepted\n");
            return 1;
        }
    }
    if (count_lines("cartridge refused (6)") != 1 ||
        !line_has_all(find_line("cartridge refused (6)"),
                      (const char *const[]){"1 to 32768 bytes"}, 1)) {
        fprintf(stderr, "wrong-size cartridge message was not the fixed, path-free message\n");
        return 1;
    }
    if (!lines_are_redacted())
        return 1;

    retro_deinit();
    puts("adapter diagnostics: passed");
    return 0;
}

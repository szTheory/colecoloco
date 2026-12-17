/*
 * Headless libretro adapter MegaCart test. It proves size-selected loading,
 * refusals, bank switching, reset, replay after a state restore and cross-kind
 * state refusal with the project's original replacement firmware, fixtures and
 * synthetic images, without RetroArch, a window or an audio device.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "libretro.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define FRAME_PIXELS (256u * 192u)
#define AUDIO_MAX 13410u
#define RAM_SIZE 1024u
#define BANK_SIZE 16384u
#define IMAGE_CAPACITY 2097152u
#define STATE_SIZE_FLAT 143782u
#define STATE_SIZE_MEGACART 143787u
#define REPLAY_FIELDS 2u

struct field {
    uint16_t frame[FRAME_PIXELS];
    int16_t audio[AUDIO_MAX];
    size_t audio_count;
    uint8_t ram[RAM_SIZE];
};

static const char *system_dir;
static char synthetic_path[4096];
static char loaded_line[512];
static uint16_t last_frame[FRAME_PIXELS];
static int16_t last_audio[AUDIO_MAX];
static size_t last_audio_count;
static uint8_t image[IMAGE_CAPACITY];
static uint8_t flat_state[STATE_SIZE_FLAT];
static uint8_t mega_state[STATE_SIZE_MEGACART];
static struct field recorded[REPLAY_FIELDS];
static struct field current;

static void log_sink(enum retro_log_level level, const char *fmt, ...) {
    char line[sizeof(loaded_line)];
    va_list args;
    (void)level;
    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (strstr(line, "ColecoLoco: loaded ") != NULL)
        memcpy(loaded_line, line, sizeof(line));
}

static bool environment_cb(unsigned cmd, void *data) {
    switch (cmd) {
        case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
            *(const char **)data = system_dir;
            return true;
        case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
            return *(const enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
        case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
            ((struct retro_log_callback *)data)->log = log_sink;
            return true;
        default:
            return false;
    }
}

static void video_cb(const void *data, unsigned width, unsigned height, size_t pitch) {
    if (data && width == 256u && height == 192u && pitch == 512u)
        memcpy(last_frame, data, sizeof(last_frame));
}

static size_t audio_batch_cb(const int16_t *data, size_t frames) {
    size_t count = frames * 2u > AUDIO_MAX ? AUDIO_MAX : frames * 2u;
    if (data && count > 0)
        memcpy(last_audio, data, count * sizeof(int16_t));
    last_audio_count = count;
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

static int fail(const char *what) {
    printf("FAIL: %s\n", what);
    return 1;
}

static int fail_size(const char *what, size_t size, const char *route) {
    printf("FAIL: MegaCart %zu-byte image by %s %s\n", size, route, what);
    return 1;
}

static int fixture_path(char *path, size_t capacity, const char *name) {
    int written = snprintf(path, capacity, "%s/%s", system_dir, name);
    return written >= 0 && (size_t)written < capacity;
}

static bool load_path(const char *path) {
    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.path = path;
    loaded_line[0] = '\0';
    return retro_load_game(&game);
}

static bool load_data(size_t size) {
    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.data = image;
    game.size = size;
    loaded_line[0] = '\0';
    return retro_load_game(&game);
}

/* Writes the first size bytes of the image to a file, loads it by path and
 * removes it again. Returns -1 when the file cannot be written. */
static int load_file(size_t size) {
    FILE *file = fopen(synthetic_path, "wb");
    size_t written;
    bool loaded;

    if (!file)
        return -1;
    written = fwrite(image, 1, size, file);
    if (fclose(file) != 0 || written != size) {
        remove(synthetic_path);
        return -1;
    }
    loaded = load_path(synthetic_path);
    remove(synthetic_path);
    return loaded ? 1 : 0;
}

/* Bank i holds the byte i + 1. The last bank, fixed at $8000, holds the header
 * and a program that reads $C000 before any selection, selects bank banks - 2
 * once, then loops on that bank while changing the backdrop and the tone. */
static void build_image(size_t size) {
    static const uint8_t program[] = {
        0xF3,                                     /* DI */
        0x3E, 0xC0, 0xD3, 0xA1,                   /* VDP register 1: display on */
        0x3E, 0x81, 0xD3, 0xA1,
        0x3A, 0x00, 0xC0, 0x32, 0x82, 0x60,       /* ($6082) = ($C000) */
        0x3A, 0x00, 0xFF,                         /* select: LD A,($FFxx) */
        0x21, 0x90, 0x60, 0x34,                   /* loop: INC ($6090) */
        0x3A, 0x00, 0xC0, 0x32, 0x80, 0x60,       /* ($6080) = marker */
        0x86, 0xE6, 0x0F, 0xD3, 0xA1,             /* VDP register 7 */
        0x3E, 0x87, 0xD3, 0xA1,
        0x3A, 0x80, 0x60, 0x86, 0xE6, 0x0F, 0xF6, 0x80, 0xD3, 0xFF, /* tone low */
        0x3A, 0x80, 0x60, 0x86, 0xE6, 0x3F, 0xD3, 0xFF,             /* tone high */
        0x7E, 0xE6, 0x07, 0xF6, 0x90, 0xD3, 0xFF,                   /* volume */
        0xC3, 0x22, 0x80                          /* JP loop */
    };
    const size_t banks = size / BANK_SIZE;
    uint8_t *fixed;
    size_t i;

    for (i = 0; i < size; i++)
        image[i] = (uint8_t)(i / BANK_SIZE + 1u);
    if (banks < 4u || size % BANK_SIZE != 0)
        return; /* Refusal images need no program. */
    fixed = image + (banks - 1u) * BANK_SIZE;
    fixed[0] = 0x55;
    fixed[1] = 0xAA;
    fixed[2] = 0xC3;
    fixed[3] = 0x10;
    fixed[4] = 0x80;
    fixed[0x0A] = 0x10;
    fixed[0x0B] = 0x80;
    memcpy(fixed + 0x10, program, sizeof(program));
    fixed[0x10 + 16] = (uint8_t)(0xC0u + banks - 2u);
}

static uint8_t *system_ram(void) {
    return retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
}

/* The program saw bank 0 before selecting, and bank banks - 2 afterwards. */
static int banks_read(size_t size) {
    const uint8_t *ram = system_ram();
    return ram && ram[0x82] == 1u && ram[0x80] == (uint8_t)(size / BANK_SIZE - 1u);
}

static void run_fields(unsigned fields) {
    unsigned i;
    for (i = 0; i < fields; i++)
        retro_run();
}

static int capture(struct field *field) {
    const uint8_t *ram;
    last_audio_count = 0;
    memset(last_frame, 0, sizeof(last_frame));
    retro_run();
    ram = system_ram();
    if (!ram)
        return 0;
    memcpy(field->frame, last_frame, sizeof(last_frame));
    memcpy(field->audio, last_audio, last_audio_count * sizeof(int16_t));
    field->audio_count = last_audio_count;
    memcpy(field->ram, ram, RAM_SIZE);
    return 1;
}

static int same_field(const struct field *left, const struct field *right) {
    return left->audio_count == right->audio_count &&
           memcmp(left->frame, right->frame, sizeof(left->frame)) == 0 &&
           memcmp(left->audio, right->audio,
                  left->audio_count * sizeof(int16_t)) == 0 &&
           memcmp(left->ram, right->ram, sizeof(left->ram)) == 0;
}

static int check_fixture(void) {
    static const uint8_t expected[14] = {
        0xa0, 0xa1, 0xa1, 0xa2, 0xa2, 0xa1, 0xa0,
        0xa0, 0x55, 0xb3, 0xc3, 0xb2, 0xb1, 0xb3
    };
    char path[4096];
    const uint8_t *ram;

    if (!fixture_path(path, sizeof(path), "cartridge-megacart-64k.bin") || !load_path(path))
        return fail("MegaCart 64 KiB image was not loaded");
    retro_run();
    ram = system_ram();
    if (!ram || ram[0xFF] != 0xA5 || memcmp(ram + 0x80, expected, sizeof(expected)) != 0)
        return fail("MegaCart 64 KiB bank reads are wrong");
    if (retro_serialize_size() != STATE_SIZE_MEGACART)
        return fail("MegaCart 64 KiB state size is wrong");
    retro_unload_game();
    return 0;
}

static int check_sizes(void) {
    static const size_t sizes[] = {65536, 131072, 262144, 524288, 1048576};
    size_t i;
    int route;

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        for (route = 0; route < 2; route++) {
            const char *name = route ? "path" : "data";
            int loaded;
            build_image(sizes[i]);
            loaded = route ? load_file(sizes[i]) : load_data(sizes[i]);
            if (loaded != 1)
                return fail_size("was not loaded", sizes[i], name);
            if (strstr(loaded_line, "MegaCart cartridge") == NULL)
                return fail_size("was not logged as MegaCart", sizes[i], name);
            run_fields(1);
            if (!banks_read(sizes[i]))
                return fail_size("read the wrong banks", sizes[i], name);
            if (retro_serialize_size() != STATE_SIZE_MEGACART)
                return fail_size("has the wrong state size", sizes[i], name);
            retro_unload_game();
        }
    }
    return 0;
}

static int check_refusals(void) {
    static const size_t sizes[] = {32769, 40960, 65535, 65537, 98304, 1048577, 2097152};
    size_t i;
    int route;

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        for (route = 0; route < 2; route++) {
            const char *name = route ? "path" : "data";
            int loaded;
            build_image(65536);
            if (!load_data(65536) || retro_serialize_size() != STATE_SIZE_MEGACART)
                return fail_size("had no loaded game to replace", sizes[i], name);
            build_image(sizes[i]);
            loaded = route ? load_file(sizes[i]) : load_data(sizes[i]);
            if (loaded != 0)
                return fail_size("was not refused", sizes[i], name);
            if (retro_serialize_size() != 0)
                return fail_size("left a state size after refusal", sizes[i], name);
        }
    }
    return 0;
}

static int check_reset(void) {
    uint8_t *ram;

    build_image(65536);
    if (!load_data(65536))
        return fail("MegaCart reset image was not loaded");
    run_fields(1);
    if (!banks_read(65536))
        return fail("MegaCart reset case read the wrong banks before reset");
    ram = system_ram();
    ram[0x80] = 0;
    ram[0x82] = 0;
    retro_reset();
    run_fields(1);
    if (!banks_read(65536))
        return fail("MegaCart reset did not return to bank 0");
    retro_unload_game();
    return 0;
}

static int check_replay(size_t size) {
    unsigned i;
    size_t n;
    int audible = 0;

    build_image(size);
    if (!load_data(size))
        return fail_size("was not loaded", size, "data for replay");
    run_fields(3);
    if (!system_ram() || system_ram()[0x80] != (uint8_t)(size / BANK_SIZE - 1u))
        return fail_size("is not in a non-zero bank", size, "data for replay");
    if (!retro_serialize(mega_state, sizeof(mega_state)))
        return fail_size("did not save", size, "data for replay");
    for (i = 0; i < REPLAY_FIELDS; i++) {
        if (!capture(&recorded[i]))
            return fail_size("has no RAM span", size, "data for replay");
        for (n = 0; n < recorded[i].audio_count; n++)
            audible |= recorded[i].audio[n] != 0;
    }
    if (memcmp(recorded[0].ram, recorded[1].ram, RAM_SIZE) == 0 || !audible)
        return fail_size("recorded an empty comparison", size, "data for replay");
    retro_unload_game();
    if (!load_data(size))
        return fail_size("was not reloaded", size, "data for replay");
    if (!retro_unserialize(mega_state, sizeof(mega_state)))
        return fail_size("refused its own state", size, "data for replay");
    for (i = 0; i < REPLAY_FIELDS; i++) {
        if (!capture(&current) || !same_field(&current, &recorded[i]))
            return fail_size("diverged after restore", size, "data for replay");
    }
    retro_unload_game();
    return 0;
}

/* In the loaded session, offering the other kind's state must change nothing. */
static int refuses_state(uint8_t *own, size_t own_size,
                         const uint8_t *other, size_t other_size) {
    if (!retro_serialize(own, own_size) || !capture(&recorded[0]) ||
        !retro_unserialize(own, own_size))
        return 0;
    if (retro_unserialize(other, other_size))
        return 0;
    return capture(&current) && same_field(&current, &recorded[0]);
}

static int check_cross_kind(void) {
    static uint8_t own_flat[STATE_SIZE_FLAT];
    static uint8_t own_mega[STATE_SIZE_MEGACART];
    char flat_path[4096];

    if (!fixture_path(flat_path, sizeof(flat_path), "gem-grid.bin"))
        return fail("flat fixture path is too long");
    build_image(65536);
    if (!load_path(flat_path))
        return fail("flat cross-kind cartridge was not loaded");
    run_fields(3);
    if (!retro_serialize(flat_state, sizeof(flat_state)))
        return fail("flat cross-kind state was not saved");
    if (!load_data(65536))
        return fail("MegaCart cross-kind image was not loaded");
    run_fields(3);
    if (!retro_serialize(mega_state, sizeof(mega_state)))
        return fail("MegaCart cross-kind state was not saved");

    if (!refuses_state(own_mega, sizeof(own_mega), flat_state, sizeof(flat_state)))
        return fail("MegaCart session did not cleanly refuse a flat state");
    if (!load_path(flat_path))
        return fail("flat cross-kind cartridge was not reloaded");
    run_fields(3);
    if (!refuses_state(own_flat, sizeof(own_flat), mega_state, sizeof(mega_state)))
        return fail("flat session did not cleanly refuse a MegaCart state");
    retro_unload_game();
    return 0;
}

static int check_flat(void) {
    static const char *const names[] = {
        "cartridge-8k.bin", "cartridge-16k.bin", "cartridge-24k.bin", "gem-grid.bin"
    };
    char path[4096];
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (!fixture_path(path, sizeof(path), names[i]) || !load_path(path) ||
            loaded_line[0] == '\0' || strstr(loaded_line, "MegaCart") != NULL ||
            retro_serialize_size() != STATE_SIZE_FLAT) {
            printf("FAIL: flat %s did not load as a flat cartridge\n", names[i]);
            return 1;
        }
        retro_unload_game();
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "usage: %s FIXTURE_DIR\n", argv[0]);
        return 2;
    }
    system_dir = argv[1];
    if (!fixture_path(synthetic_path, sizeof(synthetic_path), "megacart-synthetic.bin"))
        return 2;

    retro_set_environment(environment_cb);
    retro_set_video_refresh(video_cb);
    retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);
    retro_init();

    if (check_fixture() || check_sizes() || check_refusals() || check_reset() ||
        check_replay(65536) || check_replay(1048576) || check_cross_kind() ||
        check_flat())
        return 1;

    retro_deinit();
    puts("adapter megacart: passed");
    return 0;
}

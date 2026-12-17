/*
 * Headless libretro adapter test. It exercises the adapter's public libretro
 * surface with the project's original replacement firmware and Gem Grid
 * fixture, without RetroArch, a window or an audio device.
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

#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define EXPECTED_FIELDS 4
#define EXPECTED_AUDIO_FRAMES 3204u
#define FRAME_WIDTH 256u
#define FRAME_HEIGHT 192u
#define FRAME_PITCH (FRAME_WIDTH * 2u)

static const char *system_dir;
static unsigned video_calls;
static unsigned audio_frames;
static uint16_t last_frame[FRAME_WIDTH * FRAME_HEIGHT];
static int have_frame;
static unsigned options_registered;
static unsigned descriptor_count;
static int joypad_state[16];
static int key_state[512];

/* A small guest that plays one loud tone: DI, tone period, full volume, loop. */
static const uint8_t audio_guest[] = {
    [0] = 0x55, [1] = 0xAA,
    [2] = 0xC3, [3] = 0x10, [4] = 0x80,
    [0x0A] = 0x10, [0x0B] = 0x80,
    [0x10] = 0xF3,
    0x3E, 0x8E, 0xD3, 0xFF,
    0x3E, 0x0F, 0xD3, 0xFF,
    0x3E, 0x90, 0xD3, 0xFF,
    0x18, 0xFE,
    [63] = 0x00,
};

#define CAPTURE_FRAMES 4096u
#define PARTIAL_FRAMES 100u

static int16_t captured[CAPTURE_FRAMES * 2u];
static size_t captured_frames;
static size_t accept_limit; /* most frames accepted per call */
static int stop_mode;       /* accept 100 once, then return stop_value */
static size_t stop_value;
static unsigned stop_calls;

#ifdef _WIN32
static unsigned path_refusals; /* logged refusals to convert a path */
#endif

static void log_sink(enum retro_log_level level, const char *fmt, ...) {
    (void)level;
#ifdef _WIN32
    char line[1024];
    va_list args;

    va_start(args, fmt);
    vsnprintf(line, sizeof(line), fmt, args);
    va_end(args);
    if (strstr(line, "path refused"))
        path_refusals++;
#else
    (void)fmt;
#endif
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
            const struct retro_core_option_v2_definition *definitions =
                options_v2 ? options_v2->definitions : NULL;
            options_registered = 0;
            if (definitions) {
                while (definitions[options_registered].key)
                    options_registered++;
            }
            return true;
        }
        case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS: {
            const struct retro_input_descriptor *descriptors =
                (const struct retro_input_descriptor *)data;
            descriptor_count = 0;
            if (descriptors) {
                while (descriptors[descriptor_count].description)
                    descriptor_count++;
            }
            return true;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE: {
            struct retro_variable *var = (struct retro_variable *)data;
            if (var)
                var->value = NULL;
            return false;
        }
        case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
            *(bool *)data = false;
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
    video_calls++;
}

static void audio_cb(int16_t left, int16_t right) {
    (void)left;
    (void)right;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames) {
    size_t accepted;

    if (stop_mode) {
        stop_calls++;
        if (stop_calls == 1u)
            return PARTIAL_FRAMES;
        if (stop_calls == 2u)
            return stop_value;
        fprintf(stderr, "FAIL: the adapter called the audio batch callback "
                        "again after it stopped accepting\n");
        exit(1);
    }
    accepted = frames < accept_limit ? frames : accept_limit;
    if (accepted > CAPTURE_FRAMES - captured_frames) {
        fprintf(stderr, "FAIL: the audio capture is full\n");
        exit(1);
    }
    memcpy(captured + captured_frames * 2u, data,
           accepted * 2u * sizeof(captured[0]));
    captured_frames += accepted;
    audio_frames += (unsigned)accepted;
    return accepted;
}

static void input_poll_cb(void) {}

static int16_t input_state_cb(unsigned port, unsigned device, unsigned index, unsigned id) {
    if (device == RETRO_DEVICE_JOYPAD && index == 0 && port < 2 && id < 16)
        return joypad_state[id] ? 1 : 0;
    if (device == RETRO_DEVICE_KEYBOARD && id < 512)
        return key_state[id] ? 1 : 0;
    return 0;
}

static int load_audio_guest(void) {
    struct retro_game_info game;

    memset(&game, 0, sizeof(game));
    game.data = audio_guest;
    game.size = sizeof(audio_guest);
    if (retro_load_game(&game))
        return 1;
    fprintf(stderr, "FAIL: the audio guest was not loaded\n");
    return 0;
}

static int capture_fields(size_t limit) {
    unsigned i;

    if (!load_audio_guest())
        return 0;
    captured_frames = 0;
    accept_limit = limit;
    for (i = 0; i < EXPECTED_FIELDS; i++)
        retro_run();
    retro_unload_game();
    return 1;
}

/* Every sample must arrive when the frontend accepts a batch only in part, and
 * the adapter must stop calling when nothing more is accepted. */
static int check_partial_audio(void) {
    static int16_t full[CAPTURE_FRAMES * 2u];
    const size_t stop_values[] = {0, SIZE_MAX};
    size_t i;

    if (!capture_fields(SIZE_MAX))
        return 0;
    if (captured_frames != EXPECTED_AUDIO_FRAMES) {
        fprintf(stderr, "FAIL: the audio guest gave %zu frames\n", captured_frames);
        return 0;
    }
    for (i = 0; i < captured_frames * 2u && captured[i] == 0; i++)
        ;
    if (i == captured_frames * 2u) {
        fprintf(stderr, "FAIL: the audio guest is silent\n");
        return 0;
    }
    memcpy(full, captured, sizeof(full));
    if (!capture_fields(PARTIAL_FRAMES))
        return 0;
    if (captured_frames != EXPECTED_AUDIO_FRAMES ||
        memcmp(full, captured, captured_frames * 2u * sizeof(full[0])) != 0) {
        fprintf(stderr, "FAIL: partial audio batches lost samples\n");
        return 0;
    }
    stop_mode = 1;
    for (i = 0; i < sizeof(stop_values) / sizeof(stop_values[0]); i++) {
        if (!load_audio_guest())
            return 0;
        stop_value = stop_values[i];
        stop_calls = 0;
        retro_run();
        retro_unload_game();
        if (stop_calls != 2u) {
            fprintf(stderr, "FAIL: expected 2 audio batch calls, got %u\n", stop_calls);
            return 0;
        }
    }
    stop_mode = 0;
    return 1;
}

/* A non-ASCII directory and file name, as the UTF-8 a frontend passes and as the
 * wide form Windows stores. An open in the ANSI code page misses them only when
 * that code page is not UTF-8, so the Windows test requires that. */
#define UNICODE_DIR "non-ascii-\xc3\xa9-\xe3\x82\xb2"
#define UNICODE_CART "cartouche-\xc3\xa9-\xe3\x82\xb2.bin"

#ifdef _WIN32
#define WIDE_DIR L"non-ascii-\u00e9-\u30b2"
#define WIDE_CART L"cartouche-\u00e9-\u30b2.bin"
#endif

/* Copies a small file. The target is opened by the host's native call, never by
 * the code under test. */
static int copy_to(const char *source, FILE *target) {
    static uint8_t bytes[65536];
    FILE *file = fopen(source, "rb");
    size_t size = file ? fread(bytes, 1, sizeof(bytes), file) : 0;
    int ok = size > 0 && target && fwrite(bytes, 1, size, target) == size;

    if (file)
        fclose(file);
    if (target && fclose(target) != 0)
        ok = 0;
    return ok;
}

#ifdef _WIN32
/* The path must be refused by the conversion itself, not merely fail to open. */
static int refused(const char *path, const char *what) {
    struct retro_game_info game;
    unsigned before = path_refusals;
    int loaded;

    memset(&game, 0, sizeof(game));
    game.path = path;
    loaded = retro_load_game(&game);
    retro_unload_game();
    if (!loaded && path_refusals == before + 1u)
        return 1;
    fprintf(stderr, "FAIL: %s was not refused\n", what);
    return 0;
}

/* A path that is not UTF-8, or too long, must be refused. Both files that a
 * wrong conversion of the bad bytes could open exist: the one an ANSI open would
 * find, and the one a lenient UTF-8 conversion (U+FFFD) would find. */
static int check_refused_paths(const char *fixtures, const char *cartridge) {
    static wchar_t base[2048], replaced[4096];
    static char ansi[4096], longer[8192];
    size_t length, i;
    int ok = 0;

    if (!MultiByteToWideChar(CP_ACP, 0, fixtures, -1, base, 2048))
        return 0;
    swprintf(replaced, 4096, L"%ls/bad-\ufffd.bin", base);
    snprintf(ansi, sizeof(ansi), "%s/bad-\xe9.bin", fixtures);
    if (!copy_to(cartridge, fopen(ansi, "wb")) ||
        !copy_to(cartridge, _wfopen(replaced, L"wb"))) {
        fprintf(stderr, "FAIL: the invalid-path files could not be written\n");
    } else {
        ok = refused(ansi, "a path that is not UTF-8");
        /* Over 4096 characters: the fixture directory, then "./" repeated. */
        length = (size_t)snprintf(longer, sizeof(longer), "%s/", fixtures);
        for (i = 0; i < 2100u && length + 2u < sizeof(longer); i++, length += 2u)
            memcpy(longer + length, "./", 2u);
        snprintf(longer + length, sizeof(longer) - length, "gem-grid.bin");
        ok = refused(longer, "an over-long path") && ok;
    }
    (void)remove(ansi);
    (void)_wremove(replaced);
    return ok;
}
#endif

/* The BIOS and the cartridge must load from non-ASCII paths. */
static int check_unicode_paths(const char *fixtures, const char *cartridge) {
    static char directory[4096], cart[4096];
    char source[4096];
    const char *saved = system_dir;
    struct retro_game_info game;
    int copied, loaded = 0;
#ifdef _WIN32
    static wchar_t base[2048], wide_dir[4096], wide_bios[4096], wide_cart[4096];

    if (GetACP() == CP_UTF8) {
        fprintf(stderr, "FAIL: the ANSI code page is UTF-8, so the path test "
                        "cannot detect an ANSI open\n");
        return 0;
    }
    if (!MultiByteToWideChar(CP_ACP, 0, fixtures, -1, base, 2048))
        return 0;
    swprintf(wide_dir, 4096, L"%ls/%ls", base, WIDE_DIR);
    swprintf(wide_bios, 4096, L"%ls/colecovision.rom", wide_dir);
    swprintf(wide_cart, 4096, L"%ls/%ls", wide_dir, WIDE_CART);
#else
    static char bios[4096];
#endif

    if (snprintf(directory, sizeof(directory), "%s/" UNICODE_DIR, fixtures) >=
            (int)sizeof(directory) ||
        snprintf(cart, sizeof(cart), "%s/" UNICODE_CART, directory) >= (int)sizeof(cart))
        return 0;
    snprintf(source, sizeof(source), "%s/firmware.bin", fixtures);
#ifdef _WIN32
    (void)_wmkdir(wide_dir);
    copied = copy_to(source, _wfopen(wide_bios, L"wb")) &&
             copy_to(cartridge, _wfopen(wide_cart, L"wb"));
#else
    snprintf(bios, sizeof(bios), "%s/colecovision.rom", directory);
    (void)mkdir(directory, 0700);
    copied = copy_to(source, fopen(bios, "wb")) &&
             copy_to(cartridge, fopen(cart, "wb"));
#endif
    if (copied) {
        system_dir = directory;
        memset(&game, 0, sizeof(game));
        game.path = cart;
        loaded = retro_load_game(&game);
        retro_unload_game();
        system_dir = saved;
    }
#ifdef _WIN32
    (void)_wremove(wide_bios);
    (void)_wremove(wide_cart);
    (void)_wrmdir(wide_dir);
#else
    (void)remove(bios);
    (void)remove(cart);
    (void)rmdir(directory);
#endif
    if (!copied)
        fprintf(stderr, "FAIL: the non-ASCII files could not be written\n");
    else if (!loaded)
        fprintf(stderr, "FAIL: non-ASCII BIOS and cartridge paths did not load\n");
    return copied && loaded;
}

int main(int argc, char **argv) {
    struct retro_system_info system_info;
    struct retro_system_av_info av_info;
    struct retro_game_info game;
    int nonzero = 0;
    unsigned i;

    if (argc != 3) {
        fprintf(stderr, "usage: %s <system-dir> <cartridge>\n", argv[0]);
        return 2;
    }
    system_dir = argv[1];
    accept_limit = SIZE_MAX;

    retro_set_environment(environment_cb);
    retro_set_video_refresh(video_cb);
    retro_set_audio_sample(audio_cb);
    retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);
    retro_init();

    retro_get_system_info(&system_info);
    retro_get_system_av_info(&av_info);
    printf("library=%s version=%s fps=%.6f sample_rate=%.0f\n",
           system_info.library_name, system_info.library_version,
           av_info.timing.fps, av_info.timing.sample_rate);

    memset(&game, 0, sizeof(game));
    game.path = argv[2];
    if (!retro_load_game(&game)) {
        fprintf(stderr, "retro_load_game failed\n");
        retro_deinit();
        return 1;
    }
    for (i = 0; i < EXPECTED_FIELDS; i++)
        retro_run();
    retro_unload_game();
    retro_deinit();

    for (i = 0; i < FRAME_WIDTH * FRAME_HEIGHT; i++) {
        if (last_frame[i] != 0) {
            nonzero = 1;
            break;
        }
    }
    printf("video_calls=%u audio_frames=%u have_frame=%d nonzero_pixel=%d "
           "options=%u descriptors=%u\n",
           video_calls, audio_frames, have_frame, nonzero,
           options_registered, descriptor_count);

    if (video_calls != EXPECTED_FIELDS) {
        fprintf(stderr, "expected %u video callbacks, got %u\n", EXPECTED_FIELDS, video_calls);
        return 1;
    }
    if (audio_frames != EXPECTED_AUDIO_FRAMES) {
        fprintf(stderr, "expected %u audio frames, got %u\n",
                EXPECTED_AUDIO_FRAMES, audio_frames);
        return 1;
    }
    if (!have_frame || !nonzero) {
        fprintf(stderr, "no non-black frame was presented\n");
        return 1;
    }
    retro_init();
    nonzero = check_partial_audio() && check_unicode_paths(argv[1], argv[2]);
#ifdef _WIN32
    nonzero = nonzero && check_refused_paths(argv[1], argv[2]);
#endif
    retro_deinit();
    if (!nonzero)
        return 1;
    puts("libretro adapter smoke: passed");
    return 0;
}

/*
 * Headless libretro adapter test. It exercises the adapter's public libretro
 * surface with the project's original replacement firmware and Gem Grid
 * fixture, without RetroArch, a window or an audio device.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "libretro.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    (void)data;
    audio_frames += (unsigned)frames;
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
    printf("video_calls=%u audio_frames=%u have_frame=%d nonzero_pixel=%d\n",
           video_calls, audio_frames, have_frame, nonzero);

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
    puts("libretro adapter smoke: passed");
    return 0;
}

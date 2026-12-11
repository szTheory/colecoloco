/*
 * Headless libretro adapter save-state test. It proves the serialize,
 * unserialize, rewind, memory-ID and cheat-refusal surface with the project's
 * original replacement firmware and fixtures, without RetroArch, a window or an
 * audio device. Every callback is measured with allocation instrumentation.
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

/* The build redirects allocation symbols into these counters. Restore the real
 * names here so the wrappers can call the C library. */
#undef malloc
#undef free
#undef calloc
#undef realloc

extern void *malloc(size_t size);
extern void free(void *pointer);
extern void *calloc(size_t count, size_t size);
extern void *realloc(void *pointer, size_t size);

static unsigned allocation_count;

void *adapter_test_malloc(size_t size) {
    allocation_count++;
    return malloc(size);
}

void adapter_test_free(void *pointer) {
    allocation_count++;
    free(pointer);
}

void *adapter_test_calloc(size_t count, size_t size) {
    allocation_count++;
    return calloc(count, size);
}

void *adapter_test_realloc(void *pointer, size_t size) {
    allocation_count++;
    return realloc(pointer, size);
}

#define FRAME_WIDTH 256u
#define FRAME_HEIGHT 192u
#define FRAME_PITCH (FRAME_WIDTH * 2u)
#define FRAME_PIXELS (FRAME_WIDTH * FRAME_HEIGHT)
#define AUDIO_MAX 13410u
#define STATE_CAPACITY 262144u
#define REWIND_FIELDS 2u
#define REWIND_CYCLES 3u
#define MAX_LOG_LINES 32
#define MAX_LOG_LINE 512

static const char *system_dir;
static uint16_t last_frame[FRAME_PIXELS];
static int16_t last_audio[AUDIO_MAX];
static size_t last_audio_count;
static uint16_t baseline_frames[REWIND_FIELDS][FRAME_PIXELS];
static int16_t baseline_audio[REWIND_FIELDS][AUDIO_MAX];
static size_t baseline_audio_counts[REWIND_FIELDS];
static char log_lines[MAX_LOG_LINES][MAX_LOG_LINE];
static unsigned log_count;
static uint8_t state_buffer[STATE_CAPACITY];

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
    if (!data || width != FRAME_WIDTH || height != FRAME_HEIGHT || pitch != FRAME_PITCH)
        return;
    memcpy(last_frame, data, sizeof(last_frame));
}

static void audio_cb(int16_t left, int16_t right) {
    (void)left;
    (void)right;
}

static size_t audio_batch_cb(const int16_t *data, size_t frames) {
    size_t count = frames > AUDIO_MAX ? AUDIO_MAX : frames;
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

static void run_fields(unsigned fields) {
    unsigned i;
    for (i = 0; i < fields; i++)
        retro_run();
}

static int load_game(const char *path) {
    struct retro_game_info game;
    memset(&game, 0, sizeof(game));
    game.path = path;
    return retro_load_game(&game);
}

static int frames_equal(const uint16_t *left, const uint16_t *right) {
    return memcmp(left, right, sizeof(last_frame)) == 0;
}

static int audio_equal(size_t left_count, const int16_t *left,
                       size_t right_count, const int16_t *right) {
    if (left_count != right_count)
        return 0;
    if (left_count == 0)
        return 1;
    return memcmp(left, right, left_count * sizeof(int16_t)) == 0;
}

static int check_allocation_free(const char *name, int (*call)(void)) {
    int result;
    allocation_count = 0;
    result = call();
    if (allocation_count != 0) {
        fprintf(stderr, "%s allocated %u times\n", name, allocation_count);
        return 0;
    }
    return result;
}

static size_t exact_state_size;

static int call_serialize_size(void) {
    return retro_serialize_size() == exact_state_size;
}

static int call_serialize(void) {
    return retro_serialize(state_buffer, exact_state_size);
}

static int call_unserialize(void) {
    return retro_unserialize(state_buffer, exact_state_size);
}

int main(int argc, char **argv) {
    const char *cartridge_a;
    const char *cartridge_b;
    size_t size;
    unsigned i;
    unsigned cycle;
    void *memory;
    size_t memory_size;

    if (argc != 4) {
        fprintf(stderr, "usage: %s <system-dir> <cartridge-a> <cartridge-b>\n", argv[0]);
        return 2;
    }
    system_dir = argv[1];
    cartridge_a = argv[2];
    cartridge_b = argv[3];

    retro_set_environment(environment_cb);
    retro_set_video_refresh(video_cb);
    retro_set_audio_sample(audio_cb);
    retro_set_audio_sample_batch(audio_batch_cb);
    retro_set_input_poll(input_poll_cb);
    retro_set_input_state(input_state_cb);
    retro_init();

    /* A non-NULL data pointer with zero size and no path is invalid and must be
     * refused before any file read (previously it fell through to fopen(NULL)). */
    {
        struct retro_game_info invalid;
        memset(&invalid, 0, sizeof(invalid));
        invalid.data = (const void *)"x";
        invalid.size = 0;
        invalid.path = NULL;
        if (retro_load_game(&invalid)) {
            fprintf(stderr, "retro_load_game accepted zero-size data with no path\n");
            return 1;
        }
    }

    if (retro_serialize_size() != 0) {
        fprintf(stderr, "serialize size is nonzero before a machine is loaded\n");
        return 1;
    }

    if (!load_game(cartridge_a)) {
        fprintf(stderr, "retro_load_game failed for %s\n", cartridge_a);
        return 1;
    }
    size = retro_serialize_size();
    if (size == 0 || size > sizeof(state_buffer)) {
        fprintf(stderr, "serialize size is invalid after load: %zu\n", size);
        return 1;
    }
    exact_state_size = size;
    run_fields(2);
    if (retro_serialize_size() != size) {
        fprintf(stderr, "serialize size changed across retro_run\n");
        return 1;
    }
    retro_reset();
    if (retro_serialize_size() != size) {
        fprintf(stderr, "serialize size changed across retro_reset\n");
        return 1;
    }

    /* Settle, then save a known state and capture the next two fields. */
    run_fields(3);
    if (!retro_serialize(state_buffer, size)) {
        fprintf(stderr, "exact-buffer serialize failed\n");
        return 1;
    }
    for (i = 0; i < REWIND_FIELDS; i++) {
        run_fields(1);
        memcpy(baseline_frames[i], last_frame, sizeof(last_frame));
        baseline_audio_counts[i] = last_audio_count;
        memcpy(baseline_audio[i], last_audio, last_audio_count * sizeof(int16_t));
    }

    for (cycle = 0; cycle < REWIND_CYCLES; cycle++) {
        if (!retro_unserialize(state_buffer, size)) {
            fprintf(stderr, "unserialize failed on rewind cycle %u\n", cycle);
            return 1;
        }
        for (i = 0; i < REWIND_FIELDS; i++) {
            run_fields(1);
            if (!frames_equal(last_frame, baseline_frames[i])) {
                fprintf(stderr, "frame diverged on cycle %u field %u\n", cycle, i);
                return 1;
            }
            if (!audio_equal(last_audio_count, last_audio,
                             baseline_audio_counts[i], baseline_audio[i])) {
                fprintf(stderr, "audio diverged on cycle %u field %u\n", cycle, i);
                return 1;
            }
        }
    }

    /* Refusals must not consume or mutate the saved state. */
    if (!retro_unserialize(state_buffer, size)) {
        fprintf(stderr, "reload before refusal checks failed\n");
        return 1;
    }
    if (retro_serialize(NULL, size)) {
        fprintf(stderr, "serialize accepted a NULL buffer\n");
        return 1;
    }
    if (retro_serialize(state_buffer, size - 1)) {
        fprintf(stderr, "serialize accepted a short buffer\n");
        return 1;
    }
    if (retro_unserialize(NULL, size)) {
        fprintf(stderr, "unserialize accepted a NULL buffer\n");
        return 1;
    }
    if (retro_unserialize(state_buffer, size - 1)) {
        fprintf(stderr, "unserialize accepted a short buffer\n");
        return 1;
    }
    if (retro_unserialize(state_buffer, size + 1)) {
        fprintf(stderr, "unserialize accepted a long buffer\n");
        return 1;
    }
    run_fields(1);
    if (!frames_equal(last_frame, baseline_frames[0])) {
        fprintf(stderr, "a refused unserialize changed the next field\n");
        return 1;
    }

    /* Reset preserves identity, so a pre-reset state loads after reset. */
    if (!retro_unserialize(state_buffer, size)) {
        fprintf(stderr, "reload before reset-state check failed\n");
        return 1;
    }
    retro_reset();
    if (!retro_unserialize(state_buffer, size)) {
        fprintf(stderr, "a pre-reset state was refused after reset\n");
        return 1;
    }
    run_fields(1);
    if (!frames_equal(last_frame, baseline_frames[0])) {
        fprintf(stderr, "reset-state load diverged from the saved future\n");
        return 1;
    }

    /* Only RETRO_MEMORY_SYSTEM_RAM is exposed. */
    memory = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
    memory_size = retro_get_memory_size(RETRO_MEMORY_SYSTEM_RAM);
    if (!memory || memory_size != 1024) {
        fprintf(stderr, "SYSTEM_RAM memory is not the 1 KiB span\n");
        return 1;
    }
    if (retro_get_memory_data(RETRO_MEMORY_SAVE_RAM) != NULL ||
        retro_get_memory_size(RETRO_MEMORY_SAVE_RAM) != 0 ||
        retro_get_memory_data(RETRO_MEMORY_RTC) != NULL ||
        retro_get_memory_size(RETRO_MEMORY_RTC) != 0 ||
        retro_get_memory_data(RETRO_MEMORY_VIDEO_RAM) != NULL ||
        retro_get_memory_size(RETRO_MEMORY_VIDEO_RAM) != 0 ||
        retro_get_memory_data(RETRO_MEMORY_ROM) != NULL ||
        retro_get_memory_size(RETRO_MEMORY_ROM) != 0) {
        fprintf(stderr, "a non-system memory region was exposed\n");
        return 1;
    }

    /* A span write is captured by the next state save. */
    ((uint8_t *)memory)[0x123] = UINT8_C(0x77);
    if (!retro_serialize(state_buffer, size)) {
        fprintf(stderr, "serialize after a span write failed\n");
        return 1;
    }
    retro_unload_game();
    if (!load_game(cartridge_a)) {
        fprintf(stderr, "reload of %s failed\n", cartridge_a);
        return 1;
    }
    if (!retro_unserialize(state_buffer, size)) {
        fprintf(stderr, "same-content state was refused after reload\n");
        return 1;
    }
    memory = retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM);
    if (!memory || ((uint8_t *)memory)[0x123] != UINT8_C(0x77)) {
        fprintf(stderr, "a state did not capture the span write\n");
        return 1;
    }

    /* No callback allocates. */
    if (!check_allocation_free("retro_serialize_size", call_serialize_size) ||
        !check_allocation_free("retro_serialize", call_serialize) ||
        !check_allocation_free("retro_unserialize", call_unserialize)) {
        return 1;
    }

    /* The cheat refusal is loud, once, reset-cleared and free of the code. */
    reset_logs();
    retro_cheat_set(0, true, "A1B2C3");
    if (count_lines("cheat") != 1) {
        fprintf(stderr, "expected one cheat refusal, got %u\n", count_lines("cheat"));
        return 1;
    }
    {
        const char *line = find_line("cheat");
        static const char *const needles[] = {
            "handler = 1", "0x0000", "0x03FF", "cheat engine"
        };
        size_t n;
        for (n = 0; n < sizeof(needles) / sizeof(needles[0]); n++) {
            if (line == NULL || strstr(line, needles[n]) == NULL) {
                fprintf(stderr, "cheat refusal is missing %s\n", needles[n]);
                return 1;
            }
        }
        for (n = 0; n < log_count; n++) {
            if (strstr(log_lines[n], "A1B2C3") != NULL) {
                fprintf(stderr, "cheat refusal logged the code string\n");
                return 1;
            }
        }
    }
    retro_cheat_set(1, true, "D4E5F6");
    if (count_lines("cheat") != 1) {
        fprintf(stderr, "the cheat refusal was not once-only\n");
        return 1;
    }
    retro_cheat_reset();
    retro_cheat_set(2, false, "123456");
    if (count_lines("cheat") != 2) {
        fprintf(stderr, "cheat_reset did not clear the once flag\n");
        return 1;
    }

    /* A state saved before a different cartridge is refused after replacement. */
    if (!retro_serialize(state_buffer, size)) {
        fprintf(stderr, "serialize before replacement failed\n");
        return 1;
    }
    retro_unload_game();
    if (!load_game(cartridge_b)) {
        fprintf(stderr, "retro_load_game failed for %s\n", cartridge_b);
        return 1;
    }
    if (retro_unserialize(state_buffer, size)) {
        fprintf(stderr, "a state from a different cartridge was accepted\n");
        return 1;
    }

    retro_unload_game();
    retro_deinit();
    puts("libretro adapter state: passed");
    return 0;
}

#include <colecoloco.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    GAME_FIELD_TICKS = 59736,
    GAME_INITIAL_FIELDS = 4,
    GAME_EPOCH_TICKS = 119472,
    GAME_INITIAL_TICKS = GAME_FIELD_TICKS * GAME_INITIAL_FIELDS,
    GAME_CLOCK_HZ = 3579545,
    GAME_SAMPLE_RATE = 48000,
    GAME_STATE = 0x6100,
    GAME_PIXEL_BYTES = CV_VIDEO_PIXEL_BYTES,
    GAME_SCENARIO_COUNT = 21,
    GAME_REPLAY_SCENARIO_COUNT = GAME_SCENARIO_COUNT,
    GAME_MAX_SCENARIO_EPOCHS = 24,
    GAME_MAX_REPLAY_FRAMES = GAME_MAX_SCENARIO_EPOCHS + 2
};

#define GAME_MAX_REPLAY_TICKS \
    ((uint64_t)GAME_INITIAL_TICKS + \
     (uint64_t)GAME_EPOCH_TICKS * (GAME_MAX_SCENARIO_EPOCHS + 1u))
#define GAME_MAX_REPLAY_SAMPLES \
    ((size_t)(GAME_MAX_REPLAY_TICKS * (uint64_t)GAME_SAMPLE_RATE / GAME_CLOCK_HZ + 1u))

static const uint8_t TILE_ROWS[10][8] = {
    {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
    {0xFF, 0x81, 0xBD, 0xA5, 0xA5, 0xBD, 0x81, 0xFF},
    {0x7E, 0x42, 0x5A, 0x5A, 0x5A, 0x42, 0x7E, 0x00},
    {0x18, 0x3C, 0x7E, 0xFF, 0x7E, 0x3C, 0x18, 0x00},
    {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81},
    {0x3C, 0x42, 0x81, 0x81, 0x81, 0x42, 0x3C, 0x00},
    {0x3C, 0x7E, 0xFF, 0xFF, 0xFF, 0x7E, 0x3C, 0x00},
    {0x03, 0x06, 0x0C, 0x98, 0xF0, 0x60, 0x40, 0x00},
    {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81},
    {0x3C, 0x42, 0x99, 0xA5, 0xA5, 0x99, 0x42, 0x3C}
};

static const uint8_t PATTERN_IDS[10] = {0, 8, 16, 24, 32, 40, 41, 48, 49, 56};
static const uint8_t COLOR_BYTES[8] = {0x21, 0xF1, 0xA1, 0x61, 0x81, 0x51, 0xE1, 0xC1};

typedef struct game_state {
    uint8_t mode;
    uint8_t x;
    uint8_t y;
    uint8_t score;
    uint8_t gem_mask;
    uint8_t previous_directions;
    uint8_t previous_fire;
    uint8_t event;
    uint16_t poll_count;
} game_state;

typedef struct game_symbol {
    uint8_t directions;
    uint8_t fire_buttons;
    uint16_t keypad_keys;
} game_symbol;

typedef struct game_expected_end {
    uint8_t mode;
    uint8_t x;
    uint8_t y;
    uint8_t score;
    uint8_t gem_mask;
    uint8_t previous_directions;
    uint8_t previous_fire;
    uint8_t event;
} game_expected_end;

typedef struct game_scenario {
    const char *name;
    const char *script;
    size_t symbol_count;
    game_expected_end expected;
    uint32_t group_bit;
} game_scenario;

typedef struct game_totals {
    uint64_t guest_ticks;
    uint64_t sample_count;
    unsigned int scenarios;
    unsigned int epochs;
    unsigned int frames;
} game_totals;

typedef struct game_replay_capture {
    size_t sample_count;
    uint64_t tick_end;
    size_t frame_count;
    size_t block_count;
    size_t empty_blocks;
    int16_t *samples;
    uint8_t *frames;
    cv_video_frame_info frame_info[GAME_MAX_REPLAY_FRAMES];
    int16_t latest_samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
} game_replay_capture;

static void failure(const char *message) {
    fprintf(stderr, "game consumer failure: %s\n", message);
}

static int read_exact(const char *directory, const char *name, size_t expected,
                      uint8_t **out_bytes) {
    char path[4096];
    FILE *file;
    uint8_t *bytes;
    size_t count;
    int trailing;
    int read_error;
    int close_status;
    int path_size = snprintf(path, sizeof(path), "%s/%s", directory, name);
    *out_bytes = NULL;
    if (path_size < 0 || (size_t)path_size >= sizeof(path)) {
        failure("fixture path exceeds the fixed consumer bound");
        return 0;
    }
    file = fopen(path, "rb");
    if (file == NULL) {
        failure("could not open installed firmware or game image");
        return 0;
    }
    bytes = (uint8_t *)malloc(expected);
    if (bytes == NULL) {
        fclose(file);
        failure("could not allocate bounded fixture storage");
        return 0;
    }
    count = fread(bytes, 1, expected, file);
    trailing = fgetc(file);
    read_error = ferror(file);
    close_status = fclose(file);
    if (count != expected || trailing != EOF || read_error != 0 || close_status != 0) {
        free(bytes);
        failure("installed fixture does not have its exact admitted extent");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int peek_byte(const cv_machine *machine, uint16_t address, uint8_t *value) {
    if (cv_machine_peek_ram(machine, address, value) != CV_STATUS_OK) {
        failure("public RAM observation failed");
        return 0;
    }
    return 1;
}

static int check_audio_block(cv_machine *machine, uint64_t begin, uint64_t ticks,
                             int late_gain) {
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info info;
    const uint64_t end = begin + ticks;
    const uint64_t first = begin * GAME_SAMPLE_RATE / GAME_CLOCK_HZ;
    const uint64_t count = end * GAME_SAMPLE_RATE / GAME_CLOCK_HZ - first;
    cv_status status;
    memset(samples, 0x35, sizeof(samples));
    memset(&info, 0xA5, sizeof(info));
    status = cv_machine_copy_audio_block(machine, samples,
                                         CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info);
    if (status != CV_STATUS_OK || count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        info.sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
        info.format != CV_AUDIO_FORMAT_S16_MONO || info.sample_count != count ||
        info.reserved != 0 || info.first_sample_index != first ||
        info.guest_tick_begin != begin || info.guest_tick_end != end) {
        fprintf(stderr, "game audio block mismatch at guest interval [%llu,%llu]\n",
                (unsigned long long)begin, (unsigned long long)end);
        return 0;
    }
    if (late_gain >= 0) {
        size_t index;
        const size_t window = info.sample_count < 256u ? info.sample_count : 256u;
        for (index = info.sample_count - window; index < info.sample_count; ++index) {
            const uint64_t sample_number = info.first_sample_index + (uint64_t)index + 1u;
            /* The mean of the square wave over the sample's ticks. */
            const uint64_t first_tick =
                ((sample_number - 1u) * GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1u) /
                    GAME_SAMPLE_RATE + 1u;
            const uint64_t event_tick =
                (sample_number * GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1u) / GAME_SAMPLE_RATE;
            int32_t sum = 0;
            int16_t expected;
            uint64_t tick;
            for (tick = first_tick; tick <= event_tick; ++tick) {
                sum += (tick / 832u) % 2u == 0u ? -late_gain : late_gain;
            }
            expected = (int16_t)(sum / (int32_t)(event_tick - first_tick + 1u));
            if (samples[index] != expected) {
                fprintf(stderr,
                        "game PCM sample %llu expected %d got %d for gain %d\n",
                        (unsigned long long)sample_number, (int)expected,
                        (int)samples[index], late_gain);
                return 0;
            }
        }
        if (info.sample_count == 0u) {
            failure("settled audio window was unexpectedly empty");
            return 0;
        }
    }
    return 1;
}

static int advance_and_copy(cv_machine *machine, uint64_t begin, uint64_t ticks,
                            int late_gain) {
    cv_advance_result result;
    if (cv_machine_advance(machine, ticks, &result) != CV_STATUS_OK ||
        result.ticks_advanced != ticks || result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED ||
        !check_audio_block(machine, begin, ticks, late_gain)) {
        failure("bounded advance or immediate PCM capture failed");
        return 0;
    }
    return 1;
}

static uint8_t expected_tile(uint8_t mode, uint8_t player_x, uint8_t player_y,
                             uint8_t score, uint8_t gem_mask,
                             unsigned int column, unsigned int row) {
    if ((column == 9u || column == 22u) && row >= 5u && row <= 14u) return 8;
    if ((row == 5u || row == 14u) && column >= 9u && column <= 22u) return 8;
    if ((column == 15u && row == 7u) || (column == 14u && row == 10u) ||
        (column == 19u && row == 8u)) return 32;
    if ((column == 13u && row == 7u && (gem_mask & 0x01u) == 0u) ||
        (column == 13u && row == 9u && (gem_mask & 0x02u) == 0u) ||
        (column == 16u && row == 11u && (gem_mask & 0x04u) == 0u)) return 24;
    if (row == 2u && column >= 2u && column <= 4u)
        return (column - 2u) < score ? 41 : 40;
    if (mode == 0u && row == 2u && column == 12u) return 16;
    if (mode == 0u && row == 2u &&
        (column == 14u || column == 15u || column == 16u)) return 24;
    if (mode == 0u && row == 2u && column == 19u) return 56;
    if (mode == 2u && row == 2u && column == 16u) return 48;
    if (mode == 3u && row == 2u && column == 16u) return 49;
    if (mode != 0u && column == 10u + player_x && row == 6u + player_y) return 16;
    return 0;
}

static unsigned int pattern_index(uint8_t pattern) {
    unsigned int index;
    for (index = 0; index < 10u; ++index) {
        if (PATTERN_IDS[index] == pattern) return index;
    }
    return 0;
}

static int pixels_match(const uint8_t pixels[GAME_PIXEL_BYTES], uint8_t mode,
                        uint8_t player_x, uint8_t player_y,
                        uint8_t score, uint8_t gem_mask) {
    unsigned int y;
    unsigned int x;
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            const uint8_t pattern = expected_tile(mode, player_x, player_y,
                                                  score, gem_mask, x / 8u, y / 8u);
            const unsigned int tile = pattern_index(pattern);
            const uint8_t row_bits = TILE_ROWS[tile][y % 8u];
            const uint8_t color = COLOR_BYTES[pattern / 8u];
            const uint8_t expected = (row_bits & (uint8_t)(0x80u >> (x % 8u)))
                ? (uint8_t)(color >> 4) : (uint8_t)(color & 0x0Fu);
            if (pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                fprintf(stderr, "game pixel (%u,%u) expected %u got %u\n",
                        x, y, (unsigned int)expected,
                        (unsigned int)pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x]);
                return 0;
            }
        }
    }
    return 1;
}

static int frame_matches(cv_machine *machine, uint8_t mode, uint8_t player_x,
                         uint8_t player_y, uint8_t score, uint8_t gem_mask,
                         uint64_t frame_number, uint64_t completed_tick) {
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info = {0};
    const cv_status status = cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info);
    if (status != CV_STATUS_OK || info.width != CV_VIDEO_WIDTH || info.height != CV_VIDEO_HEIGHT ||
        info.row_bytes != CV_VIDEO_ROW_BYTES || info.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info.frame_number != frame_number || info.completed_at_tick != completed_tick) {
        fprintf(stderr, "game title metadata status=%d dimensions=%ux%u frame=%llu tick=%llu\n",
                (int)status, info.width, info.height,
                (unsigned long long)info.frame_number,
                (unsigned long long)info.completed_at_tick);
        return 0;
    }
    if (!pixels_match(pixels, mode, player_x, player_y, score, gem_mask)) {
        failure("complete Graphics I frame differs from the independent literal state oracle");
        return 0;
    }
    return 1;
}

static int game_frame_metadata_equal(const cv_video_frame_info *left,
                                    const cv_video_frame_info *right) {
    return left->width == right->width && left->height == right->height &&
           left->row_bytes == right->row_bytes && left->pixel_bytes == right->pixel_bytes &&
           left->format == right->format && left->frame_number == right->frame_number &&
           left->completed_at_tick == right->completed_at_tick;
}

static int game_capture_stable_frame(cv_machine *machine,
                                     game_replay_capture *capture,
                                     const game_replay_capture *reference,
                                     uint8_t mode, uint8_t player_x, uint8_t player_y,
                                     uint8_t score, uint8_t gem_mask,
                                     uint64_t frame_number, uint64_t completed_tick) {
    uint8_t pixels[GAME_PIXEL_BYTES];
    cv_video_frame_info info = {0};
    const size_t frame_index = capture->frame_count;

    if (frame_index >= GAME_MAX_REPLAY_FRAMES ||
        !frame_matches(machine, mode, player_x, player_y, score, gem_mask,
                       frame_number, completed_tick) ||
        cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) != CV_STATUS_OK ||
        info.width != CV_VIDEO_WIDTH || info.height != CV_VIDEO_HEIGHT ||
        info.row_bytes != CV_VIDEO_ROW_BYTES || info.pixel_bytes != GAME_PIXEL_BYTES ||
        info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info.frame_number != frame_number || info.completed_at_tick != completed_tick) {
        failure("replay stable publication is unavailable or has invalid complete-frame metadata");
        return 0;
    }
    if (reference != NULL) {
        const uint8_t *expected_pixels;
        if (frame_index >= reference->frame_count || reference->frames == NULL ||
            !game_frame_metadata_equal(&info, &reference->frame_info[frame_index])) {
            failure("replay publication metadata differs from the independent fresh schedule");
            return 0;
        }
        expected_pixels = reference->frames + frame_index * GAME_PIXEL_BYTES;
        if (memcmp(pixels, expected_pixels, GAME_PIXEL_BYTES) != 0) {
            fprintf(stderr,
                    "game replay full-frame pixels differ at publication %zu (frame %llu)\n",
                    frame_index, (unsigned long long)frame_number);
            return 0;
        }
    } else if (capture->frames != NULL) {
        memcpy(capture->frames + frame_index * GAME_PIXEL_BYTES, pixels, GAME_PIXEL_BYTES);
        capture->frame_info[frame_index] = info;
    } else {
        failure("fresh replay capture has no bounded frame storage");
        return 0;
    }
    ++capture->frame_count;
    return 1;
}

static int set_input(cv_machine *machine, const game_symbol *symbol) {
    cv_controller_inputs inputs = {{{0, 0, 0}, {0, 0, 0}}};
    inputs.ports[0].directions = symbol->directions;
    inputs.ports[0].fire_buttons = symbol->fire_buttons;
    inputs.ports[0].keypad_keys = symbol->keypad_keys;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) {
        failure("could not set public logical input snapshot");
        return 0;
    }
    return 1;
}

static int run_epoch(cv_machine *machine, uint64_t begin,
                     const game_symbol *symbol, int expected_gain) {
    if (!set_input(machine, symbol) ||
        !advance_and_copy(machine, begin, 1, -1) ||
        !advance_and_copy(machine, begin + 1u, GAME_EPOCH_TICKS - 1u, expected_gain)) return 0;
    return 1;
}

static int state_matches(const cv_machine *machine, const uint8_t expected[10],
                         uint8_t firmware_startup) {
    size_t index;
    uint8_t actual = 0;
    static const uint16_t marker_addresses[] = {
        0x6000, 0x6001, 0x6002, 0x6003, 0x6004, 0x6006, 0x6007, 0x60FF
    };
    const uint8_t marker_values[] = {
        0xA1, firmware_startup, 0x00, 0xC3, 0x00, 0xF0, 0x73, 0xA5
    };
    static const uint16_t addresses[10] = {
        0x6100, 0x6101, 0x6102, 0x6103, 0x6104,
        0x6105, 0x6106, 0x6107, 0x6108, 0x6109
    };
    for (index = 0; index < 10u; ++index) {
        uint8_t actual = 0;
        if (!peek_byte(machine, addresses[index], &actual) || actual != expected[index]) {
            fprintf(stderr, "game RAM $%04x expected %u got %u\n",
                    addresses[index], (unsigned int)expected[index], (unsigned int)actual);
            return 0;
        }
    }
    for (index = 0; index < sizeof(marker_addresses) / sizeof(marker_addresses[0]); ++index) {
        if (!peek_byte(machine, marker_addresses[index], &actual) ||
            actual != marker_values[index]) {
            fprintf(stderr, "game firmware marker $%04x expected $%02x got $%02x\n",
                    marker_addresses[index], marker_values[index], actual);
            return 0;
        }
    }
    return 1;
}

enum {
    GAME_GROUP_HEADER_BOOT = 1u << 0,
    GAME_GROUP_TITLE = 1u << 1,
    GAME_GROUP_START = 1u << 2,
    GAME_GROUP_HOLD_RELEASE = 1u << 3,
    GAME_GROUP_WIN = 1u << 4,
    GAME_GROUP_LOSS = 1u << 5,
    GAME_GROUP_RESTART_WIN = 1u << 6,
    GAME_GROUP_RESTART_LOSS = 1u << 7,
    GAME_GROUP_BOUNDS = 1u << 8,
    GAME_GROUP_PRIORITY = 1u << 9,
    GAME_GROUP_TERMINAL_FREEZE = 1u << 10,
    GAME_GROUP_FIRE_HISTORY = 1u << 11,
    GAME_GROUP_INDEPENDENT_PIXELS = 1u << 12,
    GAME_GROUP_INDEPENDENT_AUDIO = 1u << 13,
    GAME_GROUP_FRESH_REPLAY = 1u << 14,
    GAME_GROUP_SPLIT_REPLAY = 1u << 15,
    GAME_GROUP_INTERLEAVED_REPLAY = 1u << 16,
    GAME_GROUP_INDEXED_PCM = 1u << 17,
    GAME_GROUP_STABLE_FRAMES = 1u << 18,
    GAME_GROUP_INSTANCE_ISOLATION = 1u << 19,
    GAME_GROUP_COUNTER_ROLLOVER = 1u << 20,
    GAME_GROUP_ALL = (1u << 21) - 1u
};

enum {
    GAME_REPLAY_SCHEDULE_COUNT = 5,
    GAME_MAX_SPLIT_TARGETS = 1024,
    GAME_PRIMARY_CHUNK_TICKS = 32768,
    GAME_SURVIVOR_CHUNK_TICKS = 65536
};

static const char *const GAME_REPLAY_SCHEDULES[GAME_REPLAY_SCHEDULE_COUNT] = {
    "fresh", "fresh_repeat", "split", "interleaved_primary", "interleaved_survivor"
};

#define GAME_END(MODE, X, Y, SCORE, MASK, DIRS, FIRE, EVENT) \
    {MODE, X, Y, SCORE, MASK, DIRS, FIRE, EVENT}
#define GAME_SCENARIO(NAME, SCRIPT, END, GROUP) \
    {NAME, SCRIPT, sizeof(SCRIPT) - 1u, END, GROUP}

static const game_scenario GAME_SCENARIOS[] = {
    GAME_SCENARIO("start", "FF-", GAME_END(1, 1, 1, 0, 0, 0, 0, 1), GAME_GROUP_START),
    GAME_SCENARIO("hold_release", "F-EEE-E", GAME_END(1, 3, 1, 1, 1, 2, 0, 3),
                  GAME_GROUP_HOLD_RELEASE),
    GAME_SCENARIO("win", "F-E-E-S-S-E-E-E-S-S", GAME_END(2, 6, 5, 3, 7, 4, 0, 4),
                  GAME_GROUP_WIN),
    GAME_SCENARIO("loss", "F-E-E-E-E", GAME_END(3, 5, 1, 1, 1, 2, 0, 5),
                  GAME_GROUP_LOSS),
    GAME_SCENARIO("restart_win", "F-E-E-S-S-E-E-E-S-SFF-E",
                  GAME_END(1, 2, 1, 0, 0, 2, 0, 2), GAME_GROUP_RESTART_WIN),
    GAME_SCENARIO("restart_loss", "F-E-E-E-EFF-E",
                  GAME_END(1, 2, 1, 0, 0, 2, 0, 2), GAME_GROUP_RESTART_LOSS),
    GAME_SCENARIO("bounds_north", "FN-N", GAME_END(1, 1, 0, 0, 0, 1, 0, 7),
                  GAME_GROUP_BOUNDS),
    GAME_SCENARIO("bounds_east", "FNE-E-E-E-E-E-E-E-E-E-E",
                  GAME_END(1, 11, 0, 0, 0, 2, 0, 7), GAME_GROUP_BOUNDS),
    GAME_SCENARIO("bounds_south", "F-W-S-S-S-S-S-S-S",
                  GAME_END(1, 0, 7, 0, 0, 4, 0, 7), GAME_GROUP_BOUNDS),
    GAME_SCENARIO("bounds_west", "F-W-W", GAME_END(1, 0, 1, 0, 0, 8, 0, 7),
                  GAME_GROUP_BOUNDS),
    GAME_SCENARIO("hazard_4_4", "F-E-E-S-S-S-E", GAME_END(3, 4, 4, 2, 3, 2, 0, 5),
                  GAME_GROUP_LOSS),
    GAME_SCENARIO("hazard_9_2", "F-E-S-E-E-E-E-E-E-E", GAME_END(3, 9, 2, 0, 0, 2, 0, 5),
                  GAME_GROUP_LOSS),
    GAME_SCENARIO("revisit_gem_1", "F-E-EW-E", GAME_END(1, 3, 1, 1, 1, 2, 0, 2),
                  GAME_GROUP_HOLD_RELEASE),
    GAME_SCENARIO("revisit_gem_2", "F-E-ES-SNS", GAME_END(1, 3, 3, 2, 3, 4, 0, 2),
                  GAME_GROUP_HOLD_RELEASE),
    GAME_SCENARIO("priority_ne", "F-E-S-A", GAME_END(1, 2, 1, 0, 0, 3, 0, 2),
                  GAME_GROUP_PRIORITY),
    GAME_SCENARIO("priority_nw", "F-E-S-B", GAME_END(1, 2, 1, 0, 0, 9, 0, 2),
                  GAME_GROUP_PRIORITY),
    GAME_SCENARIO("priority_es", "F-E-S-C", GAME_END(1, 3, 2, 0, 0, 6, 0, 2),
                  GAME_GROUP_PRIORITY),
    GAME_SCENARIO("priority_sw", "F-E-S-D", GAME_END(1, 2, 3, 0, 0, 12, 0, 2),
                  GAME_GROUP_PRIORITY),
    GAME_SCENARIO("ignored_controls", "IJI", GAME_END(1, 1, 1, 0, 0, 0, 0, 1), 0),
    GAME_SCENARIO("terminal_freeze", "F-E-E-E-EE-S-W--",
                  GAME_END(3, 5, 1, 1, 1, 0, 0, 5), GAME_GROUP_TERMINAL_FREEZE),
    GAME_SCENARIO("fire_history", "Hh_h_h_h_h-F",
                  GAME_END(1, 1, 1, 0, 0, 0, 1, 6), GAME_GROUP_FIRE_HISTORY)
};

static void game_model_step(game_state *state, const game_symbol *input) {
    const uint8_t new_directions =
        (uint8_t)(input->directions & (uint8_t)~state->previous_directions);
    const uint8_t left_fire =
        (input->fire_buttons & CV_FIRE_LEFT) != 0u ? 1u : 0u;
    const uint8_t new_fire = (uint8_t)(left_fire != 0u && state->previous_fire == 0u);
    uint8_t direction = 0;
    state->poll_count = (uint16_t)(state->poll_count + 1u);

    if ((new_directions & CV_DIRECTION_NORTH) != 0u) direction = CV_DIRECTION_NORTH;
    else if ((new_directions & CV_DIRECTION_EAST) != 0u) direction = CV_DIRECTION_EAST;
    else if ((new_directions & CV_DIRECTION_SOUTH) != 0u) direction = CV_DIRECTION_SOUTH;
    else if ((new_directions & CV_DIRECTION_WEST) != 0u) direction = CV_DIRECTION_WEST;

    if (state->mode == 0u && new_fire != 0u) {
        state->mode = 1;
        state->x = 1;
        state->y = 1;
        state->score = 0;
        state->gem_mask = 0;
        state->event = 1;
    } else if (state->mode == 1u && direction != 0u) {
        uint8_t next_x = state->x;
        uint8_t next_y = state->y;
        if (direction == CV_DIRECTION_NORTH) --next_y;
        else if (direction == CV_DIRECTION_EAST) ++next_x;
        else if (direction == CV_DIRECTION_SOUTH) ++next_y;
        else --next_x;
        if (next_x >= 12u || next_y >= 8u) {
            state->event = 7;
        } else {
            uint8_t gem = 0;
            state->x = next_x;
            state->y = next_y;
            if ((next_x == 5u && next_y == 1u) ||
                (next_x == 4u && next_y == 4u) ||
                (next_x == 9u && next_y == 2u)) {
                state->mode = 3;
                state->event = 5;
            } else {
                if (next_x == 3u && next_y == 1u) gem = 1;
                else if (next_x == 3u && next_y == 3u) gem = 2;
                else if (next_x == 6u && next_y == 5u) gem = 4;
                if (gem != 0u && (state->gem_mask & gem) == 0u) {
                    state->gem_mask = (uint8_t)(state->gem_mask | gem);
                    ++state->score;
                    if (state->score == 3u) {
                        state->mode = 2;
                        state->event = 4;
                    } else {
                        state->event = 3;
                    }
                } else {
                    state->event = 2;
                }
            }
        }
    } else if ((state->mode == 2u || state->mode == 3u) && new_fire != 0u) {
        state->mode = 1;
        state->x = 1;
        state->y = 1;
        state->score = 0;
        state->gem_mask = 0;
        state->event = 6;
    }
    state->previous_directions = input->directions;
    state->previous_fire = left_fire;
}

static int game_symbol_from_code(char code, game_symbol *input) {
    memset(input, 0, sizeof(*input));
    switch (code) {
        case '-': return 1;
        case 'F': input->fire_buttons = CV_FIRE_LEFT; return 1;
        case 'N': input->directions = CV_DIRECTION_NORTH; return 1;
        case 'E': input->directions = CV_DIRECTION_EAST; return 1;
        case 'S': input->directions = CV_DIRECTION_SOUTH; return 1;
        case 'W': input->directions = CV_DIRECTION_WEST; return 1;
        case 'A': input->directions = CV_DIRECTION_NORTH | CV_DIRECTION_EAST; return 1;
        case 'B': input->directions = CV_DIRECTION_NORTH | CV_DIRECTION_WEST; return 1;
        case 'C': input->directions = CV_DIRECTION_EAST | CV_DIRECTION_SOUTH; return 1;
        case 'D': input->directions = CV_DIRECTION_SOUTH | CV_DIRECTION_WEST; return 1;
        case 'I':
            input->fire_buttons = CV_FIRE_RIGHT;
            input->keypad_keys = CV_KEYPAD_1;
            return 1;
        case 'J':
            input->fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
            input->keypad_keys = CV_KEYPAD_1;
            return 1;
        case 'H': input->fire_buttons = CV_FIRE_LEFT; return 1;
        case 'h':
            input->directions = CV_DIRECTION_EAST;
            input->fire_buttons = CV_FIRE_LEFT;
            return 1;
        case '_': input->fire_buttons = CV_FIRE_LEFT; return 1;
        default: return 0;
    }
}

static int game_expected_gain(const game_state *state) {
    if (state->mode == 0u) return 0;
    if (state->mode == 2u) return 4096;
    if (state->mode == 3u) return 2053;
    if (state->score == 0u) return 258;
    if (state->score == 1u) return 516;
    return 1029;
}

static void game_state_bytes(const game_state *state, uint8_t bytes[10]) {
    bytes[0] = state->mode;
    bytes[1] = state->x;
    bytes[2] = state->y;
    bytes[3] = state->score;
    bytes[4] = state->gem_mask;
    bytes[5] = state->previous_directions;
    bytes[6] = state->previous_fire;
    bytes[7] = state->event;
    bytes[8] = (uint8_t)(state->poll_count & 0xFFu);
    bytes[9] = (uint8_t)(state->poll_count >> 8);
}

static uint64_t game_samples_at(uint64_t tick) {
    return tick * GAME_SAMPLE_RATE / GAME_CLOCK_HZ;
}

static int game_replay_capture_init(game_replay_capture *capture, int retain_stream) {
    memset(capture, 0, sizeof(*capture));
    if (!retain_stream) return 1;
    capture->samples = (int16_t *)calloc(GAME_MAX_REPLAY_SAMPLES, sizeof(*capture->samples));
    capture->frames = (uint8_t *)malloc(
        (size_t)GAME_MAX_REPLAY_FRAMES * GAME_PIXEL_BYTES);
    if (capture->samples == NULL || capture->frames == NULL) {
        failure("bounded replay capture allocation failed");
        free(capture->samples);
        free(capture->frames);
        memset(capture, 0, sizeof(*capture));
        return 0;
    }
    return 1;
}

static void game_replay_capture_destroy(game_replay_capture *capture) {
    free(capture->samples);
    free(capture->frames);
    memset(capture, 0, sizeof(*capture));
}

static int game_replay_advance(cv_machine *machine, game_replay_capture *capture,
                               const game_replay_capture *reference,
                               uint64_t ticks, int late_gain) {
    cv_advance_result result;
    cv_audio_block_info info;
    const uint64_t begin = capture->tick_end;
    const uint64_t end = begin + ticks;
    const uint64_t first = game_samples_at(begin);
    const uint64_t expected_count = game_samples_at(end) - first;
    cv_status advance_status;
    cv_status copy_status;

    if (ticks == 0u || ticks > CV_MAX_ADVANCE_TICKS ||
        end > GAME_MAX_REPLAY_TICKS ||
        expected_count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        capture->block_count >= 2048u) {
        failure("replay split exceeded its fixed tick, block, or capture bound");
        return 0;
    }
    advance_status = cv_machine_advance(machine, ticks, &result);
    if (advance_status != CV_STATUS_OK || result.ticks_advanced != ticks ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        failure("hold/release replay advance exceeded its bounded public API contract");
        return 0;
    }
    memset(capture->latest_samples, 0x35, sizeof(capture->latest_samples));
    memset(&info, 0xA5, sizeof(info));
    copy_status = cv_machine_copy_audio_block(
        machine, capture->latest_samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &info);
    if (copy_status != CV_STATUS_OK || info.sample_rate_hz != GAME_SAMPLE_RATE ||
        info.format != CV_AUDIO_FORMAT_S16_MONO ||
        info.sample_count != (uint32_t)expected_count ||
        info.first_sample_index != first || info.guest_tick_begin != begin ||
        info.guest_tick_end != end || info.reserved != 0u) {
        failure("hold/release replay block index or guest interval did not match the literal timeline");
        return 0;
    }

    if (late_gain >= 0 && info.sample_count != 0u) {
        const size_t window = info.sample_count < 256u ? info.sample_count : 256u;
        size_t index;
        for (index = info.sample_count - window; index < info.sample_count; ++index) {
            const uint64_t sample_number = info.first_sample_index + (uint64_t)index + 1u;
            /* The mean of the square wave over the sample's ticks. */
            const uint64_t first_tick =
                ((sample_number - 1u) * GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1u) /
                    GAME_SAMPLE_RATE + 1u;
            const uint64_t event_tick =
                (sample_number * GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1u) / GAME_SAMPLE_RATE;
            int32_t sum = 0;
            int16_t expected;
            uint64_t tick;
            for (tick = first_tick; tick <= event_tick; ++tick) {
                sum += (tick / 832u) % 2u == 0u ? -late_gain : late_gain;
            }
            expected = (int16_t)(sum / (int32_t)(event_tick - first_tick + 1u));
            if (capture->latest_samples[index] != expected) {
                fprintf(stderr,
                        "game PCM sample %llu expected %d got %d for gain %d\n",
                        (unsigned long long)sample_number, (int)expected,
                        (int)capture->latest_samples[index], late_gain);
                return 0;
            }
        }
    }
    if (capture->sample_count + (size_t)info.sample_count > GAME_MAX_REPLAY_SAMPLES) {
        failure("replay PCM capture exceeded its source-derived capacity");
        return 0;
    }
    {
        size_t index;
        for (index = 0; index < (size_t)info.sample_count; ++index) {
            const size_t absolute_index = capture->sample_count + index;
            if (reference != NULL) {
                if (reference->samples == NULL || absolute_index >= reference->sample_count ||
                    reference->samples[absolute_index] != capture->latest_samples[index]) {
                    fprintf(stderr,
                            "game indexed PCM mismatch at absolute sample %zu in interval [%llu,%llu]\n",
                            absolute_index, (unsigned long long)begin,
                            (unsigned long long)end);
                    return 0;
                }
            } else if (capture->samples != NULL) {
                capture->samples[absolute_index] = capture->latest_samples[index];
            } else {
                failure("fresh replay capture has no bounded sample storage");
                return 0;
            }
        }
    }
    capture->sample_count += (size_t)info.sample_count;
    ++capture->block_count;
    if (info.sample_count == 0u) ++capture->empty_blocks;
    capture->tick_end = end;
    return 1;
}

static int game_end_matches(const game_state *state, const game_scenario *scenario) {
    const game_expected_end *expected = &scenario->expected;
    if (state->mode != expected->mode || state->x != expected->x ||
        state->y != expected->y || state->score != expected->score ||
        state->gem_mask != expected->gem_mask ||
        state->previous_directions != expected->previous_directions ||
        state->previous_fire != expected->previous_fire || state->event != expected->event ||
        state->poll_count != (uint16_t)(GAME_INITIAL_FIELDS + 2u * scenario->symbol_count)) {
        fprintf(stderr, "game independent final state mismatch for scenario %s\n", scenario->name);
        return 0;
    }
    return 1;
}

static int create_game_machine(const char *directory, const char *image_name,
                               cv_machine **out_machine) {
    uint8_t *firmware = NULL;
    uint8_t *cartridge = NULL;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    *out_machine = NULL;
    if (!read_exact(directory, "firmware.bin", CV_FIRMWARE_SIZE_BYTES, &firmware) ||
        !read_exact(directory, image_name, CV_CARTRIDGE_SIZE_BYTES, &cartridge)) {
        free(firmware);
        free(cartridge);
        return 0;
    }
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
    config.firmware = (cv_byte_span){firmware, CV_FIRMWARE_SIZE_BYTES};
    status = cv_machine_create(&config, &machine);
    memset(firmware, 0x5A, CV_FIRMWARE_SIZE_BYTES);
    free(firmware);
    firmware = NULL;
    if (status != CV_STATUS_OK || machine == NULL) {
        failure("normal copied-firmware machine creation failed");
        free(cartridge);
        cv_machine_destroy(machine);
        return 0;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    memset(cartridge, 0xA5, CV_CARTRIDGE_SIZE_BYTES);
    free(cartridge);
    if (status != CV_STATUS_OK) {
        failure("copied header-game load failed");
        cv_machine_destroy(machine);
        return 0;
    }
    *out_machine = machine;
    return 1;
}

static int game_run_scenario(const char *directory, const game_scenario *scenario,
                             game_totals *totals, uint32_t *completed_groups) {
    cv_machine *machine = NULL;
    game_state expected = {0, 1, 1, 0, 0, 0, 0, 0, 0};
    uint8_t expected_bytes[10];
    const game_symbol neutral = {0, 0, 0};
    uint64_t tick = GAME_INITIAL_TICKS;
    size_t index;
    int result = 0;
    if (scenario->symbol_count > GAME_MAX_SCENARIO_EPOCHS ||
        !create_game_machine(directory, "gem-grid.bin", &machine)) {
        failure("game scenario exceeded its fixed epoch bound or machine setup failed");
        return 0;
    }
    for (index = 0; index < GAME_INITIAL_FIELDS; ++index) {
        game_model_step(&expected, &neutral);
    }
    game_state_bytes(&expected, expected_bytes);
    if (!advance_and_copy(machine, 0, GAME_INITIAL_TICKS, 0) ||
        !state_matches(machine, expected_bytes, 1) ||
        !frame_matches(machine, 0, 1, 1, 0, 0, GAME_INITIAL_FIELDS, GAME_INITIAL_TICKS)) {
        failure("bounded normal-firmware TITLE publication did not match the independent model");
        goto cleanup;
    }
    if (*completed_groups == 0u) {
        *completed_groups |= GAME_GROUP_HEADER_BOOT | GAME_GROUP_TITLE;
    }
    totals->guest_ticks += GAME_INITIAL_TICKS;
    totals->sample_count += game_samples_at(GAME_INITIAL_TICKS);
    ++totals->frames;
    ++totals->scenarios;

    for (index = 0; index < scenario->symbol_count; ++index) {
        game_symbol input;
        const uint64_t begin = tick;
        uint64_t frame_number;
        if (!game_symbol_from_code(scenario->script[index], &input)) {
            failure("scenario contains an unknown frozen input symbol");
            goto cleanup;
        }
        game_model_step(&expected, &input);
        game_model_step(&expected, &input);
        if (!run_epoch(machine, begin, &input, game_expected_gain(&expected))) goto cleanup;
        tick += GAME_EPOCH_TICKS;
        frame_number = GAME_INITIAL_FIELDS + 2u * (uint64_t)(index + 1u);
        game_state_bytes(&expected, expected_bytes);
        if (!state_matches(machine, expected_bytes, 1)) {
            fprintf(stderr, "game input timeline mismatch scenario=%s epoch=%zu symbol=%c\n",
                    scenario->name, index + 1u, scenario->script[index]);
            goto cleanup;
        }
        if (!frame_matches(machine, expected.mode, expected.x, expected.y,
                           expected.score, expected.gem_mask, frame_number, tick)) {
            goto cleanup;
        }
        totals->guest_ticks += GAME_EPOCH_TICKS;
        totals->sample_count += game_samples_at(tick) - game_samples_at(begin);
        ++totals->epochs;
        ++totals->frames;
    }
    if (!game_end_matches(&expected, scenario)) goto cleanup;
    *completed_groups |= scenario->group_bit;
    printf("GAME_SCENARIO name=%s script=%s epochs=%zu ticks=%llu frames=%zu samples=%llu:passed\n",
           scenario->name, scenario->script, scenario->symbol_count,
           (unsigned long long)tick, scenario->symbol_count + 1u,
           (unsigned long long)game_samples_at(tick));
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int game_add_split_target(uint64_t targets[GAME_MAX_SPLIT_TARGETS],
                                 size_t *count, uint64_t value, uint64_t end) {
    size_t index;
    if (value == 0u || value >= end) return 1;
    for (index = 0; index < *count; ++index) {
        if (targets[index] == value) return 1;
        if (targets[index] > value) break;
    }
    if (*count >= GAME_MAX_SPLIT_TARGETS) return 0;
    for (size_t move = *count; move > index; --move) targets[move] = targets[move - 1u];
    targets[index] = value;
    ++*count;
    return 1;
}

static int game_add_sample_boundary(uint64_t targets[GAME_MAX_SPLIT_TARGETS],
                                    size_t *count, uint64_t sample_number,
                                    uint64_t end) {
    const uint64_t tick =
        (sample_number * (uint64_t)GAME_CLOCK_HZ + GAME_SAMPLE_RATE - 1u) /
        GAME_SAMPLE_RATE;
    if (tick > 0u &&
        !game_add_split_target(targets, count, tick - 1u, end)) return 0;
    return game_add_split_target(targets, count, tick, end) &&
           game_add_split_target(targets, count, tick + 1u, end);
}

static int game_add_near_sample_boundaries(uint64_t targets[GAME_MAX_SPLIT_TARGETS],
                                           size_t *count, uint64_t tick,
                                           uint64_t end) {
    const uint64_t first = game_samples_at(tick);
    return game_add_sample_boundary(targets, count, first + 1u, end) &&
           game_add_sample_boundary(targets, count, first + 2u, end);
}

static int game_build_split_targets(uint64_t end, size_t scenario_epochs,
                                    uint64_t targets[GAME_MAX_SPLIT_TARGETS],
                                    size_t *count) {
    uint64_t base;
    size_t epoch;
    *count = 0;
    if (!game_add_split_target(targets, count, 1u, end) ||
        !game_add_near_sample_boundaries(targets, count, 0u, end)) return 0;
    for (base = 0; base < end; base += GAME_FIELD_TICKS) {
        if (!game_add_split_target(targets, count, base + UINT64_C(43775), end) ||
            !game_add_split_target(targets, count, base + UINT64_C(43776), end) ||
            !game_add_split_target(targets, count, base + UINT64_C(43777), end) ||
            !game_add_split_target(targets, count, base + GAME_FIELD_TICKS - 1u, end) ||
            !game_add_split_target(targets, count, base + GAME_FIELD_TICKS, end) ||
            !game_add_split_target(targets, count, base + GAME_FIELD_TICKS + 1u, end)) return 0;
    }
    for (epoch = 0; epoch <= scenario_epochs; ++epoch) {
        const uint64_t boundary = GAME_INITIAL_TICKS + (uint64_t)epoch * GAME_EPOCH_TICKS;
        if (!game_add_split_target(targets, count, boundary - 1u, end) ||
            !game_add_split_target(targets, count, boundary, end) ||
            !game_add_split_target(targets, count, boundary + 1u, end) ||
            !game_add_near_sample_boundaries(targets, count, boundary, end) ||
            !game_add_split_target(targets, count, boundary + GAME_EPOCH_TICKS - 1u, end) ||
            !game_add_split_target(targets, count, boundary + GAME_EPOCH_TICKS, end) ||
            !game_add_near_sample_boundaries(
                targets, count, boundary + GAME_EPOCH_TICKS, end)) return 0;
    }
    return 1;
}

static int game_replay_segment(cv_machine *machine, game_replay_capture *capture,
                               const game_replay_capture *reference,
                               uint64_t end, int split,
                               const uint64_t targets[GAME_MAX_SPLIT_TARGETS],
                               size_t target_count, int late_gain) {
    if (!split) {
        const uint64_t remaining = end - capture->tick_end;
        if (remaining == 0u) return 1;
        if (remaining == 1u) return game_replay_advance(machine, capture, reference, 1u, late_gain);
        return game_replay_advance(machine, capture, reference, 1u, -1) &&
               game_replay_advance(machine, capture, reference, remaining - 1u, late_gain);
    }
    while (capture->tick_end < end) {
        uint64_t next = end;
        size_t index;
        for (index = 0; index < target_count; ++index) {
            if (targets[index] > capture->tick_end && targets[index] < next) {
                next = targets[index];
                break;
            }
        }
        if (!game_replay_advance(machine, capture, reference,
                                 next - capture->tick_end, next == end ? late_gain : -1)) return 0;
    }
    return 1;
}

static int game_capture_reference_frame(cv_machine *machine,
                                        game_replay_capture *capture,
                                        const game_replay_capture *reference,
                                        const game_state *state,
                                        uint64_t frame_number) {
    return game_capture_stable_frame(machine, capture, reference,
                                     state->mode, state->x, state->y,
                                     state->score, state->gem_mask,
                                     frame_number, capture->tick_end);
}

static int game_capture_state_and_frame(cv_machine *machine,
                                        game_replay_capture *capture,
                                        const game_replay_capture *reference,
                                        const game_state *state,
                                        uint8_t firmware_startup,
                                        uint64_t frame_number) {
    uint8_t expected_bytes[10];
    game_state_bytes(state, expected_bytes);
    return state_matches(machine, expected_bytes, firmware_startup) &&
           game_capture_reference_frame(machine, capture, reference, state, frame_number);
}

static uint64_t game_replay_end_tick(const game_scenario *scenario,
                                     int include_continuation) {
    return GAME_INITIAL_TICKS +
        (uint64_t)(scenario->symbol_count + (include_continuation ? 1u : 0u)) *
        GAME_EPOCH_TICKS;
}

static int game_replay_is_complete(const game_replay_capture *capture,
                                   uint64_t expected_tick_end,
                                   size_t expected_frame_count,
                                   const game_replay_capture *reference) {
    const uint64_t expected_samples = game_samples_at(expected_tick_end);
    if (capture->tick_end != expected_tick_end ||
        capture->sample_count != expected_samples ||
        capture->frame_count != expected_frame_count || capture->block_count == 0u ||
        (reference != NULL &&
         (capture->sample_count > reference->sample_count ||
          capture->frame_count > reference->frame_count))) {
        fprintf(stderr,
                "game replay aggregate mismatch tick=%llu/%llu samples=%zu/%llu frames=%zu/%zu\n",
                (unsigned long long)capture->tick_end,
                (unsigned long long)expected_tick_end, capture->sample_count,
                (unsigned long long)expected_samples, capture->frame_count,
                expected_frame_count);
        return 0;
    }
    return 1;
}

static void game_print_replay_result(const game_scenario *scenario,
                                     const char *schedule,
                                     const game_replay_capture *capture) {
    printf("GAME_REPLAY scenario=%s schedule=%s ticks=%llu frames=%zu samples=%zu "
           "blocks=%zu empty_blocks=%zu:passed\n",
           scenario->name, schedule, (unsigned long long)capture->tick_end,
           capture->frame_count, capture->sample_count,
           capture->block_count, capture->empty_blocks);
}

static int game_run_single_replay(const char *directory,
                                  const game_scenario *scenario,
                                  int split,
                                  const char *schedule,
                                  const game_replay_capture *reference,
                                  game_replay_capture *capture) {
    cv_machine *machine = NULL;
    game_state expected = {0, 1, 1, 0, 0, 0, 0, 0, 0};
    const game_symbol neutral = {0, 0, 0};
    uint64_t targets[GAME_MAX_SPLIT_TARGETS] = {0};
    size_t target_count = 0;
    size_t index;
    const uint64_t final_tick = game_replay_end_tick(scenario, 1);
    int result = 0;

    if (scenario->symbol_count > GAME_MAX_SCENARIO_EPOCHS ||
        !game_replay_capture_init(capture, reference == NULL) ||
        (split && !game_build_split_targets(final_tick, scenario->symbol_count,
                                            targets, &target_count)) ||
        !create_game_machine(directory, "gem-grid.bin", &machine)) {
        failure("game replay setup exceeded a finite inventory or package bound");
        goto cleanup;
    }
    for (index = 0; index < GAME_INITIAL_FIELDS; ++index) game_model_step(&expected, &neutral);
    if (!game_replay_segment(machine, capture, reference, GAME_INITIAL_TICKS, split,
                             targets, target_count, 0) ||
        !game_capture_state_and_frame(machine, capture, reference, &expected, 1,
                                      GAME_INITIAL_FIELDS)) goto cleanup;

    for (index = 0; index < scenario->symbol_count; ++index) {
        game_symbol input;
        const uint64_t epoch_end = capture->tick_end + GAME_EPOCH_TICKS;
        if (!game_symbol_from_code(scenario->script[index], &input)) {
            failure("replay scenario contains an unknown frozen input symbol");
            goto cleanup;
        }
        game_model_step(&expected, &input);
        game_model_step(&expected, &input);
        if (!set_input(machine, &input) ||
            !game_replay_segment(machine, capture, reference, epoch_end, split,
                                 targets, target_count, game_expected_gain(&expected)) ||
            !game_capture_state_and_frame(machine, capture, reference, &expected, 1,
                                          GAME_INITIAL_FIELDS + 2u * (uint64_t)(index + 1u))) {
            goto cleanup;
        }
    }
    if (!game_end_matches(&expected, scenario)) goto cleanup;

    game_model_step(&expected, &neutral);
    game_model_step(&expected, &neutral);
    if (!set_input(machine, &neutral) ||
        !game_replay_segment(machine, capture, reference, final_tick, split,
                             targets, target_count, game_expected_gain(&expected)) ||
        !game_capture_state_and_frame(machine, capture, reference, &expected, 1,
                                      GAME_INITIAL_FIELDS +
                                          2u * (uint64_t)(scenario->symbol_count + 1u)) ||
        !game_replay_is_complete(capture, final_tick, scenario->symbol_count + 2u,
                                 reference) || capture->empty_blocks == 0u) {
        failure("whole replay did not preserve all indexed samples, empty blocks, and stable frames");
        goto cleanup;
    }
    game_print_replay_result(scenario, schedule, capture);
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    if (!result) game_replay_capture_destroy(capture);
    return result;
}

static int game_interleaved_segment(cv_machine *primary, game_replay_capture *primary_capture,
                                    cv_machine *survivor, game_replay_capture *survivor_capture,
                                    const game_replay_capture *reference, uint64_t end,
                                    int primary_present, uint64_t primary_chunk,
                                    uint64_t survivor_chunk, int late_gain) {
    while ((primary_present && primary_capture->tick_end < end) ||
           survivor_capture->tick_end < end) {
        if (primary_present && primary_capture->tick_end < end) {
            const uint64_t remaining = end - primary_capture->tick_end;
            const uint64_t ticks = remaining < primary_chunk ? remaining : primary_chunk;
            if (!game_replay_advance(primary, primary_capture, reference, ticks,
                                     ticks == remaining ? late_gain : -1)) return 0;
        }
        if (survivor_capture->tick_end < end) {
            const uint64_t remaining = end - survivor_capture->tick_end;
            const uint64_t ticks = remaining < survivor_chunk ? remaining : survivor_chunk;
            if (!game_replay_advance(survivor, survivor_capture, reference, ticks,
                                     ticks == remaining ? late_gain : -1)) return 0;
        }
    }
    return 1;
}

static int game_run_interleaved_replays(const char *directory,
                                       const game_scenario *scenario,
                                       const game_replay_capture *reference) {
    cv_machine *primary = NULL;
    cv_machine *survivor = NULL;
    game_replay_capture primary_capture;
    game_replay_capture survivor_capture;
    game_state primary_expected = {0, 1, 1, 0, 0, 0, 0, 0, 0};
    game_state survivor_expected = {0, 1, 1, 0, 0, 0, 0, 0, 0};
    const game_symbol neutral = {0, 0, 0};
    size_t index;
    int primary_initialized = 0;
    int survivor_initialized = 0;
    int result = 0;

    if (!game_replay_capture_init(&primary_capture, 0) ||
        !game_replay_capture_init(&survivor_capture, 0)) {
        failure("interleaved replay capture initialization failed");
        goto cleanup;
    }
    if (!create_game_machine(directory, "gem-grid.bin", &primary)) {
        failure("interleaved game replay setup did not create two independent machines");
        goto cleanup;
    }
    primary_initialized = 1;
    if (!create_game_machine(directory, "gem-grid.bin", &survivor)) {
        failure("interleaved game replay setup did not create two independent machines");
        goto cleanup;
    }
    survivor_initialized = 1;
    for (index = 0; index < GAME_INITIAL_FIELDS; ++index) {
        game_model_step(&primary_expected, &neutral);
        game_model_step(&survivor_expected, &neutral);
    }
    if (!game_interleaved_segment(primary, &primary_capture, survivor,
                                  &survivor_capture, reference, GAME_INITIAL_TICKS, 1,
                                  GAME_PRIMARY_CHUNK_TICKS, GAME_SURVIVOR_CHUNK_TICKS, 0) ||
        !game_capture_state_and_frame(primary, &primary_capture, reference,
                                      &primary_expected, 1, GAME_INITIAL_FIELDS) ||
        !game_capture_state_and_frame(survivor, &survivor_capture, reference,
                                      &survivor_expected, 1, GAME_INITIAL_FIELDS)) goto cleanup;

    for (index = 0; index < scenario->symbol_count; ++index) {
        game_symbol input;
        const uint64_t epoch_end = primary_capture.tick_end + GAME_EPOCH_TICKS;
        if (!game_symbol_from_code(scenario->script[index], &input)) goto cleanup;
        game_model_step(&primary_expected, &input);
        game_model_step(&primary_expected, &input);
        game_model_step(&survivor_expected, &input);
        game_model_step(&survivor_expected, &input);
        if (!set_input(primary, &input) || !set_input(survivor, &input) ||
            !game_interleaved_segment(primary, &primary_capture, survivor,
                                      &survivor_capture, reference, epoch_end, 1,
                                      GAME_PRIMARY_CHUNK_TICKS,
                                      GAME_SURVIVOR_CHUNK_TICKS,
                                      game_expected_gain(&primary_expected))) {
            goto cleanup;
        }
        {
            uint8_t bytes[10];
            game_state_bytes(&primary_expected, bytes);
            if (!state_matches(primary, bytes, 1)) goto cleanup;
            game_state_bytes(&survivor_expected, bytes);
            if (!state_matches(survivor, bytes, 1)) goto cleanup;
        }
        if (!game_capture_reference_frame(primary, &primary_capture, reference,
                                          &primary_expected,
                                          GAME_INITIAL_FIELDS + 2u * (uint64_t)(index + 1u)) ||
            !game_capture_reference_frame(survivor, &survivor_capture, reference,
                                          &survivor_expected,
                                          GAME_INITIAL_FIELDS + 2u * (uint64_t)(index + 1u))) {
            goto cleanup;
        }
    }
    if (!game_end_matches(&primary_expected, scenario) ||
        !game_end_matches(&survivor_expected, scenario)) goto cleanup;

    cv_machine_destroy(primary);
    primary = NULL;
    primary_initialized = 0;
    game_model_step(&survivor_expected, &neutral);
    game_model_step(&survivor_expected, &neutral);
    if (!set_input(survivor, &neutral) ||
        !game_interleaved_segment(NULL, &primary_capture, survivor,
                                  &survivor_capture, reference,
                                  game_replay_end_tick(scenario, 1), 0,
                                  GAME_PRIMARY_CHUNK_TICKS,
                                  GAME_SURVIVOR_CHUNK_TICKS,
                                  game_expected_gain(&survivor_expected)) ||
        !game_capture_state_and_frame(survivor, &survivor_capture, reference,
                                      &survivor_expected, 1,
                                      GAME_INITIAL_FIELDS +
                                          2u * (uint64_t)(scenario->symbol_count + 1u)) ||
        !game_replay_is_complete(&primary_capture,
                                 game_replay_end_tick(scenario, 0),
                                 scenario->symbol_count + 1u, reference) ||
        !game_replay_is_complete(&survivor_capture,
                                 game_replay_end_tick(scenario, 1),
                                 scenario->symbol_count + 2u, reference) ||
        primary_capture.block_count == 0u || survivor_capture.block_count == 0u) {
        failure("interleaved replay or post-destroy survivor continuation was incomplete");
        goto cleanup;
    }
    game_print_replay_result(scenario, "interleaved_primary", &primary_capture);
    game_print_replay_result(scenario, "interleaved_survivor", &survivor_capture);
    result = 1;

cleanup:
    if (primary_initialized) cv_machine_destroy(primary);
    if (survivor_initialized) cv_machine_destroy(survivor);
    return result;
}

static int game_run_replay_set(const char *directory, const game_scenario *scenario,
                               uint32_t *completed_groups) {
    game_replay_capture reference;
    game_replay_capture fresh_repeat;
    game_replay_capture split;
    int reference_initialized = 0;
    int repeat_initialized = 0;
    int split_initialized = 0;
    int result = 0;
    if (!game_run_single_replay(directory, scenario, 0, GAME_REPLAY_SCHEDULES[0],
                                NULL, &reference)) goto cleanup;
    reference_initialized = 1;
    if (!game_run_single_replay(directory, scenario, 0, GAME_REPLAY_SCHEDULES[1],
                                &reference, &fresh_repeat)) goto cleanup;
    repeat_initialized = 1;
    if (!game_run_single_replay(directory, scenario, 1, GAME_REPLAY_SCHEDULES[2],
                                &reference, &split)) goto cleanup;
    split_initialized = 1;
    if (!game_run_interleaved_replays(directory, scenario, &reference)) goto cleanup;
    *completed_groups |= GAME_GROUP_FRESH_REPLAY | GAME_GROUP_SPLIT_REPLAY |
                         GAME_GROUP_INTERLEAVED_REPLAY | GAME_GROUP_INDEXED_PCM |
                         GAME_GROUP_STABLE_FRAMES | GAME_GROUP_INSTANCE_ISOLATION;
    result = 1;

cleanup:
    if (reference_initialized) game_replay_capture_destroy(&reference);
    if (repeat_initialized) game_replay_capture_destroy(&fresh_repeat);
    if (split_initialized) game_replay_capture_destroy(&split);
    return result;
}

static int game_run_counter_rollover(const char *directory,
                                     uint32_t *completed_groups) {
    cv_machine *machine = NULL;
    game_state expected = {0, 1, 1, 0, 0, 0, 0, 0, UINT16_C(0xFFFC)};
    const game_symbol neutral = {0, 0, 0};
    uint64_t tick = 0;
    unsigned int field;
    int result = 0;

    if (!create_game_machine(directory, "gem-grid-counter-wrap.bin", &machine)) {
        failure("counter-rollover variant could not create its public normal-firmware machine");
        goto cleanup;
    }
    for (field = 1; field <= GAME_INITIAL_FIELDS; ++field) {
        tick += GAME_FIELD_TICKS;
        game_model_step(&expected, &neutral);
        if (!advance_and_copy(machine, tick - GAME_FIELD_TICKS, GAME_FIELD_TICKS, 0)) {
            goto cleanup;
        }
        if (field >= 2u) {
            uint8_t expected_bytes[10];
            game_state_bytes(&expected, expected_bytes);
            if (!state_matches(machine, expected_bytes, 1)) {
                fprintf(stderr, "counter rollover differs at fixed field %u\n", field);
                goto cleanup;
            }
        }
        if (field == 2u && expected.poll_count != UINT16_C(0xFFFE)) {
            failure("counter model did not reach FFFE at the audited second-field boundary");
            goto cleanup;
        }
        if (field == 3u && expected.poll_count != UINT16_C(0xFFFF)) {
            failure("counter-rollover model did not reach FFFF at the audited third-field poll");
            goto cleanup;
        }
        if (field == 4u && expected.poll_count != 0u) {
            failure("counter-rollover model did not wrap to 0000 at the audited fourth-field poll");
            goto cleanup;
        }
        if (field == GAME_INITIAL_FIELDS &&
            !frame_matches(machine, 0, 1, 1, 0, 0, field, tick)) goto cleanup;
    }
    if (tick != GAME_INITIAL_TICKS || expected.poll_count != 0u) {
        failure("counter-rollover TITLE did not preserve its four-field poll count");
        goto cleanup;
    }
    puts("GAME_COUNTER_ROLLOVER seed=fffc field2=fffe field3=ffff field4=0000 title_fields=4 final=0000:passed");
    *completed_groups |= GAME_GROUP_COUNTER_ROLLOVER;
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

int main(int argc, char **argv) {
    game_totals totals = {0, 0, 0, 0, 0};
    uint32_t completed_groups = 0;
    size_t index;
    if (argc != 2) {
        failure("expected the installed diagnostic data directory");
        return 1;
    }
    if (sizeof(GAME_SCENARIOS) / sizeof(GAME_SCENARIOS[0]) != GAME_SCENARIO_COUNT) {
        failure("closed game scenario inventory does not match its fixed count");
        return 1;
    }
    for (index = 0; index < GAME_SCENARIO_COUNT; ++index) {
        if (!game_run_scenario(argv[1], &GAME_SCENARIOS[index], &totals,
                               &completed_groups)) return 1;
    }
    for (index = 0; index < GAME_REPLAY_SCENARIO_COUNT; ++index) {
        if (!game_run_replay_set(argv[1], &GAME_SCENARIOS[index], &completed_groups)) return 1;
    }
    if (!game_run_counter_rollover(argv[1], &completed_groups)) return 1;
    completed_groups |= GAME_GROUP_INDEPENDENT_PIXELS | GAME_GROUP_INDEPENDENT_AUDIO;
    if (completed_groups != GAME_GROUP_ALL || totals.scenarios != GAME_SCENARIO_COUNT ||
        totals.guest_ticks > UINT64_C(50000000) || totals.sample_count > UINT64_C(1000000)) {
        failure("full game scenario, independent media, or aggregate work proof is incomplete");
        return 1;
    }
    puts("GAME_PROOF independent-state-pixels-audio:passed");
    printf("GAME_RESULT scenarios=%u initial_fields=%u epochs=%u guest_ticks=%llu "
           "frames=%u samples=%llu pixel_bytes=%u "
           "groups=header_boot,title,start,hold_release,win,loss,restart_win,restart_loss,bounds,priority,terminal_freeze,fire_history,independent_pixels,independent_audio,fresh_replay,split_replay,interleaved_replay,indexed_pcm,stable_frames,instance_isolation,counter_rollover\n",
           totals.scenarios, GAME_INITIAL_FIELDS, totals.epochs,
           (unsigned long long)totals.guest_ticks, totals.frames,
           (unsigned long long)totals.sample_count, GAME_PIXEL_BYTES);
    puts("EVIDENCE game.contract:passed");
    return 0;
}

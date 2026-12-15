#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    REPLAY_EXPECTED_TICKS = 119472,
    REPLAY_EXPECTED_SAMPLES = 1602,
    REPLAY_EPOCH_COUNT = 4,
    REPLAY_FINAL_TICK = REPLAY_EXPECTED_TICKS * REPLAY_EPOCH_COUNT,
    REPLAY_FINAL_SAMPLES = 6408,
    REPLAY_MAX_TOTAL_TICKS = 10000000
};

typedef struct replay_capture {
    int16_t samples[REPLAY_FINAL_SAMPLES];
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info final_video;
    size_t sample_count;
    size_t corpus_bytes;
    uint64_t guest_ticks;
} replay_capture;

static const uint8_t epoch_inputs[REPLAY_EPOCH_COUNT][4] = {
    {0x7F, 0x7F, 0x7F, 0x7F},
    {0x3E, 0x73, 0x7D, 0x36},
    {0x3C, 0x36, 0x3A, 0x31},
    {0x7F, 0x7F, 0x7F, 0x7F}
};

static const uint32_t split_a[] = {
    1, 74, 75, 149, 150, 223, 224, 298, 299, 373, 448, 523, 597,
    672, 746, 821, 895, 970, 43775, 43776, 43777, 59735, 59736,
    59737, 103511, 103512, 103513, 119471, 119472
};

static const uint32_t split_b[] = {
    1, 75, 150, 299, 43776, 59736, 80001, 103512, 119471, 119472
};

static const uint64_t sample_ticks[13] = {
    75, 150, 224, 299, 373, 448, 523, 597, 672, 746, 821, 895, 970
};
static const int16_t sample_values[13] = {
    0, 0, -4096, -4096, -4096, -4096, -4096,
    -4096, -4096, -4096, -4096, 4096, 4096
};

static int fail(const char *message) {
    fprintf(stderr, "replay contract failure: %s\n", message);
    return 0;
}

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) return fail(message); \
    } while (0)

static int read_fixture(const char *path, uint8_t **out) {
    FILE *file = fopen(path, "rb");
    uint8_t *bytes;
    size_t count;
    int trailing;
    int close_status;

    *out = NULL;
    if (file == NULL) return fail("could not open coordinated av.bin fixture");
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        (void)fclose(file);
        return fail("could not allocate coordinated av.bin fixture");
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        return fail("coordinated av.bin did not contain exactly 32768 bytes");
    }
    *out = bytes;
    return 1;
}

static int create_av_machine(const uint8_t *fixture, cv_machine **out) {
    cv_machine_config config = {
        CV_PROFILE_BASE_NTSC,
        CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM,
        {NULL, 0}
    };
    cv_controller_inputs neutral;

    *out = NULL;
    if (cv_machine_create(&config, out) != CV_STATUS_OK || *out == NULL) return 0;
    if (cv_machine_load_flat_cartridge(
            *out, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    memset(&neutral, 0, sizeof(neutral));
    if (cv_machine_set_controller_inputs(*out, &neutral) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    return 1;
}

static int advance_exact(cv_machine *machine, uint64_t budget) {
    cv_advance_result result;
    return cv_machine_advance(machine, budget, &result) == CV_STATUS_OK &&
           result.ticks_advanced == budget;
}

static int check_guest(cv_machine *machine) {
    static const uint16_t addresses[] = {
        0x6080, 0x6081, 0x6082, 0x6083, 0x6084, 0x6085,
        0x6090, 0x6091, 0x6092, 0x60F0, 0x60FF
    };
    static const uint8_t expected[] = {
        0x7F, 0x7F, 0x7F, 0x7F, 2, 0, 2, 0, 0x80, 0x34, 0xA5
    };
    uint8_t actual;
    size_t index;

    for (index = 0; index < sizeof(addresses) / sizeof(addresses[0]); ++index) {
        if (cv_machine_peek_ram(machine, addresses[index], &actual) != CV_STATUS_OK ||
            actual != expected[index]) {
            fprintf(stderr, "guest RAM $%04X expected %02X actual %02X\n",
                    addresses[index], expected[index], actual);
            return fail("coordinated guest scan, NMI, sound or setup marker differed");
        }
    }
    return 1;
}

static int copy_and_check_frame(cv_machine *machine, uint8_t *pixels,
                                cv_video_frame_info *info) {
    static const uint8_t raw[4] = {0x7F, 0x7F, 0x7F, 0x7F};
    uint32_t y;
    uint32_t x;

    if (cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, info) !=
            CV_STATUS_OK ||
        info->width != CV_VIDEO_WIDTH || info->height != CV_VIDEO_HEIGHT ||
        info->row_bytes != CV_VIDEO_ROW_BYTES ||
        info->pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info->format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info->frame_number != UINT64_C(2) ||
        info->completed_at_tick != (uint64_t)REPLAY_EXPECTED_TICKS) {
        return fail("coordinated guest frame metadata did not identify field two");
    }
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t expected = 4;
            if (y < 8 && x < 32) {
                const uint8_t byte = raw[x / 8];
                const uint8_t bit = (uint8_t)((byte >> (7U - (x & 7U))) & 1U);
                expected = bit != 0 ? 2 : 4;
            }
            if (pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                return fail("coordinated guest full-frame pixel oracle differed");
            }
        }
    }
    return 1;
}

static int test_whole_vs_sample_and_field_splits(const char *fixture_path) {
    static const uint64_t split_endpoints[] = {
        74, 75, 150, 43775, 43776, 43777, 59735, 59736,
        59737, 119471, REPLAY_EXPECTED_TICKS
    };
    uint8_t *fixture = NULL;
    cv_machine *whole = NULL;
    cv_machine *split = NULL;
    int16_t *whole_samples = NULL;
    int16_t *block_samples = NULL;
    int16_t *split_samples = NULL;
    uint8_t *whole_pixels = NULL;
    uint8_t *split_pixels = NULL;
    cv_audio_block_info whole_audio;
    cv_video_frame_info whole_video;
    cv_video_frame_info split_video;
    size_t split_sample_count = 0;
    uint64_t previous_tick = 0;
    size_t endpoint_index;
    size_t sample;
    int result = 0;

    if (!read_fixture(fixture_path, &fixture)) goto cleanup;
    whole_samples = (int16_t *)malloc((size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE *
                                      sizeof(*whole_samples));
    block_samples = (int16_t *)malloc((size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE *
                                      sizeof(*block_samples));
    split_samples = (int16_t *)malloc((size_t)REPLAY_EXPECTED_SAMPLES *
                                      sizeof(*split_samples));
    whole_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    split_pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (whole_samples == NULL || block_samples == NULL || split_samples == NULL ||
        whole_pixels == NULL || split_pixels == NULL) {
        fail("could not allocate fixed bounded replay smoke buffers");
        goto cleanup;
    }
    if (!create_av_machine(fixture, &whole) || !create_av_machine(fixture, &split)) {
        fail("could not create fresh coordinated guest pair");
        goto cleanup;
    }
    if (!advance_exact(whole, REPLAY_EXPECTED_TICKS) ||
        cv_machine_copy_audio_block(whole, whole_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &whole_audio) != CV_STATUS_OK ||
        whole_audio.sample_count != REPLAY_EXPECTED_SAMPLES ||
        whole_audio.first_sample_index != 0 || whole_audio.guest_tick_begin != 0 ||
        whole_audio.guest_tick_end != REPLAY_EXPECTED_TICKS || !check_guest(whole) ||
        !copy_and_check_frame(whole, whole_pixels, &whole_video)) {
        fail("whole-budget coordinated guest did not match its RAM/audio/video oracle");
        goto cleanup;
    }

    for (endpoint_index = 0;
         endpoint_index < sizeof(split_endpoints) / sizeof(split_endpoints[0]);
         ++endpoint_index) {
        const uint64_t endpoint = split_endpoints[endpoint_index];
        const uint64_t budget = endpoint - previous_tick;
        cv_audio_block_info block_info;
        if (budget == 0 || !advance_exact(split, budget) ||
            cv_machine_copy_audio_block(split, block_samples,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &block_info) != CV_STATUS_OK ||
            block_info.first_sample_index != split_sample_count ||
            block_info.guest_tick_begin != previous_tick ||
            block_info.guest_tick_end != endpoint ||
            split_sample_count + block_info.sample_count >
                (size_t)REPLAY_EXPECTED_SAMPLES) {
            fail("sample/field boundary split produced invalid audio block metadata");
            goto cleanup;
        }
        memcpy(split_samples + split_sample_count, block_samples,
               (size_t)block_info.sample_count * sizeof(*block_samples));
        split_sample_count += block_info.sample_count;
        previous_tick = endpoint;
    }
    if (split_sample_count != (size_t)REPLAY_EXPECTED_SAMPLES || !check_guest(split) ||
        !copy_and_check_frame(split, split_pixels, &split_video)) {
        fail("split coordinated guest did not reach the same complete semantic result");
        goto cleanup;
    }
    if (whole_video.frame_number != split_video.frame_number ||
        whole_video.completed_at_tick != split_video.completed_at_tick ||
        memcmp(whole_pixels, split_pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
        fail("whole and split guest frame observations diverged");
        goto cleanup;
    }
    for (sample = 0; sample < (size_t)REPLAY_EXPECTED_SAMPLES; ++sample) {
        if (whole_samples[sample] != split_samples[sample]) {
            fprintf(stderr, "replay PCM mismatch at sample %zu: whole=%d split=%d\n",
                    sample, (int)whole_samples[sample], (int)split_samples[sample]);
            fail("whole and split guest PCM streams diverged");
            goto cleanup;
        }
    }
    for (sample = 0; sample < 13; ++sample) {
        if (whole_samples[sample] != sample_values[sample]) {
            fprintf(stderr, "replay literal sample at tick %llu expected %d actual %d\n",
                    (unsigned long long)sample_ticks[sample],
                    (int)sample_values[sample], (int)whole_samples[sample]);
            fail("coordinated guest PCM prefix differed from its independent literal oracle");
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(whole);
    cv_machine_destroy(split);
    free(split_pixels);
    free(whole_pixels);
    free(split_samples);
    free(block_samples);
    free(whole_samples);
    free(fixture);
    return result;
}

static cv_controller_inputs inputs_for_epoch(size_t epoch) {
    cv_controller_inputs inputs;

    memset(&inputs, 0, sizeof(inputs));
    if (epoch == 1) {
        inputs.ports[0].directions = CV_DIRECTION_NORTH;
        inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
        inputs.ports[0].keypad_keys = CV_KEYPAD_1;
        inputs.ports[1].directions = CV_DIRECTION_SOUTH | CV_DIRECTION_WEST;
        inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
        inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;
    } else if (epoch == 2) {
        inputs.ports[0].directions = CV_DIRECTION_NORTH | CV_DIRECTION_EAST;
        inputs.ports[0].fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
        inputs.ports[0].keypad_keys = CV_KEYPAD_0;
        inputs.ports[1].directions = CV_DIRECTION_NORTH | CV_DIRECTION_WEST;
        inputs.ports[1].fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
        inputs.ports[1].keypad_keys = CV_KEYPAD_8;
    }
    return inputs;
}

static uint64_t sample_count_at_tick(uint64_t tick) {
    return tick * UINT64_C(48000) / UINT64_C(3579545);
}

static int advance_and_capture(cv_machine *machine, replay_capture *capture,
                               uint64_t budget) {
    int16_t block[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_advance_result advanced;
    cv_audio_block_info info;
    const uint64_t begin = capture->guest_ticks;
    const uint64_t end = begin + budget;
    const uint64_t expected_count =
        sample_count_at_tick(end) - sample_count_at_tick(begin);

    REQUIRE(budget != 0 && budget <= UINT64_C(1000000),
            "replay segment exceeded the public advance bound");
    REQUIRE(end <= (uint64_t)REPLAY_FINAL_TICK,
            "replay segment exceeded the four-epoch guest bound");
    REQUIRE(cv_machine_advance(machine, budget, &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == budget,
            "machine refused a bounded coordinated replay segment");
    REQUIRE(cv_machine_copy_audio_block(machine, block,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &info) == CV_STATUS_OK,
            "coordinated replay output was unavailable after an accepted advance");
    REQUIRE(info.sample_rate_hz == CV_AUDIO_SAMPLE_RATE_HZ &&
                info.format == CV_AUDIO_FORMAT_S16_MONO && info.reserved == 0 &&
                info.sample_count == expected_count &&
                info.first_sample_index == capture->sample_count &&
                info.guest_tick_begin == begin && info.guest_tick_end == end,
            "replay block metadata did not identify its exact interval and index");
    REQUIRE(info.sample_count <= (uint32_t)(REPLAY_FINAL_SAMPLES - capture->sample_count),
            "replay stream exceeded its fixed 6408-sample destination");
    if (info.sample_count != 0) {
        memcpy(capture->samples + capture->sample_count, block,
               (size_t)info.sample_count * sizeof(*block));
    }
    capture->sample_count += info.sample_count;
    capture->corpus_bytes += (size_t)info.sample_count * sizeof(*block);
    capture->guest_ticks = end;
    return 1;
}

static int check_epoch_semantics(cv_machine *machine, replay_capture *capture,
                                 size_t epoch) {
    static const uint16_t ram_addresses[4] = {0x6080, 0x6081, 0x6082, 0x6083};
    uint8_t actual;
    size_t index;
    uint32_t y;
    uint32_t x;
    const uint8_t expected_scans = (uint8_t)((epoch + 1U) * 2U);
    const uint64_t expected_tick = (uint64_t)(epoch + 1U) * REPLAY_EXPECTED_TICKS;
    const uint64_t expected_frame = (uint64_t)(epoch + 1U) * UINT64_C(2);

    for (index = 0; index < 4; ++index) {
        if (cv_machine_peek_ram(machine, ram_addresses[index], &actual) != CV_STATUS_OK ||
            actual != epoch_inputs[epoch][index]) {
            fprintf(stderr,
                    "epoch %zu RAM $%04X expected %02X actual %02X\n",
                    epoch + 1U, (unsigned int)ram_addresses[index],
                    (unsigned int)epoch_inputs[epoch][index], (unsigned int)actual);
            return fail("guest input RAM did not match the independent epoch oracle");
        }
    }
    if (cv_machine_peek_ram(machine, UINT16_C(0x6084), &actual) != CV_STATUS_OK ||
        actual != expected_scans ||
        cv_machine_peek_ram(machine, UINT16_C(0x6090), &actual) != CV_STATUS_OK ||
        actual != expected_scans ||
        cv_machine_peek_ram(machine, UINT16_C(0x6091), &actual) != CV_STATUS_OK ||
        actual != 0 ||
        cv_machine_peek_ram(machine, UINT16_C(0x6092), &actual) != CV_STATUS_OK ||
        actual != UINT8_C(0x80) ||
        cv_machine_peek_ram(machine, UINT16_C(0x60F0), &actual) != CV_STATUS_OK ||
        actual != UINT8_C(0x34) ||
        cv_machine_peek_ram(machine, UINT16_C(0x60FF), &actual) != CV_STATUS_OK ||
        actual != UINT8_C(0xA5)) {
        return fail("epoch scan/NMI/status or coordinated-guest markers differed");
    }
    if (cv_machine_copy_video_frame(machine, capture->pixels,
                                    CV_VIDEO_PIXEL_BYTES,
                                    &capture->final_video) != CV_STATUS_OK ||
        capture->final_video.frame_number != expected_frame ||
        capture->final_video.completed_at_tick != expected_tick ||
        capture->final_video.width != CV_VIDEO_WIDTH ||
        capture->final_video.height != CV_VIDEO_HEIGHT ||
        capture->final_video.pixel_bytes != CV_VIDEO_PIXEL_BYTES) {
        return fail("epoch frame number or completion tick did not match the guest boundary");
    }
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t expected = UINT8_C(4);
            if (y < 8 && x < 32) {
                const uint8_t raw = epoch_inputs[epoch][x / 8U];
                const uint8_t bit = (uint8_t)((raw >> (7U - (x & 7U))) & 1U);
                expected = bit != 0 ? UINT8_C(2) : UINT8_C(4);
            }
            if (capture->pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                fprintf(stderr,
                        "epoch %zu pixel (%u,%u) expected %u actual %u\n",
                        epoch + 1U, (unsigned int)x, (unsigned int)y,
                        (unsigned int)expected,
                        (unsigned int)capture->pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x]);
                return fail("epoch full-frame Graphics I input pattern oracle differed");
            }
        }
    }
    return 1;
}

static int run_epoch_schedule(const uint8_t *fixture, replay_capture *capture,
                              const uint32_t *offsets, size_t offset_count) {
    cv_machine *machine = NULL;
    size_t epoch;
    int result = 0;

    if (!create_av_machine(fixture, &machine))
        return fail("could not create a fresh machine for the four-epoch replay");
    for (epoch = 0; epoch < REPLAY_EPOCH_COUNT; ++epoch) {
        const cv_controller_inputs inputs = inputs_for_epoch(epoch);
        size_t index;
        if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) {
            fail("could not apply epoch input snapshot at its guest-tick boundary");
            goto cleanup;
        }
        for (index = 0; index < offset_count; ++index) {
            const uint64_t epoch_start = (uint64_t)epoch * REPLAY_EXPECTED_TICKS;
            const uint64_t end = epoch_start + offsets[index];
            if (end <= capture->guest_ticks ||
                !advance_and_capture(machine, capture, end - capture->guest_ticks)) {
                fail("fresh/split replay failed at an explicit temporal partition");
                goto cleanup;
            }
        }
        if (capture->guest_ticks != (uint64_t)(epoch + 1U) * REPLAY_EXPECTED_TICKS ||
            !check_epoch_semantics(machine, capture, epoch)) {
            fail("fresh/split replay did not satisfy all epoch observations");
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int run_interleaved_schedules(const uint8_t *fixture,
                                     replay_capture *left_capture,
                                     replay_capture *right_capture,
                                     const uint32_t *left_offsets,
                                     size_t left_count,
                                     const uint32_t *right_offsets,
                                     size_t right_count) {
    cv_machine *left = NULL;
    cv_machine *right = NULL;
    size_t epoch;
    int result = 0;

    if (!create_av_machine(fixture, &left) || !create_av_machine(fixture, &right)) {
        fail("could not create two independent interleaved replay handles");
        goto cleanup;
    }
    for (epoch = 0; epoch < REPLAY_EPOCH_COUNT; ++epoch) {
        const cv_controller_inputs inputs = inputs_for_epoch(epoch);
        size_t step;
        const size_t steps = left_count > right_count ? left_count : right_count;
        if (cv_machine_set_controller_inputs(left, &inputs) != CV_STATUS_OK ||
            cv_machine_set_controller_inputs(right, &inputs) != CV_STATUS_OK) {
            fail("could not set matching guest-time input snapshots for interleaved handles");
            goto cleanup;
        }
        for (step = 0; step < steps; ++step) {
            const uint64_t epoch_start = (uint64_t)epoch * REPLAY_EXPECTED_TICKS;
            if (step < left_count) {
                const uint64_t end = epoch_start + left_offsets[step];
                if (end <= left_capture->guest_ticks ||
                    !advance_and_capture(left, left_capture,
                                         end - left_capture->guest_ticks)) {
                    fail("left interleaved handle failed at its partition boundary");
                    goto cleanup;
                }
            }
            if (step < right_count) {
                const uint64_t end = epoch_start + right_offsets[step];
                if (end <= right_capture->guest_ticks ||
                    !advance_and_capture(right, right_capture,
                                         end - right_capture->guest_ticks)) {
                    fail("right interleaved handle failed at its partition boundary");
                    goto cleanup;
                }
            }
        }
        if (!check_epoch_semantics(left, left_capture, epoch) ||
            !check_epoch_semantics(right, right_capture, epoch)) {
            fail("interleaved replay handle did not match its independent epoch oracle");
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    cv_machine_destroy(right);
    cv_machine_destroy(left);
    return result;
}

static int verify_full_replay_capture(const replay_capture *capture,
                                      const char *label) {
    size_t index;
    if (capture->guest_ticks != (uint64_t)REPLAY_FINAL_TICK ||
        capture->sample_count != (size_t)REPLAY_FINAL_SAMPLES ||
        capture->corpus_bytes != (size_t)REPLAY_FINAL_SAMPLES * sizeof(int16_t) ||
        capture->corpus_bytes > (size_t)1048576 ||
        capture->final_video.frame_number != UINT64_C(8) ||
        capture->final_video.completed_at_tick != (uint64_t)REPLAY_FINAL_TICK) {
        fprintf(stderr,
                "%s replay tick/sample/corpus/frame bounds were incomplete\n", label);
        return fail("replay run did not satisfy the bounded 6408-sample final observation");
    }
    for (index = 0; index < (size_t)REPLAY_FINAL_SAMPLES; ++index) {
        const uint64_t sample_tick =
            (((uint64_t)index + UINT64_C(1)) * UINT64_C(3579545) + UINT64_C(47999)) /
            UINT64_C(48000);
        int16_t expected = 0;
        if (sample_tick >= UINT64_C(185)) {
            expected = ((sample_tick / UINT64_C(832)) & UINT64_C(1)) != 0
                           ? INT16_C(4096)
                           : -INT16_C(4096);
        }
        if (capture->samples[index] != expected) {
            fprintf(stderr,
                    "%s independent AUDIO_SAMPLE sample=%zu tick=%llu expected=%d actual=%d\n",
                    label, index, (unsigned long long)sample_tick,
                    (int)expected, (int)capture->samples[index]);
            return fail("replay PCM sample disagreed with the literal boot/tone oracle");
        }
    }
    return 1;
}

static int compare_replay_captures(const replay_capture *reference,
                                   const replay_capture *actual,
                                   const char *label) {
    size_t sample;
    if (reference->sample_count != actual->sample_count ||
        reference->guest_ticks != actual->guest_ticks ||
        reference->corpus_bytes != actual->corpus_bytes ||
        reference->final_video.frame_number != actual->final_video.frame_number ||
        reference->final_video.completed_at_tick != actual->final_video.completed_at_tick ||
        memcmp(reference->pixels, actual->pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
        fprintf(stderr, "%s semantic RAM/frame/audio metadata did not match\n", label);
        return fail("partitioned or interleaved replay changed a named semantic result");
    }
    for (sample = 0; sample < reference->sample_count; ++sample) {
        if (reference->samples[sample] != actual->samples[sample]) {
            fprintf(stderr,
                    "%s indexed PCM mismatch at sample %zu: expected %d actual %d\n",
                    label, sample, (int)reference->samples[sample],
                    (int)actual->samples[sample]);
            return fail("partitioned replay changed an indexed PCM sample");
        }
    }
    return 1;
}

static int test_four_epoch_fresh_split_and_interleaved_replay(const char *fixture_path) {
    uint8_t *fixture = NULL;
    replay_capture *captures = NULL;
    uint64_t total_ticks = 0;
    size_t index;
    int result = 0;
    const uint32_t baseline_end[] = {REPLAY_EXPECTED_TICKS};

    if (!read_fixture(fixture_path, &fixture)) return 0;
    captures = (replay_capture *)calloc(5, sizeof(*captures));
    if (captures == NULL) {
        free(fixture);
        return fail("could not allocate five fixed bounded replay captures");
    }
    if (!run_epoch_schedule(fixture, &captures[0], baseline_end, 1) ||
        !run_epoch_schedule(fixture, &captures[1], baseline_end, 1) ||
        !run_epoch_schedule(fixture, &captures[2], split_a,
                            sizeof(split_a) / sizeof(split_a[0])) ||
        !run_interleaved_schedules(fixture, &captures[3], &captures[4],
                                   split_a, sizeof(split_a) / sizeof(split_a[0]),
                                   split_b, sizeof(split_b) / sizeof(split_b[0]))) {
        goto cleanup;
    }
    for (index = 0; index < 5; ++index) {
        total_ticks += captures[index].guest_ticks;
        if (!verify_full_replay_capture(&captures[index], "four-epoch")) goto cleanup;
    }
    if (total_ticks > (uint64_t)REPLAY_MAX_TOTAL_TICKS) {
        fail("aggregate five-run replay exceeded ten million guest ticks");
        goto cleanup;
    }
    if (!compare_replay_captures(&captures[0], &captures[1], "fresh replay") ||
        !compare_replay_captures(&captures[0], &captures[2], "split replay") ||
        !compare_replay_captures(&captures[0], &captures[3], "interleaved handle one") ||
        !compare_replay_captures(&captures[0], &captures[4], "interleaved handle two")) {
        goto cleanup;
    }
    printf("REPLAY_RESULT runs=5 samples_per_run=%zu final_tick=%llu guest_ticks=%llu corpus_bytes=%zu\n",
           captures[0].sample_count,
           (unsigned long long)captures[0].guest_ticks,
           (unsigned long long)total_ticks,
           captures[0].corpus_bytes * 5U);
    result = 1;

cleanup:
    free(captures);
    free(fixture);
    return result;
}

static int audio_info_equal(const cv_audio_block_info *left,
                            const cv_audio_block_info *right) {
    return left->sample_rate_hz == right->sample_rate_hz &&
           left->format == right->format && left->sample_count == right->sample_count &&
           left->reserved == right->reserved &&
           left->first_sample_index == right->first_sample_index &&
           left->guest_tick_begin == right->guest_tick_begin &&
           left->guest_tick_end == right->guest_tick_end;
}

static int test_auxiliary_session_reset_replacement_isolation(const uint8_t *fixture) {
    cv_machine *owner = NULL;
    cv_machine *control = NULL;
    cv_machine *auxiliary = NULL;
    int16_t owner_samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    int16_t copied_samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    int16_t control_samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info owner_info;
    cv_audio_block_info copied_info;
    cv_audio_block_info control_info;
    cv_audio_block_info refused_info;
    int result = 0;

    if (!create_av_machine(fixture, &owner) || !create_av_machine(fixture, &control) ||
        !create_av_machine(fixture, &auxiliary)) {
        fail("could not create lifecycle isolation machine set");
        goto cleanup;
    }
    if (!advance_exact(owner, UINT64_C(1000)) ||
        !advance_exact(control, UINT64_C(1000)) ||
        !advance_exact(auxiliary, UINT64_C(1000)) ||
        cv_machine_copy_audio_block(owner, owner_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &owner_info) != CV_STATUS_OK ||
        cv_machine_copy_audio_block(control, control_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &control_info) != CV_STATUS_OK ||
        !audio_info_equal(&owner_info, &control_info) ||
        memcmp(owner_samples, control_samples,
               (size_t)owner_info.sample_count * sizeof(*owner_samples)) != 0) {
        fail("paired live handles did not start from the same retained audio block");
        goto cleanup;
    }
    memcpy(copied_samples, owner_samples,
           (size_t)owner_info.sample_count * sizeof(*owner_samples));
    copied_info = owner_info;

    if (cv_machine_reset(auxiliary) != CV_STATUS_OK) {
        fail("auxiliary handle reset was refused");
        goto cleanup;
    }
    memset(&refused_info, UINT8_C(0xA5), sizeof(refused_info));
    if (cv_machine_copy_audio_block(auxiliary, control_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &refused_info) != CV_STATUS_AUDIO_NOT_READY) {
        fail("reset auxiliary handle retained its previous audio block");
        goto cleanup;
    }
    if (cv_machine_load_flat_cartridge(
            auxiliary, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK ||
        cv_machine_copy_audio_block(auxiliary, control_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &refused_info) != CV_STATUS_AUDIO_NOT_READY) {
        fail("replacement auxiliary handle did not invalidate audio readiness");
        goto cleanup;
    }
    memset(&owner_info, 0, sizeof(owner_info));
    if (cv_machine_copy_audio_block(owner, control_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &owner_info) != CV_STATUS_OK ||
        !audio_info_equal(&copied_info, &owner_info) ||
        memcmp(copied_samples, control_samples,
               (size_t)owner_info.sample_count * sizeof(*control_samples)) != 0) {
        fail("auxiliary reset/replacement changed another handle's retained audio output");
        goto cleanup;
    }
    if (!advance_exact(owner, UINT64_C(5000)) ||
        !advance_exact(control, UINT64_C(5000)) ||
        cv_machine_copy_audio_block(owner, owner_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &owner_info) != CV_STATUS_OK ||
        cv_machine_copy_audio_block(control, control_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &control_info) != CV_STATUS_OK ||
        !audio_info_equal(&owner_info, &control_info) ||
        memcmp(owner_samples, control_samples,
               (size_t)owner_info.sample_count * sizeof(*owner_samples)) != 0) {
        fail("owner continuation differed after independent auxiliary lifecycle operations");
        goto cleanup;
    }
    result = 1;

cleanup:
    cv_machine_destroy(auxiliary);
    cv_machine_destroy(control);
    cv_machine_destroy(owner);
    return result;
}

static void emit_cpu_byte(uint8_t *cartridge, size_t *position, uint8_t value) {
    cartridge[(*position)++] = value;
}

static int test_real_cpu_wait_crosses_vdp_nmi_boundary(void) {
    static const uint8_t handler[] = {
        UINT8_C(0xDB), UINT8_C(0xA1),             /* IN A,($A1): acknowledge real VDP F */
        UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
        UINT8_C(0x21), UINT8_C(0x81), UINT8_C(0x60), /* LD HL,$6081 */
        UINT8_C(0x34),                             /* INC (HL) */
        UINT8_C(0xED), UINT8_C(0x45)              /* RETN */
    };
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine_config config = {
        CV_PROFILE_BASE_NTSC,
        CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM,
        {NULL, 0}
    };
    cv_machine *machine = NULL;
    size_t position = 0;
    size_t index;
    size_t field;
    bool found_held_nmi_sample = false;
    int result = 0;

    REQUIRE(cartridge != NULL, "could not allocate real VDP/PSG wait guest");
    emit_cpu_byte(cartridge, &position, UINT8_C(0x31)); /* LD SP,$7FFF */
    emit_cpu_byte(cartridge, &position, UINT8_C(0xFF));
    emit_cpu_byte(cartridge, &position, UINT8_C(0x7F));
    for (index = 0; index < sizeof(handler); ++index) {
        emit_cpu_byte(cartridge, &position, UINT8_C(0x3E)); /* LD A,n */
        emit_cpu_byte(cartridge, &position, handler[index]);
        emit_cpu_byte(cartridge, &position, UINT8_C(0x32)); /* LD (nn),A */
        emit_cpu_byte(cartridge, &position, (uint8_t)index);
        emit_cpu_byte(cartridge, &position, UINT8_C(0x60));
    }
    emit_cpu_byte(cartridge, &position, UINT8_C(0x3E)); /* Enable VDP F/NMI. */
    emit_cpu_byte(cartridge, &position, UINT8_C(0x20));
    emit_cpu_byte(cartridge, &position, UINT8_C(0xD3));
    emit_cpu_byte(cartridge, &position, UINT8_C(0xA1));
    emit_cpu_byte(cartridge, &position, UINT8_C(0x3E));
    emit_cpu_byte(cartridge, &position, UINT8_C(0x81));
    emit_cpu_byte(cartridge, &position, UINT8_C(0xD3));
    emit_cpu_byte(cartridge, &position, UINT8_C(0xA1));
    {
        const size_t loop = position;
        const uint16_t guest_loop = (uint16_t)(UINT16_C(0x8000) + loop);
        emit_cpu_byte(cartridge, &position, UINT8_C(0x3E)); /* LD A,$FF */
        emit_cpu_byte(cartridge, &position, UINT8_C(0xFF));
        emit_cpu_byte(cartridge, &position, UINT8_C(0xD3)); /* OUT ($E0),A */
        emit_cpu_byte(cartridge, &position, UINT8_C(0xE0));
        emit_cpu_byte(cartridge, &position, UINT8_C(0xC3)); /* JP loop */
        emit_cpu_byte(cartridge, &position, (uint8_t)guest_loop);
        emit_cpu_byte(cartridge, &position, (uint8_t)(guest_loop >> 8));
    }
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "real VDP/PSG wait guest exceeded the flat cartridge boundary");
    if (cv_machine_create(&config, &machine) != CV_STATUS_OK || machine == NULL) {
        fail("could not create real VDP/PSG wait machine");
        goto cleanup;
    }
    if (cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        fail("could not load real VDP/PSG wait guest");
        goto cleanup;
    }

    for (field = 0; field < 8 && !found_held_nmi_sample; ++field) {
        const uint64_t boundary = UINT64_C(43776) +
                                  (uint64_t)field * UINT64_C(59736);
        const uint64_t trace_start = boundary - UINT64_C(40);
        bool nmi_pending_before_sample = false;
        bool psg_busy_before_sample = false;
        bool held_wait_recorded = false;

        if (machine->guest_ticks < trace_start &&
            !advance_exact(machine, trace_start - machine->guest_ticks)) {
            fail("CPU loop could not reach the bounded VDP trace window");
            goto cleanup;
        }
        cv_test_reset_observations(machine);
        while (machine->guest_ticks < boundary + UINT64_C(101)) {
            const uint64_t sampled_tick = machine->guest_ticks + UINT64_C(1);
            if (sampled_tick == boundary + UINT64_C(1)) {
                /* cv_machine_advance invokes cv_cpu_tick before this T-state's VDP edge. */
                nmi_pending_before_sample = cv_vdp_nmi_pending(machine);
                psg_busy_before_sample = cv_psg_busy(machine);
            }
            if (!advance_exact(machine, 1)) {
                fail("CPU/VDP/PSG did not advance one traced T-state");
                goto cleanup;
            }
        }
        for (index = 0; index < machine->test_wait_trace_count; ++index) {
            const cv_test_wait_event *event = &machine->test_wait_trace[index];
            if (event->guest_tick == boundary + UINT64_C(1) &&
                event->psg_busy_edges != 0 && (event->pins & Z80_WAIT) != 0) {
                held_wait_recorded = true;
                break;
            }
        }
        if (nmi_pending_before_sample && psg_busy_before_sample && held_wait_recorded &&
            machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] != 0 &&
            !machine->test_wait_trace_overflow && !machine->test_bus_trace_overflow) {
            found_held_nmi_sample = true;
        }

        /* Give the real NMI handler time to read status and return before the next field. */
        if (machine->guest_ticks < boundary + UINT64_C(1200) &&
            !advance_exact(machine, boundary + UINT64_C(1200) - machine->guest_ticks)) {
            fail("real VDP NMI handler could not complete its bounded acknowledgement route");
            goto cleanup;
        }
        if (found_held_nmi_sample) {
            uint8_t status = 0;
            uint8_t count = 0;
            REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6080), &status) == CV_STATUS_OK &&
                        status == UINT8_C(0x80) &&
                        cv_machine_peek_ram(machine, UINT16_C(0x6081), &count) == CV_STATUS_OK &&
                        count != 0,
                    "real VDP NMI did not reach and return from its RAM status handler");
        }
    }
    REQUIRE(found_held_nmi_sample,
            "no held real CPU PSG write overlapped the next CPU sample of a real VDP NMI");
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(cartridge);
    return result;
}

/* ------------------------------------------------------------------------- */
/* Save-state future-output oracle and runtime must-fail controls            */
/* ------------------------------------------------------------------------- */

enum {
    ORACLE_FUTURE_CHUNK = 1000,
    ORACLE_PROBE_BASE = 2000,
    ORACLE_BUS_PROBE_BASE = 0,
    ORACLE_PROBE_LIMIT = 100000,
    ORACLE_BEFORE_FIRST_FIELD_TICK = 30000,
    ORACLE_FIRST_COMPLETED_FIELD_TICK = 59736,
    ORACLE_SECOND_EPOCH_TICK = 150000
};

enum {
    ORACLE_BLOCK_CPU = 0,
    ORACLE_BLOCK_RAM,
    ORACLE_BLOCK_BUS,
    ORACLE_BLOCK_VDP,
    ORACLE_BLOCK_PSG,
    ORACLE_BLOCK_INPUT
};

enum {
    ORACLE_CPU_STEP_FIELD = 0,
    ORACLE_CPU_IFF1_FIELD = 23
};

enum {
    ORACLE_BUS_PINS_FIELD = 0
};

enum {
    ORACLE_VDP_COMPLETED_FRAME_FIELD = 16
};

enum {
    ORACLE_PSG_SAMPLE_INDEX_FIELD = 12,
    ORACLE_PSG_BLOCK_SAMPLE_COUNT_FIELD = 14
};

enum {
    ORACLE_INPUT_P0_KEYPAD_FIELD = 2
};

#define ORACLE_COUNT_ONE(type, name, count) + 1
enum {
    ORACLE_CPU_FIELD_COUNT = 0 CV_MACHINE_CPU_FIELDS(ORACLE_COUNT_ONE),
    ORACLE_BUS_FIELD_COUNT = 0 CV_MACHINE_BUS_FIELDS(ORACLE_COUNT_ONE),
    ORACLE_VDP_FIELD_COUNT = 0 CV_MACHINE_VDP_FIELDS(ORACLE_COUNT_ONE),
    ORACLE_PSG_FIELD_COUNT = 0 CV_MACHINE_PSG_FIELDS(ORACLE_COUNT_ONE),
    ORACLE_INPUT_FIELD_COUNT = 0 CV_MACHINE_INPUT_FIELDS(ORACLE_COUNT_ONE)
};
#undef ORACLE_COUNT_ONE

typedef struct oracle_observation {
    int video_ready;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info video;
    int audio_ready;
    int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info audio;
    uint8_t ram[CV_RAM_SIZE_BYTES];
    uint64_t guest_ticks;
} oracle_observation;

typedef int (*oracle_tick_predicate)(const cv_machine *machine);

static uint32_t oracle_read_u32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0]) |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static uint64_t oracle_read_u64(const uint8_t *bytes) {
    uint64_t value = 0;
    unsigned int index;
    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8u);
    }
    return value;
}

static void oracle_write_u16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)(value & UINT16_C(0x00FF));
    bytes[1] = (uint8_t)((value >> 8) & UINT16_C(0x00FF));
}

static void oracle_write_u32(uint8_t *bytes, uint32_t value) {
    bytes[0] = (uint8_t)(value & UINT32_C(0x000000FF));
    bytes[1] = (uint8_t)((value >> 8) & UINT32_C(0x000000FF));
    bytes[2] = (uint8_t)((value >> 16) & UINT32_C(0x000000FF));
    bytes[3] = (uint8_t)((value >> 24) & UINT32_C(0x000000FF));
}

static void oracle_write_u64(uint8_t *bytes, uint64_t value) {
    unsigned int index;
    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)((value >> (index * 8u)) & UINT64_C(0xFF));
    }
}

static size_t oracle_skip_fields(const uint8_t *buffer, size_t cursor, size_t field_count) {
    size_t index;
    for (index = 0; index < field_count; ++index) {
        cursor += 4 + (size_t)oracle_read_u32(buffer + cursor);
    }
    return cursor;
}

static size_t oracle_block_offset(const uint8_t *buffer, int block) {
    size_t cursor = (size_t)CV_MACHINE_STATE_HEADER_SIZE +
                    (size_t)CV_MACHINE_STATE_IDENTITY_SIZE;
    if (block > ORACLE_BLOCK_CPU) {
        cursor = oracle_skip_fields(buffer, cursor, (size_t)ORACLE_CPU_FIELD_COUNT);
    }
    if (block > ORACLE_BLOCK_RAM) {
        cursor = oracle_skip_fields(buffer, cursor, 1);
    }
    if (block > ORACLE_BLOCK_BUS) {
        cursor = oracle_skip_fields(buffer, cursor, (size_t)ORACLE_BUS_FIELD_COUNT);
    }
    if (block > ORACLE_BLOCK_VDP) {
        cursor = oracle_skip_fields(buffer, cursor, (size_t)ORACLE_VDP_FIELD_COUNT);
    }
    if (block > ORACLE_BLOCK_PSG) {
        cursor = oracle_skip_fields(buffer, cursor, (size_t)ORACLE_PSG_FIELD_COUNT);
    }
    return cursor;
}

static size_t oracle_field_value_offset(const uint8_t *buffer, int block,
                                        size_t field_index) {
    size_t cursor = oracle_block_offset(buffer, block);
    size_t index;
    for (index = 0; index < field_index; ++index) {
        cursor += 4 + (size_t)oracle_read_u32(buffer + cursor);
    }
    return cursor + 4;
}

static uint32_t oracle_crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
    size_t index;
    unsigned int bit;
    for (index = 0; index < size; ++index) {
        crc ^= (uint32_t)data[index];
        for (bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^
                  (UINT32_C(0xEDB88320) & (uint32_t)(0u - (crc & UINT32_C(1))));
        }
    }
    return crc;
}

static void recompute_state_crc(uint8_t *buffer, size_t length) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    crc = oracle_crc32_update(crc, buffer, (size_t)CV_MACHINE_STATE_CRC_OFFSET);
    crc = oracle_crc32_update(crc, buffer + CV_MACHINE_STATE_HEADER_SIZE,
                              length - (size_t)CV_MACHINE_STATE_HEADER_SIZE);
    oracle_write_u32(buffer + CV_MACHINE_STATE_CRC_OFFSET, crc ^ UINT32_C(0xFFFFFFFF));
}

static int advance_to(cv_machine *machine, uint64_t target) {
    while (machine->guest_ticks < target) {
        const uint64_t epoch = machine->guest_ticks / (uint64_t)REPLAY_EXPECTED_TICKS;
        const uint64_t boundary = (epoch + 1) * (uint64_t)REPLAY_EXPECTED_TICKS;
        const uint64_t stop = target < boundary ? target : boundary;
        if (stop > machine->guest_ticks &&
            !advance_exact(machine, stop - machine->guest_ticks)) {
            return 0;
        }
        if (machine->guest_ticks == boundary && machine->guest_ticks < target) {
            const size_t next_epoch =
                (size_t)(machine->guest_ticks / (uint64_t)REPLAY_EXPECTED_TICKS);
            const cv_controller_inputs inputs = inputs_for_epoch(next_epoch);
            if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) {
                return 0;
            }
        }
    }
    return 1;
}

static int oracle_pred_instruction_boundary(const cv_machine *machine) {
    return machine->cpu.step == 0;
}

/* The final micro-step of many instructions is a bare _fetch() and is
   behaviorally equivalent to step 0, so target the M1 T2 micro-step, which is
   a genuine mid-instruction state for every opcode fetch. The value is
   Z80_M1_T2 in the pinned third_party/chips/z80.h decoder. */
enum { ORACLE_MID_INSTRUCTION_STEP = 1706 };

static int oracle_pred_mid_instruction(const cv_machine *machine) {
    return machine->cpu.step == (uint16_t)ORACLE_MID_INSTRUCTION_STEP;
}

static int oracle_pred_bus_active(const cv_machine *machine) {
    return machine->bus_cycle_active;
}

static int oracle_pred_mid_field(const cv_machine *machine) {
    return machine->vdp.raster_line != 0 && machine->vdp.raster_dot != 0;
}

static int find_named_tick(const uint8_t *fixture, uint64_t base,
                           oracle_tick_predicate predicate, uint64_t *out_tick) {
    cv_machine *machine = NULL;
    int found = 0;

    if (!create_av_machine(fixture, &machine)) {
        return fail("could not create a named-tick probe machine");
    }
    if (!advance_to(machine, base)) {
        fail("could not advance the named-tick probe machine");
        goto cleanup;
    }
    while (machine->guest_ticks < (uint64_t)ORACLE_PROBE_LIMIT) {
        if (predicate(machine)) {
            *out_tick = machine->guest_ticks;
            found = 1;
            break;
        }
        if (!advance_exact(machine, 1)) {
            fail("could not step the named-tick probe machine");
            break;
        }
    }
    if (!found) fail("could not find the requested named tick");

cleanup:
    cv_machine_destroy(machine);
    return found;
}

static void capture_observation(cv_machine *machine, oracle_observation *observation) {
    observation->video_ready =
        cv_machine_copy_video_frame(machine, observation->pixels, CV_VIDEO_PIXEL_BYTES,
                                    &observation->video) == CV_STATUS_OK;
    observation->audio_ready =
        cv_machine_copy_audio_block(machine, observation->samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &observation->audio) == CV_STATUS_OK;
    memcpy(observation->ram, machine->ram, (size_t)CV_RAM_SIZE_BYTES);
    observation->guest_ticks = machine->guest_ticks;
}

static int observations_equal(const oracle_observation *left,
                              const oracle_observation *right) {
    if (left->audio_ready != right->audio_ready) return 0;
    if (left->audio_ready) {
        if (!audio_info_equal(&left->audio, &right->audio)) return 0;
        if (left->audio.sample_count != right->audio.sample_count) return 0;
        if (left->audio.sample_count != 0 &&
            memcmp(left->samples, right->samples,
                   (size_t)left->audio.sample_count * sizeof(int16_t)) != 0) {
            return 0;
        }
    }
    /* The stale pre-save epoch is intentionally absent from the loaded machine,
       so a video comparison is meaningful only once both sides are ready. */
    if (left->video_ready && right->video_ready) {
        if (left->video.frame_number != right->video.frame_number ||
            left->video.completed_at_tick != right->video.completed_at_tick ||
            left->video.width != right->video.width ||
            left->video.height != right->video.height ||
            left->video.row_bytes != right->video.row_bytes ||
            left->video.pixel_bytes != right->video.pixel_bytes ||
            left->video.format != right->video.format ||
            memcmp(left->pixels, right->pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
            return 0;
        }
    }
    if (memcmp(left->ram, right->ram, (size_t)CV_RAM_SIZE_BYTES) != 0) return 0;
    return left->guest_ticks == right->guest_ticks;
}

static int run_oracle_case(const uint8_t *fixture, uint64_t tick, uint64_t anchor,
                           size_t epoch, int reset_before_load, const char *label) {
    cv_machine *a = NULL;
    cv_machine *b = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t written = 0;
    uint64_t now;
    int result = 0;
    oracle_observation observation_a;
    oracle_observation observation_b;

    if (!create_av_machine(fixture, &a)) {
        fprintf(stderr, "%s: could not create machine A\n", label);
        return fail("could not create the oracle source machine");
    }
    if (!advance_to(a, tick)) {
        fprintf(stderr, "%s: could not advance A to tick %llu\n",
                label, (unsigned long long)tick);
        goto cleanup;
    }
    if (cv_machine_get_state_size(a, &state_size) != CV_STATUS_OK || state_size == 0) {
        fprintf(stderr, "%s: the state size was not reported\n", label);
        goto cleanup;
    }
    state = (uint8_t *)malloc(state_size);
    if (state == NULL) {
        fprintf(stderr, "%s: could not allocate the state buffer\n", label);
        goto cleanup;
    }
    if (cv_machine_save_state(a, state, state_size, &written) != CV_STATUS_OK ||
        written != state_size) {
        fprintf(stderr, "%s: save did not write the reported size\n", label);
        goto cleanup;
    }

    if (!create_av_machine(fixture, &b)) {
        fprintf(stderr, "%s: could not create machine B\n", label);
        goto cleanup;
    }
    if (reset_before_load) {
        if (!advance_exact(b, 5000) || cv_machine_reset(b) != CV_STATUS_OK) {
            fprintf(stderr, "%s: could not reset machine B before load\n", label);
            goto cleanup;
        }
    }
    if (cv_machine_load_state(b, state, written) != CV_STATUS_OK) {
        fprintf(stderr, "%s: load refused a state from an identical machine\n", label);
        goto cleanup;
    }
    {
        uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
        int16_t samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
        cv_video_frame_info video;
        cv_audio_block_info audio;
        if (cv_machine_copy_video_frame(b, pixels, CV_VIDEO_PIXEL_BYTES, &video) !=
                CV_STATUS_VIDEO_NOT_READY ||
            cv_machine_copy_audio_block(b, samples, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &audio) != CV_STATUS_AUDIO_NOT_READY) {
            fprintf(stderr, "%s: post-load output was not NOT_READY\n", label);
            goto cleanup;
        }
    }

    now = tick;
    while (now < anchor) {
        uint64_t step = anchor - now;
        if (step > (uint64_t)ORACLE_FUTURE_CHUNK) step = (uint64_t)ORACLE_FUTURE_CHUNK;
        if (!advance_exact(a, step) || !advance_exact(b, step)) {
            fprintf(stderr, "%s: a future advance was refused\n", label);
            goto cleanup;
        }
        now += step;
        capture_observation(a, &observation_a);
        capture_observation(b, &observation_b);
        if (!observations_equal(&observation_a, &observation_b)) {
            fprintf(stderr, "%s: the loaded future diverged at tick %llu\n",
                    label, (unsigned long long)now);
            goto cleanup;
        }
    }

    {
        replay_capture capture_a;
        replay_capture capture_b;
        memset(&capture_a, 0, sizeof(capture_a));
        memset(&capture_b, 0, sizeof(capture_b));
        if (!check_epoch_semantics(a, &capture_a, epoch) ||
            !check_epoch_semantics(b, &capture_b, epoch)) {
            fprintf(stderr, "%s: the future endpoint did not match the independent oracle\n",
                    label);
            goto cleanup;
        }
        if (capture_a.final_video.frame_number != capture_b.final_video.frame_number ||
            capture_a.final_video.completed_at_tick != capture_b.final_video.completed_at_tick ||
            memcmp(capture_a.pixels, capture_b.pixels, CV_VIDEO_PIXEL_BYTES) != 0) {
            fprintf(stderr, "%s: A and B anchor frames differed\n", label);
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    free(state);
    cv_machine_destroy(a);
    cv_machine_destroy(b);
    return result;
}

static int test_future_output_oracle(const char *fixture_path) {
    static const uint32_t baseline_end[] = {REPLAY_EXPECTED_TICKS};
    uint8_t *fixture = NULL;
    replay_capture *baseline = NULL;
    uint64_t tick = 0;
    size_t index;
    int result = 0;

    if (!read_fixture(fixture_path, &fixture)) return 0;

    /* Part A: an uninterrupted machine's full reset-relative timeline against
       the independent PCM and epoch-frame literals. */
    baseline = (replay_capture *)calloc(1, sizeof(*baseline));
    if (baseline == NULL) {
        free(fixture);
        return fail("could not allocate the independent timeline capture");
    }
    if (!run_epoch_schedule(fixture, baseline, baseline_end, 1) ||
        !verify_full_replay_capture(baseline, "oracle")) {
        fail("the reset-relative independent timeline did not match its literals");
        goto cleanup;
    }
    for (index = 0; index < 13; ++index) {
        if (baseline->samples[index] != sample_values[index]) {
            fprintf(stderr, "oracle literal sample at tick %llu expected %d actual %d\n",
                    (unsigned long long)sample_ticks[index],
                    (int)sample_values[index], (int)baseline->samples[index]);
            fail("the reset-relative PCM prefix differed from its independent literal");
            goto cleanup;
        }
    }

    /* Part B: named-tick B-versus-A futures anchored at the next independent
       epoch boundary (or the sample-tick literal for early ticks). */
    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_instruction_boundary,
                         &tick) ||
        !run_oracle_case(fixture, tick, REPLAY_EXPECTED_TICKS, 0, 0,
                         "instruction boundary")) {
        goto cleanup;
    }
    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_mid_instruction, &tick) ||
        !run_oracle_case(fixture, tick, REPLAY_EXPECTED_TICKS, 0, 0,
                         "mid-instruction")) {
        goto cleanup;
    }
    if (!find_named_tick(fixture, ORACLE_BUS_PROBE_BASE, oracle_pred_bus_active, &tick) ||
        !run_oracle_case(fixture, tick, REPLAY_EXPECTED_TICKS, 0, 0,
                         "mid-bus-cycle")) {
        goto cleanup;
    }
    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_mid_field, &tick) ||
        !run_oracle_case(fixture, tick, REPLAY_EXPECTED_TICKS, 0, 0, "mid-field")) {
        goto cleanup;
    }
    if (!run_oracle_case(fixture, ORACLE_FIRST_COMPLETED_FIELD_TICK,
                         REPLAY_EXPECTED_TICKS, 0, 0, "published output epoch")) {
        goto cleanup;
    }
    if (!run_oracle_case(fixture, ORACLE_BEFORE_FIRST_FIELD_TICK,
                         REPLAY_EXPECTED_TICKS, 0, 0,
                         "before first completed field")) {
        goto cleanup;
    }
    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_instruction_boundary,
                         &tick) ||
        !run_oracle_case(fixture, tick, REPLAY_EXPECTED_TICKS, 0, 1, "after reset")) {
        goto cleanup;
    }
    if (!run_oracle_case(fixture, ORACLE_SECOND_EPOCH_TICK,
                         (uint64_t)2 * REPLAY_EXPECTED_TICKS, 1, 0,
                         "second-epoch mid-field")) {
        goto cleanup;
    }
    result = 1;

cleanup:
    free(baseline);
    free(fixture);
    return result;
}

static int test_rewind_loop(const uint8_t *fixture) {
    cv_machine *a = NULL;
    cv_machine *b = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t written = 0;
    uint64_t tick = 0;
    uint64_t anchor = (uint64_t)REPLAY_EXPECTED_TICKS;
    oracle_observation reference;
    oracle_observation restored;
    int cycle;
    int result = 0;

    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_mid_field, &tick)) {
        return 0;
    }
    if (!create_av_machine(fixture, &a) || !advance_to(a, tick)) {
        fail("could not prepare the rewind reference machine");
        goto cleanup;
    }
    if (cv_machine_get_state_size(a, &state_size) != CV_STATUS_OK || state_size == 0) {
        fail("the rewind state size was not reported");
        goto cleanup;
    }
    state = (uint8_t *)malloc(state_size);
    if (state == NULL) {
        fail("could not allocate the rewind state buffer");
        goto cleanup;
    }
    if (cv_machine_save_state(a, state, state_size, &written) != CV_STATUS_OK ||
        written != state_size) {
        fail("the rewind reference save did not write the reported size");
        goto cleanup;
    }
    if (!advance_exact(a, anchor - tick)) {
        fail("the rewind reference could not reach the anchor");
        goto cleanup;
    }
    capture_observation(a, &reference);

    if (!create_av_machine(fixture, &b)) {
        fail("could not create the rewind destination machine");
        goto cleanup;
    }
    for (cycle = 0; cycle < 3; ++cycle) {
        if (cv_machine_load_state(b, state, written) != CV_STATUS_OK) {
            fail("the rewind loop refused a valid state");
            goto cleanup;
        }
        if (!advance_exact(b, anchor - tick)) {
            fail("the rewind destination could not reach the anchor");
            goto cleanup;
        }
        capture_observation(b, &restored);
        if (!observations_equal(&reference, &restored)) {
            fprintf(stderr, "rewind cycle %d diverged at tick %llu\n", cycle,
                    (unsigned long long)anchor);
            fail("a repeated save/load cycle did not reproduce the same future");
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    free(state);
    cv_machine_destroy(a);
    cv_machine_destroy(b);
    return result;
}

static int export_state_to(const cv_machine *machine, uint8_t *buffer, size_t size) {
    size_t written = 0;
    return cv_machine_save_state(machine, buffer, size, &written) == CV_STATUS_OK &&
           written == size;
}

static int require_future_divergence(cv_machine *reference, cv_machine *mutated,
                                     uint64_t start, uint64_t end, const char *label) {
    uint64_t now = start;
    oracle_observation observation_a;
    oracle_observation observation_b;

    while (now < end) {
        uint64_t step = end - now;
        if (step > (uint64_t)ORACLE_FUTURE_CHUNK) step = (uint64_t)ORACLE_FUTURE_CHUNK;
        if (!advance_exact(reference, step) || !advance_exact(mutated, step)) {
            fprintf(stderr, "control %s: a future advance was refused\n", label);
            return 0;
        }
        now += step;
        capture_observation(reference, &observation_a);
        capture_observation(mutated, &observation_b);
        if (!observations_equal(&observation_a, &observation_b)) return 1;
    }
    fprintf(stderr, "control %s: the mutated future never diverged\n", label);
    return 0;
}

static int test_future_output_controls(const char *fixture_path) {
    uint8_t *fixture = NULL;
    cv_machine *reference = NULL;
    cv_machine *mutated = NULL;
    cv_machine *live = NULL;
    uint8_t *valid = NULL;
    uint8_t *candidate = NULL;
    size_t size = 0;
    size_t written = 0;
    uint64_t tick = 0;
    size_t cpu_step_off;
    size_t cpu_iff1_off;
    size_t bus_pins_off;
    size_t vdp_frame_off;
    size_t psg_sample_index_off;
    size_t input_keypad_off;
    const size_t identity = (size_t)CV_MACHINE_STATE_IDENTITY_OFFSET;
    int result = 0;

    if (!read_fixture(fixture_path, &fixture)) return 0;
    if (!create_av_machine(fixture, &reference) ||
        cv_machine_get_state_size(reference, &size) != CV_STATUS_OK || size == 0) {
        fail("could not size the future-output control state");
        goto cleanup;
    }
    cv_machine_destroy(reference);
    reference = NULL;
    valid = (uint8_t *)malloc(size);
    candidate = (uint8_t *)malloc(size);
    if (valid == NULL || candidate == NULL) {
        fail("could not allocate the future-output control buffers");
        goto cleanup;
    }
    if (!create_av_machine(fixture, &live)) {
        fail("could not create the live control machine");
        goto cleanup;
    }

    /* CPU continuation: zero step/iff1 mid-instruction. */
    if (!find_named_tick(fixture, ORACLE_PROBE_BASE, oracle_pred_mid_instruction, &tick) ||
        !create_av_machine(fixture, &reference) || !advance_to(reference, tick) ||
        cv_machine_save_state(reference, valid, size, &written) != CV_STATUS_OK ||
        written != size) {
        fail("could not prepare the CPU continuation control");
        goto cleanup;
    }
    cpu_step_off = oracle_field_value_offset(valid, ORACLE_BLOCK_CPU, ORACLE_CPU_STEP_FIELD);
    cpu_iff1_off = oracle_field_value_offset(valid, ORACLE_BLOCK_CPU, ORACLE_CPU_IFF1_FIELD);
    memcpy(candidate, valid, size);
    oracle_write_u16(candidate + cpu_step_off, UINT16_C(0));
    candidate[cpu_iff1_off] = UINT8_C(0);
    recompute_state_crc(candidate, size);
    if (!create_av_machine(fixture, &mutated) ||
        cv_machine_load_state(mutated, candidate, size) != CV_STATUS_OK) {
        fail("the CPU continuation control state was refused");
        goto cleanup;
    }
    if (!require_future_divergence(reference, mutated, tick,
                                   (uint64_t)REPLAY_EXPECTED_TICKS, "cpu.step")) {
        goto cleanup;
    }
    cv_machine_destroy(mutated);
    mutated = NULL;
    cv_machine_destroy(reference);
    reference = NULL;

    /* Bus continuation: drop the serialized bus/CPU pin state at a mid-bus
       tick. `bus_cycle_active` is a one-tick latch in this cycle-stepped
       model (z80_tick masks control pins on a hold), so it is not observable;
       `pins` carries the read data and address into the next tick and is the
       load-bearing continuation field. */
    if (!find_named_tick(fixture, ORACLE_BUS_PROBE_BASE, oracle_pred_bus_active, &tick) ||
        !create_av_machine(fixture, &reference) || !advance_to(reference, tick) ||
        cv_machine_save_state(reference, valid, size, &written) != CV_STATUS_OK ||
        written != size) {
        fail("could not prepare the bus continuation control");
        goto cleanup;
    }
    bus_pins_off = oracle_field_value_offset(valid, ORACLE_BLOCK_BUS,
                                               ORACLE_BUS_PINS_FIELD);
    memcpy(candidate, valid, size);
    oracle_write_u64(candidate + bus_pins_off, UINT64_C(0));
    recompute_state_crc(candidate, size);
    if (!create_av_machine(fixture, &mutated) ||
        cv_machine_load_state(mutated, candidate, size) != CV_STATUS_OK) {
        fail("the bus continuation control state was refused");
        goto cleanup;
    }
    if (!require_future_divergence(reference, mutated, tick,
                                   (uint64_t)REPLAY_EXPECTED_TICKS, "bus.pins")) {
        goto cleanup;
    }
    cv_machine_destroy(mutated);
    mutated = NULL;
    cv_machine_destroy(reference);
    reference = NULL;

    /* Output epoch: perturb completed_frame_number and require the next
       published frame number to diverge. */
    tick = (uint64_t)ORACLE_FIRST_COMPLETED_FIELD_TICK;
    if (!create_av_machine(fixture, &reference) || !advance_to(reference, tick) ||
        cv_machine_save_state(reference, valid, size, &written) != CV_STATUS_OK ||
        written != size) {
        fail("could not prepare the frame-number control");
        goto cleanup;
    }
    vdp_frame_off = oracle_field_value_offset(valid, ORACLE_BLOCK_VDP,
                                              ORACLE_VDP_COMPLETED_FRAME_FIELD);
    memcpy(candidate, valid, size);
    oracle_write_u64(candidate + vdp_frame_off,
                     oracle_read_u64(valid + vdp_frame_off) + UINT64_C(1));
    recompute_state_crc(candidate, size);
    if (!create_av_machine(fixture, &mutated) ||
        cv_machine_load_state(mutated, candidate, size) != CV_STATUS_OK) {
        fail("the frame-number control state was refused");
        goto cleanup;
    }
    if (!advance_exact(reference, (uint64_t)REPLAY_EXPECTED_TICKS - tick) ||
        !advance_exact(mutated, (uint64_t)REPLAY_EXPECTED_TICKS - tick)) {
        fail("the frame-number control could not reach the next field");
        goto cleanup;
    }
    {
        uint8_t pixels_a[CV_VIDEO_PIXEL_BYTES];
        uint8_t pixels_b[CV_VIDEO_PIXEL_BYTES];
        cv_video_frame_info info_a;
        cv_video_frame_info info_b;
        if (cv_machine_copy_video_frame(reference, pixels_a, CV_VIDEO_PIXEL_BYTES, &info_a) !=
                CV_STATUS_OK ||
            cv_machine_copy_video_frame(mutated, pixels_b, CV_VIDEO_PIXEL_BYTES, &info_b) !=
                CV_STATUS_OK) {
            fail("the frame-number control did not publish a next frame");
            goto cleanup;
        }
        if (info_a.frame_number == info_b.frame_number) {
            fprintf(stderr,
                    "control vdp.completed_frame_number: next frame numbers did not diverge\n");
            goto cleanup;
        }
    }
    cv_machine_destroy(mutated);
    mutated = NULL;
    cv_machine_destroy(reference);
    reference = NULL;

    /* Output epoch: perturb sample_index and require the next audio block's
       first_sample_index to diverge. */
    tick = (uint64_t)ORACLE_PROBE_BASE;
    if (!create_av_machine(fixture, &reference) || !advance_to(reference, tick) ||
        cv_machine_save_state(reference, valid, size, &written) != CV_STATUS_OK ||
        written != size) {
        fail("could not prepare the sample-index control");
        goto cleanup;
    }
    psg_sample_index_off = oracle_field_value_offset(valid, ORACLE_BLOCK_PSG,
                                                     ORACLE_PSG_SAMPLE_INDEX_FIELD);
    memcpy(candidate, valid, size);
    oracle_write_u64(candidate + psg_sample_index_off,
                     oracle_read_u64(valid + psg_sample_index_off) + UINT64_C(1));
    recompute_state_crc(candidate, size);
    if (!create_av_machine(fixture, &mutated) ||
        cv_machine_load_state(mutated, candidate, size) != CV_STATUS_OK) {
        fail("the sample-index control state was refused");
        goto cleanup;
    }
    if (!advance_exact(reference, 2000) || !advance_exact(mutated, 2000)) {
        fail("the sample-index control could not advance");
        goto cleanup;
    }
    {
        int16_t samples_a[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
        int16_t samples_b[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
        cv_audio_block_info info_a;
        cv_audio_block_info info_b;
        if (cv_machine_copy_audio_block(reference, samples_a, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &info_a) != CV_STATUS_OK ||
            cv_machine_copy_audio_block(mutated, samples_b, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &info_b) != CV_STATUS_OK) {
            fail("the sample-index control did not publish a next block");
            goto cleanup;
        }
        if (info_a.first_sample_index == info_b.first_sample_index) {
            fprintf(stderr,
                    "control psg.sample_index: next first_sample_index did not diverge\n");
            goto cleanup;
        }
    }
    cv_machine_destroy(mutated);
    mutated = NULL;
    cv_machine_destroy(reference);
    reference = NULL;

    /* Identity corruption must be refused as a mismatch before CRC. */
    if (!create_av_machine(fixture, &reference) || !advance_to(reference, ORACLE_PROBE_BASE) ||
        cv_machine_save_state(reference, valid, size, &written) != CV_STATUS_OK ||
        written != size) {
        fail("could not prepare the identity control");
        goto cleanup;
    }
    memcpy(candidate, valid, size);
    oracle_write_u64(candidate + identity + 16,
                     oracle_read_u64(valid + identity + 16) ^ UINT64_C(1));
    if (cv_machine_load_state(live, candidate, size) != CV_STATUS_STATE_MISMATCH) {
        fail("control identity: a corrupted identity was not refused as a mismatch");
        goto cleanup;
    }

    /* A payload byte without a CRC update must be refused as invalid. */
    memcpy(candidate, valid, size);
    candidate[oracle_field_value_offset(valid, ORACLE_BLOCK_RAM, 0)] ^= UINT8_C(0xFF);
    if (cv_machine_load_state(live, candidate, size) != CV_STATUS_STATE_INVALID) {
        fail("control crc: a payload mutation without a CRC update was not refused");
        goto cleanup;
    }

    /* A later invalid field must leave the live machine byte-identical. */
    if (!export_state_to(live, valid, size)) {
        fail("could not export the live machine before the invalid-field control");
        goto cleanup;
    }
    input_keypad_off = oracle_field_value_offset(valid, ORACLE_BLOCK_INPUT,
                                                 ORACLE_INPUT_P0_KEYPAD_FIELD);
    memcpy(candidate, valid, size);
    oracle_write_u16(candidate + input_keypad_off,
                     (uint16_t)(CV_KEYPAD_0 | CV_KEYPAD_1));
    recompute_state_crc(candidate, size);
    if (cv_machine_load_state(live, candidate, size) != CV_STATUS_STATE_INVALID) {
        fail("control later_field: an invalid later field was not refused");
        goto cleanup;
    }
    if (!export_state_to(live, candidate, size) || memcmp(candidate, valid, size) != 0) {
        fail("control later_field: the refusal mutated the live machine");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(valid);
    free(candidate);
    cv_machine_destroy(reference);
    cv_machine_destroy(mutated);
    cv_machine_destroy(live);
    free(fixture);
    return result;
}

int main(int argc, char **argv) {
    if (argc != 2) return fail("expected the generated coordinated av.bin path");
    if (!test_whole_vs_sample_and_field_splits(argv[1])) return 1;
    if (!test_four_epoch_fresh_split_and_interleaved_replay(argv[1])) return 1;
    {
        uint8_t *fixture = NULL;
        if (!read_fixture(argv[1], &fixture)) return 1;
        if (!test_auxiliary_session_reset_replacement_isolation(fixture)) {
            free(fixture);
            return 1;
        }
        free(fixture);
    }
    if (!test_real_cpu_wait_crosses_vdp_nmi_boundary()) return 1;
    if (!test_future_output_oracle(argv[1])) return 1;
    {
        uint8_t *fixture = NULL;
        if (!read_fixture(argv[1], &fixture)) return 1;
        if (!test_rewind_loop(fixture)) {
            free(fixture);
            return 1;
        }
        if (!test_future_output_controls(argv[1])) {
            free(fixture);
            return 1;
        }
        free(fixture);
    }
    puts("EVIDENCE replay.contract:passed");
    return 0;
}

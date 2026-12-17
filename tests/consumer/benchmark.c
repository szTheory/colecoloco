#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include <colecoloco.h>

#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

enum {
    BENCHMARK_EPOCH_COUNT = 4,
    BENCHMARK_WARMUP_RUNS = 1,
    BENCHMARK_MEASURED_RUNS = 3,
    BENCHMARK_RUN_COUNT = BENCHMARK_WARMUP_RUNS + BENCHMARK_MEASURED_RUNS,
    BENCHMARK_SAMPLE_COUNT = 6408,
    BENCHMARK_EPOCH_TICKS = 119472,
    BENCHMARK_TOTAL_TICKS = BENCHMARK_EPOCH_COUNT * BENCHMARK_EPOCH_TICKS,
    BENCHMARK_MEASURED_TICKS = BENCHMARK_MEASURED_RUNS * BENCHMARK_TOTAL_TICKS,
    BENCHMARK_ADVANCE_CALLS = BENCHMARK_MEASURED_RUNS * BENCHMARK_EPOCH_COUNT,
    BENCHMARK_ALL_ADVANCE_CALLS = BENCHMARK_RUN_COUNT * BENCHMARK_EPOCH_COUNT,
    BENCHMARK_MAX_TICKS = 5000000,
    BENCHMARK_MAX_SAMPLE_BYTES = 1048576,
    BENCHMARK_DEADLINE_MS = 30000,
    BENCHMARK_AUDIO_CLOCK_HZ = 3579545,
    BENCHMARK_TONE_HALF_PERIOD_TICKS = 832,
    BENCHMARK_SOUND_ACCEPT_TICK = 193,
    BENCHMARK_AUDIO_SAMPLE_CAPACITY = CV_AUDIO_MAX_SAMPLES_PER_ADVANCE
};

typedef struct benchmark_epoch_record {
    unsigned int raw_input[4];
    unsigned int scan_count;
    unsigned int nmi_count;
    unsigned int status;
    unsigned int sound_marker;
    unsigned int setup_marker;
    unsigned int frame_number;
    uint64_t tick;
    unsigned int pixel_bytes;
} benchmark_epoch_record;

typedef struct benchmark_execution_record {
    const char *name;
    benchmark_epoch_record epochs[BENCHMARK_EPOCH_COUNT];
    char audio_sha256[65];
} benchmark_execution_record;

typedef struct sha256_context {
    uint32_t state[8];
    uint64_t bit_count;
    uint8_t block[64];
    size_t block_size;
} sha256_context;

static const uint64_t BENCHMARK_CLOCK_HZ = UINT64_C(3579545);
static const uint8_t BENCHMARK_EXPECTED_RAW[BENCHMARK_EPOCH_COUNT][4] = {
    {UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F)},
    {UINT8_C(0x3E), UINT8_C(0x73), UINT8_C(0x7D), UINT8_C(0x36)},
    {UINT8_C(0x3C), UINT8_C(0x36), UINT8_C(0x3A), UINT8_C(0x31)},
    {UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F)}
};

static const uint32_t SHA256_K[64] = {
    UINT32_C(0x428A2F98), UINT32_C(0x71374491), UINT32_C(0xB5C0FBCF), UINT32_C(0xE9B5DBA5),
    UINT32_C(0x3956C25B), UINT32_C(0x59F111F1), UINT32_C(0x923F82A4), UINT32_C(0xAB1C5ED5),
    UINT32_C(0xD807AA98), UINT32_C(0x12835B01), UINT32_C(0x243185BE), UINT32_C(0x550C7DC3),
    UINT32_C(0x72BE5D74), UINT32_C(0x80DEB1FE), UINT32_C(0x9BDC06A7), UINT32_C(0xC19BF174),
    UINT32_C(0xE49B69C1), UINT32_C(0xEFBE4786), UINT32_C(0x0FC19DC6), UINT32_C(0x240CA1CC),
    UINT32_C(0x2DE92C6F), UINT32_C(0x4A7484AA), UINT32_C(0x5CB0A9DC), UINT32_C(0x76F988DA),
    UINT32_C(0x983E5152), UINT32_C(0xA831C66D), UINT32_C(0xB00327C8), UINT32_C(0xBF597FC7),
    UINT32_C(0xC6E00BF3), UINT32_C(0xD5A79147), UINT32_C(0x06CA6351), UINT32_C(0x14292967),
    UINT32_C(0x27B70A85), UINT32_C(0x2E1B2138), UINT32_C(0x4D2C6DFC), UINT32_C(0x53380D13),
    UINT32_C(0x650A7354), UINT32_C(0x766A0ABB), UINT32_C(0x81C2C92E), UINT32_C(0x92722C85),
    UINT32_C(0xA2BFE8A1), UINT32_C(0xA81A664B), UINT32_C(0xC24B8B70), UINT32_C(0xC76C51A3),
    UINT32_C(0xD192E819), UINT32_C(0xD6990624), UINT32_C(0xF40E3585), UINT32_C(0x106AA070),
    UINT32_C(0x19A4C116), UINT32_C(0x1E376C08), UINT32_C(0x2748774C), UINT32_C(0x34B0BCB5),
    UINT32_C(0x391C0CB3), UINT32_C(0x4ED8AA4A), UINT32_C(0x5B9CCA4F), UINT32_C(0x682E6FF3),
    UINT32_C(0x748F82EE), UINT32_C(0x78A5636F), UINT32_C(0x84C87814), UINT32_C(0x8CC70208),
    UINT32_C(0x90BEFFFA), UINT32_C(0xA4506CEB), UINT32_C(0xBEF9A3F7), UINT32_C(0xC67178F2)
};

static void fail(const char *message) {
    fprintf(stderr, "benchmark assertion failed: %s\n", message);
}

static uint32_t rotate_right(uint32_t value, unsigned int count) {
    return (value >> count) | (value << (32u - count));
}

static uint32_t load_be32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

static void sha256_transform(sha256_context *context, const uint8_t block[64]) {
    uint32_t words[64];
    uint32_t a, b, c, d, e, f, g, h;
    unsigned int index;

    for (index = 0; index < 16u; ++index) words[index] = load_be32(block + index * 4u);
    for (index = 16u; index < 64u; ++index) {
        const uint32_t x = words[index - 15u];
        const uint32_t y = words[index - 2u];
        const uint32_t s0 = rotate_right(x, 7u) ^ rotate_right(x, 18u) ^ (x >> 3u);
        const uint32_t s1 = rotate_right(y, 17u) ^ rotate_right(y, 19u) ^ (y >> 10u);
        words[index] = words[index - 16u] + s0 + words[index - 7u] + s1;
    }

    a = context->state[0]; b = context->state[1];
    c = context->state[2]; d = context->state[3];
    e = context->state[4]; f = context->state[5];
    g = context->state[6]; h = context->state[7];
    for (index = 0; index < 64u; ++index) {
        const uint32_t sum1 = rotate_right(e, 6u) ^ rotate_right(e, 11u) ^ rotate_right(e, 25u);
        const uint32_t choose = (e & f) ^ ((~e) & g);
        const uint32_t temp1 = h + sum1 + choose + SHA256_K[index] + words[index];
        const uint32_t sum0 = rotate_right(a, 2u) ^ rotate_right(a, 13u) ^ rotate_right(a, 22u);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t temp2 = sum0 + majority;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    context->state[0] += a; context->state[1] += b;
    context->state[2] += c; context->state[3] += d;
    context->state[4] += e; context->state[5] += f;
    context->state[6] += g; context->state[7] += h;
}

static void sha256_init(sha256_context *context) {
    static const uint32_t initial[8] = {
        UINT32_C(0x6A09E667), UINT32_C(0xBB67AE85), UINT32_C(0x3C6EF372), UINT32_C(0xA54FF53A),
        UINT32_C(0x510E527F), UINT32_C(0x9B05688C), UINT32_C(0x1F83D9AB), UINT32_C(0x5BE0CD19)
    };
    memcpy(context->state, initial, sizeof(initial));
    context->bit_count = 0;
    context->block_size = 0;
}

static void sha256_update(sha256_context *context, const uint8_t *bytes, size_t count) {
    size_t consumed = 0;
    context->bit_count += (uint64_t)count * UINT64_C(8);
    while (consumed < count) {
        size_t available = sizeof(context->block) - context->block_size;
        size_t remaining = count - consumed;
        size_t take = available < remaining ? available : remaining;
        memcpy(context->block + context->block_size, bytes + consumed, take);
        context->block_size += take;
        consumed += take;
        if (context->block_size == sizeof(context->block)) {
            sha256_transform(context, context->block);
            context->block_size = 0;
        }
    }
}

static void sha256_finish(sha256_context *context, uint8_t digest[32]) {
    uint64_t message_bits = context->bit_count;
    unsigned int index;
    context->block[context->block_size++] = UINT8_C(0x80);
    if (context->block_size > 56u) {
        memset(context->block + context->block_size, 0,
               sizeof(context->block) - context->block_size);
        sha256_transform(context, context->block);
        context->block_size = 0;
    }
    memset(context->block + context->block_size, 0, 56u - context->block_size);
    for (index = 0; index < 8u; ++index) {
        context->block[63u - index] = (uint8_t)(message_bits >> (index * 8u));
    }
    sha256_transform(context, context->block);
    for (index = 0; index < 8u; ++index) {
        digest[index * 4u] = (uint8_t)(context->state[index] >> 24u);
        digest[index * 4u + 1u] = (uint8_t)(context->state[index] >> 16u);
        digest[index * 4u + 2u] = (uint8_t)(context->state[index] >> 8u);
        digest[index * 4u + 3u] = (uint8_t)context->state[index];
    }
}

static void sha256_pcm_le(const int16_t *samples, size_t count, char output[65]) {
    static const char hex[] = "0123456789abcdef";
    sha256_context context;
    uint8_t digest[32];
    size_t index;
    sha256_init(&context);
    for (index = 0; index < count; ++index) {
        const uint16_t sample = (uint16_t)samples[index];
        const uint8_t bytes[2] = {(uint8_t)sample, (uint8_t)(sample >> 8u)};
        sha256_update(&context, bytes, sizeof(bytes));
    }
    sha256_finish(&context, digest);
    for (index = 0; index < sizeof(digest); ++index) {
        output[index * 2u] = hex[digest[index] >> 4u];
        output[index * 2u + 1u] = hex[digest[index] & UINT8_C(0x0F)];
    }
    output[64] = '\0';
}

static double monotonic_seconds(void) {
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1.0;
    return (double)now.tv_sec + (double)now.tv_nsec / 1000000000.0;
}

static int within_deadline(double deadline) {
    const double now = monotonic_seconds();
    if (!isfinite(now) || now < 0.0 || now > deadline) {
        fail("benchmark exceeded its 30-second monotonic deadline");
        return 0;
    }
    return 1;
}

static int read_fixture(const char *path, uint8_t *cartridge) {
    FILE *file = fopen(path, "rb");
    size_t count;
    int trailing;
    int close_result;
    if (file == NULL) {
        fprintf(stderr, "benchmark assertion failed: could not open fixture %s\n", path);
        return 0;
    }
    count = fread(cartridge, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_result = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_result != 0) {
        fail("fixture must contain exactly 32768 bytes");
        return 0;
    }
    return 1;
}

static uint64_t samples_through_tick(uint64_t tick) {
    return tick * (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ / BENCHMARK_CLOCK_HZ;
}

static uint64_t sample_event_tick(uint64_t sample_number) {
    const uint64_t numerator = sample_number * BENCHMARK_CLOCK_HZ;
    return (numerator + (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ - UINT64_C(1)) /
           (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ;
}

static void inputs_for_epoch(unsigned int epoch, cv_controller_inputs *inputs) {
    memset(inputs, 0, sizeof(*inputs));
    if (epoch == 1u) {
        inputs->ports[0].directions = CV_DIRECTION_NORTH;
        inputs->ports[0].fire_buttons = CV_FIRE_LEFT;
        inputs->ports[0].keypad_keys = CV_KEYPAD_1;
        inputs->ports[1].directions = CV_DIRECTION_SOUTH | CV_DIRECTION_WEST;
        inputs->ports[1].fire_buttons = CV_FIRE_RIGHT;
        inputs->ports[1].keypad_keys = CV_KEYPAD_HASH;
    } else if (epoch == 2u) {
        inputs->ports[0].directions = CV_DIRECTION_NORTH | CV_DIRECTION_EAST;
        inputs->ports[0].fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
        inputs->ports[0].keypad_keys = CV_KEYPAD_0;
        inputs->ports[1].directions = CV_DIRECTION_NORTH | CV_DIRECTION_WEST;
        inputs->ports[1].fire_buttons = CV_FIRE_LEFT | CV_FIRE_RIGHT;
        inputs->ports[1].keypad_keys = CV_KEYPAD_8;
    }
}

static int peek_byte(const cv_machine *machine, uint16_t address, uint8_t expected,
                     const char *label) {
    uint8_t actual = UINT8_C(0xFF);
    cv_status status = cv_machine_peek_ram(machine, address, &actual);
    if (status != CV_STATUS_OK || actual != expected) {
        fprintf(stderr,
                "benchmark assertion failed: %s at $%04X expected $%02X, got $%02X (status %d)\n",
                label, (unsigned int)address, (unsigned int)expected,
                (unsigned int)actual, (int)status);
        return 0;
    }
    return 1;
}

static int peek_word(const cv_machine *machine, uint16_t address, uint16_t expected,
                     const char *label) {
    uint8_t low = UINT8_C(0xFF);
    uint8_t high = UINT8_C(0xFF);
    uint16_t actual;
    cv_status low_status = cv_machine_peek_ram(machine, address, &low);
    cv_status high_status = cv_machine_peek_ram(machine, (uint16_t)(address + 1u), &high);
    actual = (uint16_t)((uint16_t)low | ((uint16_t)high << 8u));
    if (low_status != CV_STATUS_OK || high_status != CV_STATUS_OK || actual != expected) {
        fprintf(stderr,
                "benchmark assertion failed: %s at $%04X expected %u, got %u\n",
                label, (unsigned int)address, (unsigned int)expected,
                (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int check_epoch_ram(cv_machine *machine, unsigned int epoch) {
    const uint16_t count = (uint16_t)(2u * (epoch + 1u));
    unsigned int index;
    static const uint16_t addresses[4] = {
        UINT16_C(0x6080), UINT16_C(0x6081), UINT16_C(0x6082), UINT16_C(0x6083)
    };
    for (index = 0; index < 4u; ++index) {
        if (!peek_byte(machine, addresses[index], BENCHMARK_EXPECTED_RAW[epoch][index],
                       "literal controller RAM")) return 0;
    }
    return peek_word(machine, UINT16_C(0x6084), count, "completed controller scans") &&
           peek_word(machine, UINT16_C(0x6090), count, "acknowledged VDP NMIs") &&
           peek_byte(machine, UINT16_C(0x6092), UINT8_C(0x80), "acknowledged VDP status") &&
           peek_byte(machine, UINT16_C(0x60F0), UINT8_C(0x34), "sound-ready marker") &&
           peek_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5), "guest setup marker");
}

static int check_pixels(const uint8_t *pixels, const uint8_t raw[4]) {
    unsigned int y;
    unsigned int x;
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t expected = UINT8_C(4);
            if (y < 8u && x < 32u) {
                const unsigned int tile = x / 8u;
                const unsigned int bit = 7u - (x % 8u);
                if ((raw[tile] & (uint8_t)(1u << bit)) != 0) expected = UINT8_C(2);
            }
            if (pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                fprintf(stderr,
                        "benchmark assertion failed: pixel (%u,%u) expected %u, got %u\n",
                        x, y, (unsigned int)expected,
                        (unsigned int)pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x]);
                return 0;
            }
        }
    }
    return 1;
}

static int check_audio_block(const int16_t *samples, const cv_audio_block_info *info,
                             uint64_t begin_tick, uint64_t end_tick,
                             uint64_t first_sample, uint32_t expected_count) {
    uint32_t index;
    if (info->sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
        info->format != CV_AUDIO_FORMAT_S16_MONO || info->reserved != 0 ||
        info->sample_count != expected_count || info->first_sample_index != first_sample ||
        info->guest_tick_begin != begin_tick || info->guest_tick_end != end_tick) {
        fail("audio block metadata disagreed with the independent clock interval");
        return 0;
    }
    for (index = 0; index < info->sample_count; ++index) {
        const uint64_t global_sample = first_sample + (uint64_t)index + UINT64_C(1);
        const uint64_t event_tick = sample_event_tick(global_sample);
        /* The mean over the ticks after the previous boundary, truncated. */
        const uint64_t first_tick = sample_event_tick(global_sample - 1u) + 1u;
        int32_t sum = 0;
        int16_t expected;
        uint64_t tick;
        for (tick = first_tick; tick <= event_tick; ++tick) {
            if (tick >= (uint64_t)BENCHMARK_SOUND_ACCEPT_TICK) {
                const uint64_t half_cycle =
                    tick / (uint64_t)BENCHMARK_TONE_HALF_PERIOD_TICKS;
                sum += (half_cycle & UINT64_C(1)) != 0 ? 4096 : -4096;
            }
        }
        expected = (int16_t)(sum / (int32_t)(event_tick - first_tick + 1u));
        if (samples[index] != expected) {
            fprintf(stderr,
                    "benchmark assertion failed: PCM sample %" PRIu64
                    " at tick %" PRIu64 " expected %d, got %d\n",
                    global_sample, event_tick, (int)expected, (int)samples[index]);
            return 0;
        }
    }
    return 1;
}

static int create_machine(const uint8_t *cartridge, cv_machine **out_machine) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;
    *out_machine = NULL;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fprintf(stderr, "benchmark assertion failed: create machine returned status %d\n",
                (int)status);
        return 0;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        fprintf(stderr, "benchmark assertion failed: load cartridge returned status %d\n",
                (int)status);
        cv_machine_destroy(machine);
        return 0;
    }
    *out_machine = machine;
    return 1;
}

static int run_execution(const char *name, int measure,
                         const uint8_t *cartridge,
                         int16_t *audio_block, int16_t *current_samples,
                         int16_t *reference_samples, uint8_t *pixels,
                         uint8_t *reference_pixels,
                         int *have_reference, double *deadline,
                         double *latencies, size_t *latency_count,
                         uint64_t *guest_ticks,
                         benchmark_execution_record *record) {
    cv_machine *machine = NULL;
    size_t captured_samples = 0;
    unsigned int epoch;
    int ok = 0;

    record->name = name;
    memset(record->epochs, 0, sizeof(record->epochs));
    if (!within_deadline(*deadline) || !create_machine(cartridge, &machine)) goto cleanup;

    for (epoch = 0; epoch < BENCHMARK_EPOCH_COUNT; ++epoch) {
        cv_controller_inputs inputs;
        cv_advance_result advance = {0};
        cv_audio_block_info audio_info = {0};
        cv_video_frame_info video_info = {0};
        cv_status status;
        const uint64_t begin_tick = (uint64_t)epoch * (uint64_t)BENCHMARK_EPOCH_TICKS;
        const uint64_t end_tick = begin_tick + (uint64_t)BENCHMARK_EPOCH_TICKS;
        const uint64_t first_sample = samples_through_tick(begin_tick);
        const uint64_t expected_end_samples = samples_through_tick(end_tick);
        const uint64_t expected_sample_count = expected_end_samples - first_sample;
        const uint64_t expected_frame = UINT64_C(2) * (uint64_t)(epoch + 1u);
        double start_seconds;
        double end_seconds;
        size_t sample_index;

        if (!within_deadline(*deadline)) goto cleanup;
        inputs_for_epoch(epoch, &inputs);
        status = cv_machine_set_controller_inputs(machine, &inputs);
        if (status != CV_STATUS_OK) {
            fprintf(stderr, "benchmark assertion failed: set epoch input returned %d\n",
                    (int)status);
            goto cleanup;
        }

        if (measure) {
            start_seconds = monotonic_seconds();
            if (!isfinite(start_seconds) || start_seconds < 0.0) {
                fail("monotonic timer failed before cv_machine_advance");
                goto cleanup;
            }
            status = cv_machine_advance(machine, (uint64_t)BENCHMARK_EPOCH_TICKS, &advance);
            end_seconds = monotonic_seconds();
            if (!isfinite(end_seconds) || end_seconds <= start_seconds) {
                fail("monotonic timer did not advance around cv_machine_advance");
                goto cleanup;
            }
            if (*latency_count >= BENCHMARK_ADVANCE_CALLS) {
                fail("measured call count exceeded its fixed 12-call corpus");
                goto cleanup;
            }
            latencies[*latency_count] = end_seconds - start_seconds;
            *latency_count += 1u;
        } else {
            status = cv_machine_advance(machine, (uint64_t)BENCHMARK_EPOCH_TICKS, &advance);
        }
        if (status != CV_STATUS_OK || advance.ticks_advanced != (uint64_t)BENCHMARK_EPOCH_TICKS ||
            advance.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
            fprintf(stderr,
                    "benchmark assertion failed: %s epoch %u advance returned %d after %" PRIu64 " ticks\n",
                    name, epoch + 1u, (int)status, advance.ticks_advanced);
            goto cleanup;
        }
        if (*guest_ticks > (uint64_t)BENCHMARK_MAX_TICKS - (uint64_t)BENCHMARK_EPOCH_TICKS) {
            fail("aggregate guest work exceeded 5,000,000 T-states");
            goto cleanup;
        }
        *guest_ticks += (uint64_t)BENCHMARK_EPOCH_TICKS;
        if (!within_deadline(*deadline)) goto cleanup;

        if (!check_epoch_ram(machine, epoch)) goto cleanup;
        if (cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES,
                                        &video_info) != CV_STATUS_OK) {
            fail("could not copy the complete indexed frame");
            goto cleanup;
        }
        if (video_info.width != CV_VIDEO_WIDTH || video_info.height != CV_VIDEO_HEIGHT ||
            video_info.row_bytes != CV_VIDEO_ROW_BYTES ||
            video_info.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
            video_info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
            video_info.frame_number != expected_frame ||
            video_info.completed_at_tick != end_tick) {
            fail("frame metadata disagreed with the literal epoch oracle");
            goto cleanup;
        }
        if (!check_pixels(pixels, BENCHMARK_EXPECTED_RAW[epoch])) goto cleanup;
        if (*have_reference) {
            if (memcmp(pixels,
                       reference_pixels + (size_t)epoch * CV_VIDEO_PIXEL_BYTES,
                       CV_VIDEO_PIXEL_BYTES) != 0) {
                fail("fresh execution full pixel frame differed from the warmup frame");
                goto cleanup;
            }
        } else {
            memcpy(reference_pixels + (size_t)epoch * CV_VIDEO_PIXEL_BYTES,
                   pixels, CV_VIDEO_PIXEL_BYTES);
        }

        if (cv_machine_copy_audio_block(machine, audio_block,
                                        BENCHMARK_AUDIO_SAMPLE_CAPACITY,
                                        &audio_info) != CV_STATUS_OK) {
            fail("could not copy the indexed audio block");
            goto cleanup;
        }
        if (expected_sample_count > BENCHMARK_AUDIO_SAMPLE_CAPACITY ||
            expected_sample_count > (uint64_t)(BENCHMARK_SAMPLE_COUNT - captured_samples) ||
            !check_audio_block(audio_block, &audio_info, begin_tick, end_tick,
                               first_sample, (uint32_t)expected_sample_count)) {
            if (expected_sample_count > BENCHMARK_AUDIO_SAMPLE_CAPACITY ||
                expected_sample_count > (uint64_t)(BENCHMARK_SAMPLE_COUNT - captured_samples)) {
                fail("indexed audio exceeded fixed per-advance or corpus capacity");
            }
            goto cleanup;
        }
        if (*have_reference && memcmp(audio_block,
                                      reference_samples + captured_samples,
                                      (size_t)audio_info.sample_count * sizeof(*audio_block)) != 0) {
            fail("fresh execution indexed PCM differed from the warmup corpus");
            goto cleanup;
        }
        if (!*have_reference) {
            memcpy(reference_samples + captured_samples, audio_block,
                   (size_t)audio_info.sample_count * sizeof(*audio_block));
        }
        memcpy(current_samples + captured_samples, audio_block,
               (size_t)audio_info.sample_count * sizeof(*audio_block));
        captured_samples += audio_info.sample_count;

        for (sample_index = 0; sample_index < 4u; ++sample_index) {
            record->epochs[epoch].raw_input[sample_index] =
                (unsigned int)BENCHMARK_EXPECTED_RAW[epoch][sample_index];
        }
        record->epochs[epoch].scan_count = 2u * (epoch + 1u);
        record->epochs[epoch].nmi_count = 2u * (epoch + 1u);
        record->epochs[epoch].status = 128u;
        record->epochs[epoch].sound_marker = 52u;
        record->epochs[epoch].setup_marker = 165u;
        record->epochs[epoch].frame_number = (unsigned int)expected_frame;
        record->epochs[epoch].tick = end_tick;
        record->epochs[epoch].pixel_bytes = CV_VIDEO_PIXEL_BYTES;
    }

    if (captured_samples != BENCHMARK_SAMPLE_COUNT) {
        fail("four indexed PCM blocks did not produce exactly 6408 samples");
        goto cleanup;
    }
    sha256_pcm_le(current_samples, captured_samples, record->audio_sha256);
    if (!*have_reference) *have_reference = 1;
    ok = 1;

cleanup:
    cv_machine_destroy(machine);
    return ok;
}

static int compare_double(const void *left, const void *right) {
    const double a = *(const double *)left;
    const double b = *(const double *)right;
    return (a > b) - (a < b);
}

static void process_peak_rss_bytes(uint64_t *out_bytes,
                                  const char **out_unavailable_reason) {
    struct rusage usage;
    *out_bytes = 0;
    *out_unavailable_reason = NULL;
    if (getrusage(RUSAGE_SELF, &usage) != 0) {
        *out_unavailable_reason = "getrusage(RUSAGE_SELF) failed";
        return;
    }
    if (usage.ru_maxrss <= 0) {
        *out_unavailable_reason = "ru_maxrss is unavailable or nonpositive";
        return;
    }
#if defined(__APPLE__)
    *out_bytes = (uint64_t)usage.ru_maxrss;
#elif defined(__linux__)
    if ((uint64_t)usage.ru_maxrss > UINT64_MAX / UINT64_C(1024)) {
        *out_unavailable_reason = "ru_maxrss exceeds representable byte range";
        return;
    }
    *out_bytes = (uint64_t)usage.ru_maxrss * UINT64_C(1024);
#else
    *out_unavailable_reason = "ru_maxrss units are unqualified on this host";
    return;
#endif
}

static void print_epoch(const benchmark_epoch_record *epoch) {
    printf("{\"raw_input\":[%u,%u,%u,%u],\"scan_count\":%u,\"nmi_count\":%u,"
           "\"status\":%u,\"sound_marker\":%u,\"setup_marker\":%u,"
           "\"frame_number\":%u,\"tick\":%" PRIu64 ",\"pixel_bytes\":%u}",
           epoch->raw_input[0], epoch->raw_input[1], epoch->raw_input[2],
           epoch->raw_input[3], epoch->scan_count, epoch->nmi_count, epoch->status,
           epoch->sound_marker, epoch->setup_marker, epoch->frame_number,
           epoch->tick, epoch->pixel_bytes);
}

static void print_execution(const benchmark_execution_record *record) {
    unsigned int epoch;
    printf("{\"name\":\"%s\",\"epochs\":[", record->name);
    for (epoch = 0; epoch < BENCHMARK_EPOCH_COUNT; ++epoch) {
        if (epoch != 0u) putchar(',');
        print_epoch(&record->epochs[epoch]);
    }
    printf("],\"audio_sample_count\":%u,\"audio_sha256\":\"%s\"}",
           BENCHMARK_SAMPLE_COUNT, record->audio_sha256);
}

static void print_result(const benchmark_execution_record records[BENCHMARK_RUN_COUNT],
                         const double timing[4],
                         uint64_t rss_bytes, const char *rss_unavailable_reason,
                         uint64_t owned_storage_bytes,
                         uint64_t sample_bytes, uint64_t corpus_bytes) {
    unsigned int run;
    printf("COLECOLOCO_BENCHMARK_V1 {\"schema\":\"colecoloco.benchmark.v1\","
           "\"execution\":{\"warmup_runs\":%u,\"measured_runs\":%u,"
           "\"fresh_replay_comparisons\":%u,\"epochs_per_run\":%u,\"epoch_ticks\":%u,"
           "\"measured_ticks\":%u,\"aggregate_guest_ticks\":%" PRIu64 ","
           "\"advance_calls_total\":%u,\"measured_advance_calls\":%u,"
           "\"sample_bytes\":%" PRIu64 ",\"sample_corpus_bytes\":%" PRIu64 ","
           "\"sample_bytes_limit\":%u,\"sample_count_per_run\":%u,"
           "\"deadline_ms\":%u},",
           BENCHMARK_WARMUP_RUNS, BENCHMARK_MEASURED_RUNS,
           BENCHMARK_MEASURED_RUNS, BENCHMARK_EPOCH_COUNT,
           BENCHMARK_EPOCH_TICKS, BENCHMARK_MEASURED_TICKS,
           (uint64_t)BENCHMARK_RUN_COUNT * (uint64_t)BENCHMARK_TOTAL_TICKS,
           BENCHMARK_ALL_ADVANCE_CALLS, BENCHMARK_ADVANCE_CALLS, sample_bytes,
           corpus_bytes, BENCHMARK_MAX_SAMPLE_BYTES, BENCHMARK_SAMPLE_COUNT,
           BENCHMARK_DEADLINE_MS);
    printf("\"checks\":{\"literal_ram\":true,\"literal_input\":true,"
           "\"literal_pixels\":true,\"frame_metadata\":true,\"nmi_status\":true,"
           "\"setup_sound\":true,\"audio_formula\":true,\"fresh_replay\":true,"
           "\"bounds\":true,\"timing\":true},");
    printf("\"semantic\":{\"sample_encoding\":\"little-endian-s16\",\"executions\":[");
    for (run = 0; run < BENCHMARK_RUN_COUNT; ++run) {
        if (run != 0u) putchar(',');
        print_execution(&records[run]);
    }
    printf("],\"fresh_replay\":{\"matching_measured_runs\":%u,"
           "\"audio_sample_count\":%u,\"audio_sha256\":\"%s\",\"equal\":true}},",
           BENCHMARK_MEASURED_RUNS, BENCHMARK_SAMPLE_COUNT,
           records[BENCHMARK_RUN_COUNT - 1u].audio_sha256);
    printf("\"advance_timing\":{\"scope\":\"cv_machine_advance only\","
           "\"total_seconds\":%.12g,\"throughput_tstates_per_second\":%.12g,"
           "\"latency_p50_seconds\":%.12g,\"latency_p95_seconds\":%.12g,"
           "\"latency_max_seconds\":%.12g,\"latency_samples\":%u,"
           "\"percentile_method\":\"nearest-rank\"},",
           timing[0], timing[1], timing[2], timing[3], timing[3], BENCHMARK_ADVANCE_CALLS);
    if (rss_unavailable_reason == NULL) {
        printf("\"process_peak_rss\":{\"value\":%" PRIu64 ",\"unit\":\"bytes\"},",
               rss_bytes);
    } else {
        printf("\"process_peak_rss\":{\"value\":null,\"unit\":null,"
               "\"unavailable_reason\":\"%s\"},", rss_unavailable_reason);
    }
    printf("\"owned_storage_bytes\":%" PRIu64 "}\n", owned_storage_bytes);
}

int main(int argc, char **argv) {
    uint8_t *cartridge = NULL;
    int16_t *audio_block = NULL;
    int16_t *current_samples = NULL;
    int16_t *reference_samples = NULL;
    uint8_t *pixels = NULL;
    uint8_t *reference_pixels = NULL;
    benchmark_execution_record records[BENCHMARK_RUN_COUNT];
    double latencies[BENCHMARK_ADVANCE_CALLS];
    size_t latency_count = 0;
    size_t index;
    uint64_t guest_ticks = 0;
    uint64_t rss_bytes = 0;
    const char *rss_unavailable_reason = NULL;
    uint64_t sample_corpus_bytes =
        (uint64_t)2u * (uint64_t)BENCHMARK_SAMPLE_COUNT * (uint64_t)sizeof(int16_t);
    uint64_t sample_block_bytes =
        (uint64_t)BENCHMARK_AUDIO_SAMPLE_CAPACITY * (uint64_t)sizeof(int16_t);
    uint64_t sample_bytes = sample_corpus_bytes + sample_block_bytes;
    uint64_t owned_storage_bytes =
        (uint64_t)CV_CARTRIDGE_SIZE_BYTES + sample_block_bytes +
        (uint64_t)CV_VIDEO_PIXEL_BYTES +
        (uint64_t)BENCHMARK_EPOCH_COUNT * (uint64_t)CV_VIDEO_PIXEL_BYTES +
        sample_corpus_bytes;
    double deadline;
    double measured_seconds = 0.0;
    double timing[4];
    int have_reference = 0;
    int exit_status = EXIT_FAILURE;

    if (argc != 2) {
        fail("expected one installed av.bin fixture path");
        return EXIT_FAILURE;
    }
    deadline = monotonic_seconds();
    if (!isfinite(deadline) || deadline < 0.0) {
        fail("monotonic timer unavailable");
        return EXIT_FAILURE;
    }
    deadline += (double)BENCHMARK_DEADLINE_MS / 1000.0;
    if (sample_bytes > (uint64_t)BENCHMARK_MAX_SAMPLE_BYTES ||
        sample_corpus_bytes > (uint64_t)BENCHMARK_MAX_SAMPLE_BYTES ||
        owned_storage_bytes == 0 ||
        (uint64_t)BENCHMARK_RUN_COUNT * (uint64_t)BENCHMARK_TOTAL_TICKS >
            (uint64_t)BENCHMARK_MAX_TICKS ||
        BENCHMARK_MEASURED_TICKS != 1433664 ||
        BENCHMARK_ALL_ADVANCE_CALLS != 16u) {
        fail("fixed sample, storage, call, or guest-work bound is invalid");
        goto cleanup;
    }

    cartridge = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    audio_block = (int16_t *)malloc((size_t)BENCHMARK_AUDIO_SAMPLE_CAPACITY * sizeof(*audio_block));
    current_samples = (int16_t *)malloc((size_t)BENCHMARK_SAMPLE_COUNT * sizeof(*current_samples));
    reference_samples = (int16_t *)malloc((size_t)BENCHMARK_SAMPLE_COUNT * sizeof(*reference_samples));
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    reference_pixels = (uint8_t *)malloc(
        (size_t)BENCHMARK_EPOCH_COUNT * CV_VIDEO_PIXEL_BYTES);
    if (cartridge == NULL || audio_block == NULL || current_samples == NULL ||
        reference_samples == NULL || pixels == NULL || reference_pixels == NULL) {
        fail("could not allocate the fixed bounded benchmark buffers");
        goto cleanup;
    }
    if (!read_fixture(argv[1], cartridge) || !within_deadline(deadline)) goto cleanup;

    memset(records, 0, sizeof(records));
    for (index = 0; index < BENCHMARK_RUN_COUNT; ++index) {
        static const char *names[BENCHMARK_RUN_COUNT] = {
            "warmup", "measured-1", "measured-2", "measured-3"
        };
        const int measure = index >= BENCHMARK_WARMUP_RUNS;
        if (!run_execution(names[index], measure, cartridge, audio_block,
                           current_samples, reference_samples, pixels,
                           reference_pixels, &have_reference, &deadline,
                           latencies, &latency_count, &guest_ticks, &records[index])) {
            goto cleanup;
        }
    }

    for (index = 1u; index < BENCHMARK_RUN_COUNT; ++index) {
        if (strcmp(records[index].audio_sha256, records[0].audio_sha256) != 0) {
            fail("fresh measured replay audio digest differed from warmup");
            goto cleanup;
        }
    }
    if (!within_deadline(deadline) || latency_count != BENCHMARK_ADVANCE_CALLS ||
        guest_ticks != (uint64_t)BENCHMARK_RUN_COUNT *
                           (uint64_t)BENCHMARK_TOTAL_TICKS) {
        fail("deadline or call/work count failed");
        goto cleanup;
    }
    process_peak_rss_bytes(&rss_bytes, &rss_unavailable_reason);
    for (index = 0; index < latency_count; ++index) {
        if (!isfinite(latencies[index]) || latencies[index] <= 0.0) {
            fail("advance-only latency was nonfinite or nonpositive");
            goto cleanup;
        }
        measured_seconds += latencies[index];
    }
    if (!isfinite(measured_seconds) || measured_seconds <= 0.0) {
        fail("measured advance-only time was nonfinite or nonpositive");
        goto cleanup;
    }
    qsort(latencies, latency_count, sizeof(latencies[0]), compare_double);
    timing[0] = measured_seconds;
    timing[1] = (double)BENCHMARK_MEASURED_TICKS / measured_seconds;
    timing[2] = latencies[5];
    timing[3] = latencies[11];
    if (!isfinite(timing[1]) || timing[1] <= 0.0 ||
        !isfinite(timing[2]) || !isfinite(timing[3]) ||
        timing[2] <= 0.0 || timing[3] < timing[2]) {
        fail("throughput or nearest-rank latency summary failed sanity checks");
        goto cleanup;
    }
    print_result(records, timing, rss_bytes, rss_unavailable_reason, owned_storage_bytes,
                 sample_bytes, sample_corpus_bytes);
    if (fflush(stdout) != 0 || ferror(stdout)) {
        fail("could not write the single benchmark result record");
        goto cleanup;
    }
    exit_status = EXIT_SUCCESS;

cleanup:
    free(reference_pixels);
    free(pixels);
    free(reference_samples);
    free(current_samples);
    free(audio_block);
    free(cartridge);
    return exit_status;
}

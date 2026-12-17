#include <colecoloco.h>

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    AV_RAM_SCAN_P1_JOYSTICK = 0x6080,
    AV_RAM_SCAN_P2_JOYSTICK = 0x6081,
    AV_RAM_SCAN_P1_KEYPAD = 0x6082,
    AV_RAM_SCAN_P2_KEYPAD = 0x6083,
    AV_RAM_SCAN_COUNT_LOW = 0x6084,
    AV_RAM_SCAN_COUNT_HIGH = 0x6085,
    AV_RAM_NMI_COUNT_LOW = 0x6090,
    AV_RAM_NMI_COUNT_HIGH = 0x6091,
    AV_RAM_LAST_VDP_STATUS = 0x6092,
    AV_RAM_SOUND_READY = 0x60F0,
    AV_RAM_SETUP_MARKER = 0x60FF,
    AV_SAMPLE_CAPACITY = CV_AUDIO_MAX_SAMPLES_PER_ADVANCE
};

enum {
    AV_MAX_GUEST_WORK = 10000000,
    AV_MAX_SAMPLE_CORPUS_BYTES = 1048576,
    AV_REPLAY_FIELDS = 8,
    AV_REPLAY_EPOCHS = 4,
    AV_REPLAY_SAMPLES = 6408,
    AV_REPLAY_TICKS = 477888,
    AV_NOISE_PROBE_TICKS = 16600
};

enum {
    AV_LITERAL_BOOT_TONE = 1u << 0,
    AV_LITERAL_CONTINUATION_TONE = 1u << 1,
    AV_LITERAL_PERIODIC_NOISE = 1u << 2,
    AV_LITERAL_WHITE_NOISE = 1u << 3,
    AV_LITERAL_TONE_MUTE = 1u << 4,
    AV_LITERAL_REQUIRED = AV_LITERAL_BOOT_TONE | AV_LITERAL_CONTINUATION_TONE |
                         AV_LITERAL_PERIODIC_NOISE | AV_LITERAL_WHITE_NOISE |
                         AV_LITERAL_TONE_MUTE
};

typedef struct av_work_counter {
    uint64_t guest_ticks;
} av_work_counter;

static const char *status_name(cv_status status);

static const uint64_t AV_CPU_CLOCK_HZ = UINT64_C(3579545);
static const uint64_t AV_EXPECTED_TICKS = UINT64_C(119472);
static const uint64_t AV_TONE_HALF_PERIOD_TICKS = UINT64_C(832);
static const uint64_t AV_FIELD_TICKS = UINT64_C(59736);
/* The sample ending at tick 224 covers ticks 151..224. Volume opens on tick 193,
   so 32 of its 74 ticks are -4096: -4096 * 32 / 74 is -1771. */
static const int16_t AV_LITERAL_TONE_SAMPLE_TICK_224 = -1771;
static const uint8_t AV_NEUTRAL_SCAN[4] = {
    UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F)
};

/* Independent literal bus-acceptance schedule from the admitted guest oracle. */
static const uint64_t AV_SOUND_ACCEPTANCE_TICKS[4] = {
    UINT64_C(40), UINT64_C(91), UINT64_C(142), UINT64_C(193)
};

static void report_failure(const char *message) {
    fprintf(stderr, "A/V consumer assertion failed: %s\n", message);
}

static int advance_counted(cv_machine *machine, uint64_t ticks,
                           av_work_counter *work,
                           cv_advance_result *out_result) {
    cv_advance_result result;
    cv_status status;

    if (ticks == 0 || ticks > CV_MAX_ADVANCE_TICKS ||
        work->guest_ticks > (uint64_t)AV_MAX_GUEST_WORK - ticks) {
        report_failure("advance exceeded its per-call or aggregate guest-work bound");
        return 0;
    }
    status = cv_machine_advance(machine, ticks, &result);
    if (status != CV_STATUS_OK || result.ticks_advanced != ticks ||
        result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) {
        fprintf(stderr,
                "A/V consumer assertion failed: advance of %llu returned %s (%d), ticks=%llu\n",
                (unsigned long long)ticks, status_name(status), (int)status,
                (unsigned long long)(status == CV_STATUS_OK
                                         ? result.ticks_advanced : 0));
        return 0;
    }
    work->guest_ticks += ticks;
    if (out_result != NULL) *out_result = result;
    return 1;
}

static int fail_status(const char *operation, cv_status status) {
    fprintf(stderr, "A/V consumer assertion failed: %s returned status %d\n",
            operation, (int)status);
    return 0;
}

static const char *status_name(cv_status status) {
    switch (status) {
        case CV_STATUS_OK: return "OK";
        case CV_STATUS_INVALID_ARGUMENT: return "INVALID_ARGUMENT";
        case CV_STATUS_UNSUPPORTED_PROFILE: return "UNSUPPORTED_PROFILE";
        case CV_STATUS_FIRMWARE_REQUIRED: return "FIRMWARE_REQUIRED";
        case CV_STATUS_UNSUPPORTED_BOOT_ROUTE: return "UNSUPPORTED_BOOT_ROUTE";
        case CV_STATUS_CONTENT_INVALID: return "CONTENT_INVALID";
        case CV_STATUS_CONTENT_TOO_LARGE: return "CONTENT_TOO_LARGE";
        case CV_STATUS_CARTRIDGE_REQUIRED: return "CARTRIDGE_REQUIRED";
        case CV_STATUS_NOT_RAM: return "NOT_RAM";
        case CV_STATUS_TIME_OVERFLOW: return "TIME_OVERFLOW";
        case CV_STATUS_NO_MEMORY: return "NO_MEMORY";
        case CV_STATUS_VIDEO_NOT_READY: return "VIDEO_NOT_READY";
        case CV_STATUS_BUFFER_TOO_SMALL: return "BUFFER_TOO_SMALL";
        case CV_STATUS_VIDEO_UNSUPPORTED: return "VIDEO_UNSUPPORTED";
        case CV_STATUS_INPUT_INVALID: return "INPUT_INVALID";
        case CV_STATUS_AUDIO_NOT_READY: return "AUDIO_NOT_READY";
        case CV_STATUS_AUDIO_BUFFER_TOO_SMALL: return "AUDIO_BUFFER_TOO_SMALL";
        default: return "UNKNOWN_STATUS";
    }
}

static int read_exact_fixture(const char *path, uint8_t **out_bytes) {
    FILE *file = NULL;
    uint8_t *bytes = NULL;
    size_t count;
    int trailing;
    int close_status;

    *out_bytes = NULL;
    file = fopen(path, "rb");
    if (file == NULL) {
        report_failure("could not open the explicit av.bin fixture path");
        return 0;
    }
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        (void)fclose(file);
        report_failure("could not allocate the A/V fixture buffer");
        return 0;
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        report_failure("av.bin must contain exactly 32768 bytes");
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int peek_byte(const cv_machine *machine, uint16_t address,
                     uint8_t *out_value) {
    cv_status status = cv_machine_peek_ram(machine, address, out_value);
    if (status != CV_STATUS_OK) {
        fprintf(stderr,
                "A/V consumer assertion failed: RAM peek $%04X returned %s (%d)\n",
                (unsigned int)address, status_name(status), (int)status);
        return 0;
    }
    return 1;
}

static int byte_is(const cv_machine *machine, uint16_t address,
                   uint8_t expected, const char *label) {
    uint8_t actual = UINT8_C(0xFF);
    if (!peek_byte(machine, address, &actual)) return 0;
    if (actual != expected) {
        fprintf(stderr,
                "A/V RAM mismatch %s at $%04X: expected $%02X actual $%02X\n",
                label, (unsigned int)address, (unsigned int)expected,
                (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int word_is(const cv_machine *machine, uint16_t address,
                   uint16_t expected, const char *label) {
    uint8_t low = 0;
    uint8_t high = 0;
    uint16_t actual;
    if (!peek_byte(machine, address, &low) ||
        !peek_byte(machine, (uint16_t)(address + 1u), &high)) {
        return 0;
    }
    actual = (uint16_t)((uint16_t)low | ((uint16_t)high << 8));
    if (actual != expected) {
        fprintf(stderr,
                "A/V RAM mismatch %s at $%04X: expected %u actual %u\n",
                label, (unsigned int)address, (unsigned int)expected,
                (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int profile_metadata_padding_is_zero(cv_machine *machine) {
    cv_profile_info info;
    uint8_t used[sizeof(info)];
    const unsigned char *representation = (const unsigned char *)&info;
    size_t index;
    cv_status status;

    memset(&info, 0xA5, sizeof(info));
    memset(used, 0, sizeof(used));
    status = cv_machine_get_profile_info(machine, &info);
    if (status != CV_STATUS_OK) return fail_status("get profile metadata", status);

#define MARK_PROFILE_MEMBER(member) \
    memset(used + offsetof(cv_profile_info, member), 1, sizeof(info.member))
    MARK_PROFILE_MEMBER(profile);
    MARK_PROFILE_MEMBER(boot_route);
    MARK_PROFILE_MEMBER(cartridge);
    MARK_PROFILE_MEMBER(guest_time_unit);
    MARK_PROFILE_MEMBER(ticks_per_second_numerator);
    MARK_PROFILE_MEMBER(ticks_per_second_denominator);
    MARK_PROFILE_MEMBER(max_advance_ticks);
    MARK_PROFILE_MEMBER(hardware_devices);
    MARK_PROFILE_MEMBER(cartridge_size_bytes);
#undef MARK_PROFILE_MEMBER

    if (info.profile != CV_PROFILE_BASE_NTSC ||
        info.boot_route != CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM ||
        info.cartridge != CV_CARTRIDGE_FLAT_ROM ||
        info.guest_time_unit != CV_TIME_UNIT_CPU_T_STATE ||
        info.ticks_per_second_numerator != AV_CPU_CLOCK_HZ ||
        info.ticks_per_second_denominator != UINT64_C(1) ||
        info.max_advance_ticks != CV_MAX_ADVANCE_TICKS ||
        (info.hardware_devices & CV_DEVICE_PSG) == 0) {
        report_failure("successful profile metadata did not describe the named installed machine");
        return 0;
    }
    for (index = 0; index < sizeof(info); ++index) {
        if (used[index] == 0 && representation[index] != 0) {
            fprintf(stderr,
                    "A/V consumer assertion failed: successful profile query left padding byte %zu nonzero\n",
                    index);
            return 0;
        }
    }
    return 1;
}

static int audio_metadata_padding_is_zero(const cv_audio_block_info *info) {
    uint8_t used[sizeof(*info)];
    const unsigned char *representation = (const unsigned char *)info;
    size_t index;

    memset(used, 0, sizeof(used));
#define MARK_AUDIO_MEMBER(member) \
    memset(used + offsetof(cv_audio_block_info, member), 1, sizeof(info->member))
    MARK_AUDIO_MEMBER(sample_rate_hz);
    MARK_AUDIO_MEMBER(format);
    MARK_AUDIO_MEMBER(sample_count);
    MARK_AUDIO_MEMBER(reserved);
    MARK_AUDIO_MEMBER(first_sample_index);
    MARK_AUDIO_MEMBER(guest_tick_begin);
    MARK_AUDIO_MEMBER(guest_tick_end);
#undef MARK_AUDIO_MEMBER

    for (index = 0; index < sizeof(*info); ++index) {
        if (used[index] == 0 && representation[index] != 0) {
            fprintf(stderr,
                    "A/V consumer assertion failed: successful audio copy left metadata padding byte %zu nonzero\n",
                    index);
            return 0;
        }
    }
    return 1;
}

static int audio_not_ready_preserves_outputs(cv_machine *machine,
                                             int16_t *samples,
                                             cv_audio_block_info *info) {
    int16_t *sample_snapshot = NULL;
    unsigned char info_snapshot[sizeof(*info)];
    size_t index;
    cv_status status;

    sample_snapshot = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*sample_snapshot));
    if (sample_snapshot == NULL) {
        report_failure("could not allocate the audio refusal snapshot");
        return 0;
    }
    for (index = 0; index < (size_t)AV_SAMPLE_CAPACITY; ++index) {
        samples[index] = (int16_t)INT16_C(0x3535);
    }
    memset(info, 0x6B, sizeof(*info));
    memcpy(sample_snapshot, samples,
           (size_t)AV_SAMPLE_CAPACITY * sizeof(*samples));
    memcpy(info_snapshot, info, sizeof(*info));
    status = cv_machine_copy_audio_block(
        machine, samples, AV_SAMPLE_CAPACITY, info);
    if (status != CV_STATUS_AUDIO_NOT_READY) {
        fprintf(stderr,
                "A/V consumer assertion failed: pre-advance audio expected AUDIO_NOT_READY, got %s (%d)\n",
                status_name(status), (int)status);
        free(sample_snapshot);
        return 0;
    }
    if (memcmp(samples, sample_snapshot,
               (size_t)AV_SAMPLE_CAPACITY * sizeof(*samples)) != 0 ||
        memcmp(info, info_snapshot, sizeof(*info)) != 0) {
        report_failure("AUDIO_NOT_READY modified caller sample or metadata bytes");
        free(sample_snapshot);
        return 0;
    }
    free(sample_snapshot);
    return 1;
}

static uint64_t sample_event_tick(uint64_t sample_number) {
    const uint64_t numerator = sample_number * AV_CPU_CLOCK_HZ;
    return (numerator + (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ - UINT64_C(1)) /
           (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ;
}

/* The averaging rule, written here independently of the core: sample k is the
   mean of the output over the ticks after boundary k up to and including
   boundary k+1, truncated toward zero. */
typedef int (*av_level)(uint64_t tick, const char *vector);

static int16_t averaged_sample(uint64_t index, av_level level, const char *vector) {
    const uint64_t first = sample_event_tick(index) + UINT64_C(1);
    const uint64_t last = sample_event_tick(index + UINT64_C(1));
    int32_t sum = 0;
    uint64_t tick;
    for (tick = first; tick <= last; ++tick) sum += level(tick, vector);
    return (int16_t)(sum / (int32_t)(last - first + UINT64_C(1)));
}

/* Period 52: silent until the volume write, then toggling every 832 ticks. */
static int boot_tone_level(uint64_t tick, const char *vector) {
    (void)vector;
    if (tick < AV_SOUND_ACCEPTANCE_TICKS[3]) return 0;
    return ((tick / AV_TONE_HALF_PERIOD_TICKS) & UINT64_C(1)) != 0 ? 4096 : -4096;
}

/* Period 36, its volume opened by the fifth write on tick 244. */
static int continuation_tone_level(uint64_t tick, const char *vector) {
    (void)vector;
    if (tick < UINT64_C(244)) return 0;
    return ((tick / UINT64_C(576)) & UINT64_C(1)) != 0 ? 4096 : -4096;
}

/* 512-tick shifts counted from the control write; silent until the volume
   write. The probe ends before the 33rd shift. */
static int noise_level(uint64_t tick, const char *vector) {
    uint64_t shifts;
    if (tick < AV_SOUND_ACCEPTANCE_TICKS[1]) return 0;
    shifts = (tick - AV_SOUND_ACCEPTANCE_TICKS[0] + UINT64_C(1)) / UINT64_C(512);
    return shifts != 0 && shifts <= 32u && vector[shifts - 1u] != '0' ? 4096 : -4096;
}

/* Full volume from tick 193 until the mute write on tick 244. */
static int tone_mute_level(uint64_t tick, const char *vector) {
    (void)vector;
    return tick >= AV_SOUND_ACCEPTANCE_TICKS[3] && tick < UINT64_C(244) ? -4096 : 0;
}

static unsigned int audio_literal_group_count(unsigned int groups) {
    static const unsigned int required_groups[] = {
        AV_LITERAL_BOOT_TONE,
        AV_LITERAL_CONTINUATION_TONE,
        AV_LITERAL_PERIODIC_NOISE,
        AV_LITERAL_WHITE_NOISE,
        AV_LITERAL_TONE_MUTE
    };
    unsigned int count = 0;
    size_t index;
    for (index = 0; index < sizeof(required_groups) / sizeof(required_groups[0]); ++index) {
        if ((groups & required_groups[index]) != 0) ++count;
    }
    return count;
}

static int audio_matches_literal_boot_oracle(
    const int16_t *samples, const cv_audio_block_info *info) {
    uint64_t expected_sample_count;
    uint64_t volume_accept_tick = AV_SOUND_ACCEPTANCE_TICKS[3];
    uint32_t index;

    for (index = 0; index < 4u; ++index) {
        if (AV_SOUND_ACCEPTANCE_TICKS[index] == 0 ||
            AV_SOUND_ACCEPTANCE_TICKS[index] >= AV_TONE_HALF_PERIOD_TICKS ||
            (index != 0 && AV_SOUND_ACCEPTANCE_TICKS[index] <=
                               AV_SOUND_ACCEPTANCE_TICKS[index - 1u])) {
            report_failure("literal PSG boot-acceptance schedule is invalid");
            return 0;
        }
    }
    if (volume_accept_tick >= UINT64_C(299)) {
        report_failure("volume enable did not precede the frozen tick-299 PCM boundary");
        return 0;
    }

    expected_sample_count =
        (AV_EXPECTED_TICKS * (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ) /
        AV_CPU_CLOCK_HZ;
    if (info->sample_count != expected_sample_count) {
        fprintf(stderr,
                "A/V sample count expected %llu actual %u\n",
                (unsigned long long)expected_sample_count,
                (unsigned int)info->sample_count);
        return 0;
    }
    for (index = 0; index < info->sample_count; ++index) {
        const uint64_t event_tick = sample_event_tick((uint64_t)index + 1u);
        const int16_t expected = averaged_sample(index, boot_tone_level, NULL);
        if (samples[index] != expected) {
            fprintf(stderr,
                    "A/V PCM mismatch sample=%u event_tick=%llu expected=%d actual=%d\n",
                    (unsigned int)index, (unsigned long long)event_tick,
                    (int)expected, (int)samples[index]);
            return 0;
        }
    }
    return 1;
}

static int check_audio(cv_machine *machine, int16_t **out_samples,
                       cv_audio_block_info *out_info,
                       av_work_counter *work) {
    int16_t *samples = NULL;
    cv_audio_block_info info;
    cv_status status;
    size_t index;

    samples = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*samples));
    if (samples == NULL) {
        report_failure("could not allocate bounded copied PCM storage");
        return 0;
    }
    if (!audio_not_ready_preserves_outputs(machine, samples, &info)) {
        free(samples);
        return 0;
    }
    if (!advance_counted(machine, AV_EXPECTED_TICKS, work, NULL)) {
        free(samples);
        return 0;
    }
    memset(&info, 0x9D, sizeof(info));
    status = cv_machine_copy_audio_block(machine, samples,
                                         AV_SAMPLE_CAPACITY, &info);
    if (status != CV_STATUS_OK) {
        fail_status("copy two-field audio block", status);
        free(samples);
        return 0;
    }
    if (info.sample_count <= AV_SAMPLE_CAPACITY) {
        for (index = info.sample_count; index < (size_t)AV_SAMPLE_CAPACITY; ++index) {
            if (samples[index] != (int16_t)INT16_C(0x3535)) {
                report_failure("successful audio copy modified excess sample capacity");
                free(samples);
                return 0;
            }
        }
    }
    if (info.sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
        info.format != CV_AUDIO_FORMAT_S16_MONO ||
        info.first_sample_index != 0 ||
        info.guest_tick_begin != 0 ||
        info.guest_tick_end != AV_EXPECTED_TICKS ||
        info.reserved != 0 ||
        info.sample_count > AV_SAMPLE_CAPACITY ||
        !audio_metadata_padding_is_zero(&info) ||
        !audio_matches_literal_boot_oracle(samples, &info)) {
        if (info.sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
            info.format != CV_AUDIO_FORMAT_S16_MONO ||
            info.first_sample_index != 0 ||
            info.guest_tick_begin != 0 ||
            info.guest_tick_end != AV_EXPECTED_TICKS ||
            info.reserved != 0 || info.sample_count > AV_SAMPLE_CAPACITY) {
            fprintf(stderr,
                    "A/V block metadata mismatch rate=%u format=%u count=%u first=%llu interval=(%llu,%llu] reserved=%u\n",
                    (unsigned int)info.sample_rate_hz,
                    (unsigned int)info.format,
                    (unsigned int)info.sample_count,
                    (unsigned long long)info.first_sample_index,
                    (unsigned long long)info.guest_tick_begin,
                    (unsigned long long)info.guest_tick_end,
                    (unsigned int)info.reserved);
        }
        free(samples);
        return 0;
    }
    *out_samples = samples;
    *out_info = info;
    return 1;
}

static int check_guest_ram(const cv_machine *machine) {
    static const uint16_t scan_addresses[4] = {
        AV_RAM_SCAN_P1_JOYSTICK, AV_RAM_SCAN_P2_JOYSTICK,
        AV_RAM_SCAN_P1_KEYPAD, AV_RAM_SCAN_P2_KEYPAD
    };
    unsigned int index;

    for (index = 0; index < 4u; ++index) {
        if (!byte_is(machine, scan_addresses[index], AV_NEUTRAL_SCAN[index],
                     "neutral controller scan")) {
            return 0;
        }
    }
    return word_is(machine, AV_RAM_SCAN_COUNT_LOW, UINT16_C(2),
                   "completed scan count") &&
           word_is(machine, AV_RAM_NMI_COUNT_LOW, UINT16_C(2),
                   "acknowledged VDP NMI count") &&
           byte_is(machine, AV_RAM_LAST_VDP_STATUS, UINT8_C(0x80),
                   "last acknowledged VDP status") &&
           byte_is(machine, AV_RAM_SOUND_READY, UINT8_C(0x34),
                   "sound setup completion") &&
           byte_is(machine, AV_RAM_SETUP_MARKER, UINT8_C(0xA5),
                   "guest setup marker");
}

static int pixels_match_literal_oracle(const uint8_t *pixels) {
    unsigned int y;
    unsigned int x;

    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t expected = UINT8_C(4);
            if (y < 8u && x < 32u) {
                const unsigned int tile = x / 8u;
                const unsigned int bit = 7u - (x % 8u);
                if ((AV_NEUTRAL_SCAN[tile] & (uint8_t)(1u << bit)) != 0) {
                    expected = UINT8_C(2);
                }
            }
            if (pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                fprintf(stderr,
                        "A/V pixel mismatch at (%u,%u): expected %u actual %u\n",
                        x, y, (unsigned int)expected,
                        (unsigned int)pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x]);
                return 0;
            }
        }
    }
    return 1;
}

static int check_video(cv_machine *machine) {
    uint8_t *pixels = NULL;
    cv_video_frame_info info;
    cv_status status;
    int result = 0;

    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (pixels == NULL) {
        report_failure("could not allocate the full indexed frame buffer");
        return 0;
    }
    status = cv_machine_copy_video_frame(machine, pixels,
                                         CV_VIDEO_PIXEL_BYTES, &info);
    if (status != CV_STATUS_OK) {
        fail_status("copy coordinated indexed frame", status);
        goto cleanup;
    }
    if (info.width != CV_VIDEO_WIDTH || info.height != CV_VIDEO_HEIGHT ||
        info.row_bytes != CV_VIDEO_ROW_BYTES ||
        info.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info.frame_number != UINT64_C(2) ||
        info.completed_at_tick != AV_EXPECTED_TICKS) {
        fprintf(stderr,
                "A/V frame metadata mismatch frame=%llu tick=%llu width=%u height=%u stride=%u bytes=%u format=%u\n",
                (unsigned long long)info.frame_number,
                (unsigned long long)info.completed_at_tick,
                (unsigned int)info.width, (unsigned int)info.height,
                (unsigned int)info.row_bytes, (unsigned int)info.pixel_bytes,
                (unsigned int)info.format);
        goto cleanup;
    }
    if (!pixels_match_literal_oracle(pixels)) goto cleanup;
    result = 1;

cleanup:
    free(pixels);
    return result;
}

static int create_machine_from_cartridge(const uint8_t *cartridge,
                                         cv_machine **out_machine) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_controller_inputs neutral;
    cv_status status;

    *out_machine = NULL;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fail_status("create bounded audio probe machine", status);
        return 0;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        fail_status("load bounded audio probe guest", status);
        cv_machine_destroy(machine);
        return 0;
    }
    memset(&neutral, 0, sizeof(neutral));
    status = cv_machine_set_controller_inputs(machine, &neutral);
    if (status != CV_STATUS_OK) {
        fail_status("set neutral audio probe inputs", status);
        cv_machine_destroy(machine);
        return 0;
    }
    *out_machine = machine;
    return 1;
}

static int audio_info_is(const cv_audio_block_info *info, uint32_t count,
                         uint64_t first, uint64_t begin, uint64_t end) {
    return info->sample_rate_hz == CV_AUDIO_SAMPLE_RATE_HZ &&
           info->format == CV_AUDIO_FORMAT_S16_MONO &&
           info->sample_count == count && info->reserved == 0 &&
           info->first_sample_index == first &&
           info->guest_tick_begin == begin && info->guest_tick_end == end &&
           audio_metadata_padding_is_zero(info);
}

static int audio_infos_match(const cv_audio_block_info *left,
                             const cv_audio_block_info *right) {
    return left->sample_rate_hz == right->sample_rate_hz &&
           left->format == right->format &&
           left->sample_count == right->sample_count &&
           left->reserved == right->reserved &&
           left->first_sample_index == right->first_sample_index &&
           left->guest_tick_begin == right->guest_tick_begin &&
           left->guest_tick_end == right->guest_tick_end;
}

static int copy_audio_equal(cv_machine *left, cv_machine *right) {
    int16_t *left_samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*left_samples));
    int16_t *right_samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*right_samples));
    cv_audio_block_info left_info;
    cv_audio_block_info right_info;
    int result = 0;

    if (left_samples == NULL || right_samples == NULL) {
        report_failure("could not allocate paired audio comparison buffers");
        goto cleanup;
    }
    if (cv_machine_copy_audio_block(left, left_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &left_info) != CV_STATUS_OK ||
        cv_machine_copy_audio_block(right, right_samples,
                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                    &right_info) != CV_STATUS_OK ||
        left_info.sample_count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        right_info.sample_count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        !audio_infos_match(&left_info, &right_info) ||
        memcmp(left_samples, right_samples,
               (size_t)left_info.sample_count * sizeof(*left_samples)) != 0) {
        report_failure("paired public audio blocks diverged after copy/refusal activity");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(right_samples);
    free(left_samples);
    return result;
}

static int test_public_audio_contract(const uint8_t *fixture,
                                      av_work_counter *work) {
    cv_machine *subject = NULL;
    cv_machine *control = NULL;
    cv_audio_block_info info;
    cv_audio_block_info info_before;
    cv_advance_result advance_result;
    cv_advance_result advance_before;
    int16_t *not_ready_samples = NULL;
    int16_t *control_latest_samples = NULL;
    cv_audio_block_info control_latest_info;
    int16_t sample_scratch[4];
    unsigned char raw_before[sizeof(cv_audio_block_info)];
    uint8_t short_replacement = UINT8_C(0x76);
    int result = 0;

    not_ready_samples = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*not_ready_samples));
    control_latest_samples = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*control_latest_samples));
    if (not_ready_samples == NULL || control_latest_samples == NULL ||
        !create_machine_from_cartridge(fixture, &subject) ||
        !create_machine_from_cartridge(fixture, &control)) {
        report_failure("could not construct paired public audio contract machines");
        goto cleanup;
    }
    if (!audio_not_ready_preserves_outputs(subject, not_ready_samples, &info)) {
        goto cleanup;
    }

    memset(&info, 0x5C, sizeof(info));
    memcpy(&info_before, &info, sizeof(info));
    if (cv_machine_copy_audio_block(NULL, NULL, 1, NULL) !=
            CV_STATUS_INVALID_ARGUMENT ||
        cv_machine_copy_audio_block(NULL, sample_scratch, 4, &info) !=
            CV_STATUS_INVALID_ARGUMENT ||
        cv_machine_copy_audio_block(subject, sample_scratch, 4, NULL) !=
            CV_STATUS_INVALID_ARGUMENT ||
        cv_machine_copy_audio_block(subject, NULL, 1, &info) !=
            CV_STATUS_INVALID_ARGUMENT ||
        cv_machine_copy_audio_block(subject, NULL, 0, &info) !=
            CV_STATUS_AUDIO_NOT_READY ||
        memcmp(&info, &info_before, sizeof(info)) != 0) {
        report_failure("audio copy did not apply null and unavailable precedence");
        goto cleanup;
    }
    memset(sample_scratch, 0x3636, sizeof(sample_scratch));
    if (!advance_counted(subject, UINT64_C(74), work, NULL) ||
        !advance_counted(control, UINT64_C(74), work, NULL)) {
        goto cleanup;
    }
    memset(&info, 0xA5, sizeof(info));
    if (cv_machine_copy_audio_block(subject, NULL, 0, &info) != CV_STATUS_OK ||
        !audio_info_is(&info, 0, 0, 0, 74) ||
        cv_machine_copy_audio_block(subject, NULL, 1, &info) !=
            CV_STATUS_INVALID_ARGUMENT ||
        !audio_info_is(&info, 0, 0, 0, 74)) {
        report_failure("ready-empty audio or its null-span validation was incorrect");
        goto cleanup;
    }
    if (cv_machine_copy_audio_block(subject, sample_scratch, 0, &info) !=
            CV_STATUS_OK ||
        !audio_info_is(&info, 0, 0, 0, 74) ||
        memcmp(sample_scratch, (int16_t[4]){INT16_C(0x3636), INT16_C(0x3636),
                                           INT16_C(0x3636), INT16_C(0x3636)},
               sizeof(sample_scratch)) != 0) {
        report_failure("ready-empty audio wrote sample storage or rejected a zero extent");
        goto cleanup;
    }

    if (!advance_counted(subject, 1, work, NULL) ||
        !advance_counted(control, 1, work, NULL)) {
        goto cleanup;
    }
    {
        struct sample_canaries {
            uint16_t before;
            int16_t values[4];
            uint16_t after;
        } guarded;
        memset(&guarded, 0, sizeof(guarded));
        guarded.before = UINT16_C(0xA55A);
        guarded.after = UINT16_C(0x5AA5);
        for (size_t index = 0; index < 4; ++index) {
            guarded.values[index] = (int16_t)INT16_C(0x3535);
        }
        memset(&info, 0xA5, sizeof(info));
        if (cv_machine_copy_audio_block(subject, guarded.values, 4, &info) !=
                CV_STATUS_OK ||
            !audio_info_is(&info, 1, 0, 74, 75) ||
            guarded.values[0] != 0 ||
            guarded.values[1] != (int16_t)INT16_C(0x3535) ||
            guarded.values[2] != (int16_t)INT16_C(0x3535) ||
            guarded.values[3] != (int16_t)INT16_C(0x3535) ||
            guarded.before != UINT16_C(0xA55A) ||
            guarded.after != UINT16_C(0x5AA5)) {
            report_failure("tick-75 sample, metadata, or caller canaries were incorrect");
            goto cleanup;
        }
    }

    if (!advance_counted(subject, 75, work, NULL) ||
        !advance_counted(control, 75, work, NULL)) {
        goto cleanup;
    }
    memset(sample_scratch, 0x35, sizeof(sample_scratch));
    memset(&info, 0x6C, sizeof(info));
    memcpy(raw_before, &info, sizeof(info));
    if (cv_machine_copy_audio_block(subject, NULL, 0, &info) !=
            CV_STATUS_INVALID_ARGUMENT ||
        memcmp(&info, raw_before, sizeof(info)) != 0) {
        report_failure("ready nonempty audio did not reject null samples first");
        goto cleanup;
    }
    memcpy(raw_before, &info, sizeof(info));
    if (cv_machine_copy_audio_block(subject, sample_scratch, 0, &info) !=
            CV_STATUS_AUDIO_BUFFER_TOO_SMALL ||
        memcmp(&info, raw_before, sizeof(info)) != 0 ||
        sample_scratch[0] != (int16_t)INT16_C(0x3535)) {
        report_failure("short audio capacity did not preserve all caller bytes");
        goto cleanup;
    }
    if (cv_machine_copy_audio_block(subject, sample_scratch, 1, &info) !=
            CV_STATUS_OK ||
        !audio_info_is(&info, 1, 1, 75, 150) || sample_scratch[0] != 0 ||
        sample_scratch[1] != (int16_t)INT16_C(0x3535)) {
        report_failure("exact-capacity audio copy did not write only its single sample");
        goto cleanup;
    }
    {
        union overlapping_outputs {
            cv_audio_block_info info;
            int16_t sample_words[sizeof(cv_audio_block_info) / sizeof(int16_t) + 2];
        } overlap;
        unsigned char before[sizeof(overlap)];
        memset(&overlap, 0x47, sizeof(overlap));
        memcpy(before, &overlap, sizeof(overlap));
        if (cv_machine_copy_audio_block(
                subject, overlap.sample_words, 1, &overlap.info) !=
                CV_STATUS_INVALID_ARGUMENT ||
            memcmp(&overlap, before, sizeof(overlap)) != 0) {
            report_failure("overlapping copied samples and metadata were not rejected atomically");
            goto cleanup;
        }
    }
    if (UINTPTR_MAX > (uintptr_t)sizeof(int16_t)) {
        int16_t *overflowing = (int16_t *)(uintptr_t)(UINTPTR_MAX - 1u);
        memset(&info, 0x72, sizeof(info));
        memcpy(raw_before, &info, sizeof(info));
        if (cv_machine_copy_audio_block(subject, overflowing, 1, &info) !=
                CV_STATUS_INVALID_ARGUMENT ||
            memcmp(&info, raw_before, sizeof(info)) != 0) {
            report_failure("audio copied-span address overflow was not refused without writes");
            goto cleanup;
        }
    }
    memset(sample_scratch, 0x35, sizeof(sample_scratch));
    memset(&info, 0xA5, sizeof(info));
    if (cv_machine_copy_audio_block(subject, sample_scratch, 4, &info) !=
            CV_STATUS_OK ||
        !audio_info_is(&info, 1, 1, 75, 150) || sample_scratch[0] != 0 ||
        sample_scratch[1] != (int16_t)INT16_C(0x3535) ||
        sample_scratch[3] != (int16_t)INT16_C(0x3535)) {
        report_failure("exact interval copy or untouched excess capacity was wrong");
        goto cleanup;
    }
    {
        int16_t repeated[4] = {(int16_t)INT16_C(0x3535),
                               (int16_t)INT16_C(0x3535),
                               (int16_t)INT16_C(0x3535),
                               (int16_t)INT16_C(0x3535)};
        cv_audio_block_info repeated_info;
        memset(&repeated_info, 0xA5, sizeof(repeated_info));
        if (cv_machine_copy_audio_block(subject, repeated, 1, &repeated_info) !=
                CV_STATUS_OK ||
            !audio_infos_match(&info, &repeated_info) || repeated[0] != 0 ||
            repeated[1] != (int16_t)INT16_C(0x3535)) {
            report_failure("repeated audio copy consumed output or changed its extent");
            goto cleanup;
        }
    }

    memset(&advance_result, 0xA5, sizeof(advance_result));
    memcpy(&advance_before, &advance_result, sizeof(advance_result));
    if (cv_machine_advance(subject, 0, &advance_result) !=
            CV_STATUS_INVALID_ARGUMENT ||
        memcmp(&advance_result, &advance_before, sizeof(advance_result)) != 0 ||
        cv_machine_advance(subject, (uint64_t)CV_MAX_ADVANCE_TICKS + 1u,
                           &advance_result) != CV_STATUS_INVALID_ARGUMENT ||
        memcmp(&advance_result, &advance_before, sizeof(advance_result)) != 0 ||
        cv_machine_load_flat_cartridge(
            subject, (cv_byte_span){&short_replacement, 0}) !=
            CV_STATUS_CONTENT_INVALID ||
        !copy_audio_equal(subject, control)) {
        report_failure("refused advance/replacement changed the live public audio block");
        goto cleanup;
    }

    if (!advance_counted(subject, 100, work, NULL) ||
        !advance_counted(control, 100, work, NULL) ||
        !copy_audio_equal(subject, control)) {
        report_failure("machine continuation diverged after public refusal checks");
        goto cleanup;
    }
    {
        int16_t last_sample[4];
        cv_audio_block_info last_info;
        memset(last_sample, 0x35, sizeof(last_sample));
        memset(&last_info, 0xA5, sizeof(last_info));
        if (cv_machine_copy_audio_block(subject, last_sample, 4, &last_info) !=
                CV_STATUS_OK ||
            !audio_info_is(&last_info, 1, 2, 150, 250) ||
            last_sample[1] != (int16_t)INT16_C(0x3535)) {
            fprintf(stderr,
                    "AUDIO_SAMPLE block interval expected=(150,250] first=2 count=1 actual=(%llu,%llu] first=%llu count=%u\n",
                    (unsigned long long)last_info.guest_tick_begin,
                    (unsigned long long)last_info.guest_tick_end,
                    (unsigned long long)last_info.first_sample_index,
                    (unsigned int)last_info.sample_count);
            report_failure("post-refusal tone phase or latest-block overwrite was incorrect");
            goto cleanup;
        }
        if (last_sample[0] != AV_LITERAL_TONE_SAMPLE_TICK_224) {
            fprintf(stderr,
                    "AUDIO_SAMPLE tone sample=2 tick=224 expected=%d actual=%d\n",
                    (int)AV_LITERAL_TONE_SAMPLE_TICK_224, (int)last_sample[0]);
            goto cleanup;
        }
    }
    if (!advance_counted(subject, AV_EXPECTED_TICKS - UINT64_C(250), work, NULL) ||
        !advance_counted(control, AV_EXPECTED_TICKS - UINT64_C(250), work, NULL) ||
        !check_guest_ram(subject) || !check_guest_ram(control) ||
        !check_video(subject) || !check_video(control) ||
        !copy_audio_equal(subject, control)) {
        report_failure("copy/refusal activity changed later RAM, frame, NMI, or PCM progress");
        goto cleanup;
    }
    memset(control_latest_samples, 0x35,
           (size_t)AV_SAMPLE_CAPACITY * sizeof(*control_latest_samples));
    if (cv_machine_copy_audio_block(control, control_latest_samples,
                                    AV_SAMPLE_CAPACITY,
                                    &control_latest_info) != CV_STATUS_OK) {
        report_failure("could not retain the independent handle's latest PCM block");
        goto cleanup;
    }
    if (cv_machine_load_flat_cartridge(
            subject, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) !=
            CV_STATUS_OK ||
        !audio_not_ready_preserves_outputs(subject, not_ready_samples, &info) ||
        !advance_counted(subject, 250, work, NULL)) {
        report_failure("successful live-content replacement did not start a fresh audio session");
        goto cleanup;
    }
    {
        int16_t live_samples[4];
        memset(live_samples, 0x35, sizeof(live_samples));
        if (cv_machine_copy_audio_block(subject, live_samples, 4, &info) !=
                CV_STATUS_OK ||
            !audio_info_is(&info, 3, 0, 0, 250) ||
            live_samples[0] != 0 || live_samples[1] != 0 ||
            live_samples[2] != AV_LITERAL_TONE_SAMPLE_TICK_224) {
            report_failure("replacement guest did not publish a fresh live PSG block");
            goto cleanup;
        }
    }
    if (cv_machine_reset(subject) != CV_STATUS_OK ||
        !audio_not_ready_preserves_outputs(subject, not_ready_samples, &info) ||
        !advance_counted(subject, 74, work, NULL)) {
        report_failure("reset did not invalidate live audio and restart sample indexing");
        goto cleanup;
    }
    memset(&info, 0xA5, sizeof(info));
    if (cv_machine_copy_audio_block(subject, NULL, 0, &info) != CV_STATUS_OK ||
        !audio_info_is(&info, 0, 0, 0, 74) ||
        cv_machine_copy_audio_block(control, not_ready_samples,
                                    AV_SAMPLE_CAPACITY, &info) !=
            CV_STATUS_OK ||
        !audio_infos_match(&info, &control_latest_info) ||
        memcmp(not_ready_samples, control_latest_samples,
               (size_t)control_latest_info.sample_count * sizeof(*not_ready_samples)) != 0) {
        report_failure("reset/replacement index or independent handle ownership was incorrect");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(control_latest_samples);
    free(not_ready_samples);
    cv_machine_destroy(control);
    cv_machine_destroy(subject);
    return result;
}

static size_t emit_sound_probe(uint8_t *cartridge, const uint8_t *writes,
                               size_t write_count) {
    size_t offset = 0;
    size_t index;
    memset(cartridge, 0, CV_CARTRIDGE_SIZE_BYTES);
    cartridge[offset++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cartridge[offset++] = UINT8_C(0xFF);
    cartridge[offset++] = UINT8_C(0x7F);
    for (index = 0; index < write_count; ++index) {
        cartridge[offset++] = UINT8_C(0x3E); /* LD A,n */
        cartridge[offset++] = writes[index];
        cartridge[offset++] = UINT8_C(0xD3); /* OUT (n),A */
        cartridge[offset++] = UINT8_C(0xE0); /* PSG through every E0-FF alias */
    }
    cartridge[offset] = UINT8_C(0x76); /* HALT; devices continue to advance. */
    return offset + 1;
}

static int run_audio_probe(const uint8_t *writes, size_t write_count,
                           uint64_t ticks, av_work_counter *work,
                           int16_t **out_samples,
                           cv_audio_block_info *out_info) {
    uint8_t cartridge[CV_CARTRIDGE_SIZE_BYTES];
    cv_machine *machine = NULL;
    int16_t *samples = NULL;
    cv_audio_block_info info;
    cv_status status;
    uint32_t expected_count;
    int result = 0;

    (void)emit_sound_probe(cartridge, writes, write_count);
    samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*samples));
    if (samples == NULL || !create_machine_from_cartridge(cartridge, &machine)) {
        report_failure("could not allocate or create an original bounded PSG probe");
        goto cleanup;
    }
    if (!audio_not_ready_preserves_outputs(machine, samples, &info) ||
        !advance_counted(machine, ticks, work, NULL)) {
        goto cleanup;
    }
    memset(samples, 0x35, (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*samples));
    memset(&info, 0xA5, sizeof(info));
    status = cv_machine_copy_audio_block(machine, samples,
                                         CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                         &info);
    if (status != CV_STATUS_OK) {
        fail_status("copy original sound-probe PCM", status);
        goto cleanup;
    }
    expected_count = (uint32_t)(ticks * (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ /
                                AV_CPU_CLOCK_HZ);
    if (!audio_info_is(&info, expected_count, 0, 0, ticks)) {
        report_failure("original sound-probe PCM metadata did not match guest timing");
        goto cleanup;
    }
    *out_samples = samples;
    *out_info = info;
    samples = NULL;
    result = 1;

cleanup:
    cv_machine_destroy(machine);
    free(samples);
    return result;
}

static int test_literal_audio_probes(av_work_counter *work,
                                    unsigned int *literal_groups) {
    static const uint8_t continuation_tone_writes[] = {
        UINT8_C(0x3F), UINT8_C(0x84), UINT8_C(0x03), UINT8_C(0x02), UINT8_C(0x90)
    };
    static const uint8_t periodic_noise_writes[] = {UINT8_C(0xE0), UINT8_C(0xF0)};
    static const uint8_t white_noise_writes[] = {UINT8_C(0xE4), UINT8_C(0xF0)};
    static const uint8_t tone_mute_writes[] = {
        UINT8_C(0x3F), UINT8_C(0x84), UINT8_C(0x03), UINT8_C(0x90), UINT8_C(0x9F)
    };
    static const char periodic_bits[] = "00000000000000100000000000000100";
    static const char white_bits[] = "00000000000000100000000000001100";
    const uint8_t no_writes = 0;
    int16_t *samples = NULL;
    cv_audio_block_info info;
    size_t index;

    if (literal_groups == NULL) {
        report_failure("literal audio-group accounting needs an output mask");
        return 0;
    }

    if (!run_audio_probe(&no_writes, 0, AV_NOISE_PROBE_TICKS, work,
                         &samples, &info)) {
        return 0;
    }
    for (index = 0; index < info.sample_count; ++index) {
        if (samples[index] != 0) {
            free(samples);
            report_failure("a positive-length reset-silence probe emitted nonzero PCM");
            return 0;
        }
    }
    free(samples);
    samples = NULL;

    if (!run_audio_probe(continuation_tone_writes,
                         sizeof(continuation_tone_writes) /
                             sizeof(continuation_tone_writes[0]),
                         AV_NOISE_PROBE_TICKS, work, &samples, &info)) {
        return 0;
    }
    for (index = 0; index < info.sample_count; ++index) {
        const uint64_t event_tick = sample_event_tick((uint64_t)index + 1u);
        const int16_t expected =
            averaged_sample(index, continuation_tone_level, NULL);
        if (samples[index] != expected) {
            fprintf(stderr,
                    "AUDIO_SAMPLE continuation sample=%zu tick=%llu expected=%d actual=%d\n",
                    index, (unsigned long long)event_tick,
                    (int)expected, (int)samples[index]);
            free(samples);
            return 0;
        }
    }
    free(samples);
    samples = NULL;
    *literal_groups |= AV_LITERAL_CONTINUATION_TONE;

    for (unsigned int mode = 0; mode < 2; ++mode) {
        const uint8_t *writes = mode == 0 ? periodic_noise_writes : white_noise_writes;
        const char *vector = mode == 0 ? periodic_bits : white_bits;
        if (!run_audio_probe(writes, 2, AV_NOISE_PROBE_TICKS, work,
                             &samples, &info)) {
            return 0;
        }
        for (index = 0; index < info.sample_count; ++index) {
            const uint64_t event_tick = sample_event_tick((uint64_t)index + 1u);
            const unsigned int shift_count =
                event_tick >= AV_SOUND_ACCEPTANCE_TICKS[0]
                    ? (unsigned int)((event_tick - AV_SOUND_ACCEPTANCE_TICKS[0] + 1u) / 512u)
                    : 0u;
            const int16_t expected = averaged_sample(index, noise_level, vector);
            if (shift_count > 32u) {
                free(samples);
                report_failure("noise literal probe exceeded its 32-bit expected vector");
                return 0;
            }
            if (samples[index] != expected) {
                fprintf(stderr,
                        "A/V noise literal mismatch mode=%u sample=%zu tick=%llu shift=%u expected=%d actual=%d\n",
                        mode, index, (unsigned long long)event_tick, shift_count,
                        (int)expected, (int)samples[index]);
                free(samples);
                return 0;
            }
        }
        free(samples);
        samples = NULL;
        *literal_groups |= mode == 0 ? AV_LITERAL_PERIODIC_NOISE
                                     : AV_LITERAL_WHITE_NOISE;
    }

    if (!run_audio_probe(tone_mute_writes,
                         sizeof(tone_mute_writes) / sizeof(tone_mute_writes[0]),
                         2000, work, &samples, &info)) {
        return 0;
    }
    if (info.sample_count < 8u) {
        free(samples);
        report_failure("tone/mute probe did not produce enough bounded PCM samples");
        return 0;
    }
    for (index = 0; index < info.sample_count; ++index) {
        const uint64_t event_tick = sample_event_tick((uint64_t)index + 1u);
        const int16_t expected = averaged_sample(index, tone_mute_level, NULL);
        if (samples[index] != expected) {
            fprintf(stderr,
                    "AUDIO_SAMPLE mute sample=%zu tick=%llu expected=%d actual=%d\n",
                    index, (unsigned long long)event_tick,
                    (int)expected, (int)samples[index]);
            free(samples);
            return 0;
        }
    }
    free(samples);
    *literal_groups |= AV_LITERAL_TONE_MUTE;
    return 1;
}

typedef struct replay_capture {
    int16_t samples[AV_REPLAY_SAMPLES];
    size_t sample_count;
    uint64_t tick_end;
} replay_capture;

static const uint8_t AV_REPLAY_EXPECTED_RAW[AV_REPLAY_EPOCHS][4] = {
    {UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F)},
    {UINT8_C(0x3E), UINT8_C(0x73), UINT8_C(0x7D), UINT8_C(0x36)},
    {UINT8_C(0x3C), UINT8_C(0x36), UINT8_C(0x3A), UINT8_C(0x31)},
    {UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F), UINT8_C(0x7F)}
};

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

static uint64_t samples_through_tick(uint64_t tick) {
    return tick * (uint64_t)CV_AUDIO_SAMPLE_RATE_HZ / AV_CPU_CLOCK_HZ;
}

static int capture_advance(cv_machine *machine, uint64_t ticks,
                           replay_capture *capture, int16_t *block_samples,
                           av_work_counter *work) {
    cv_audio_block_info info;
    const uint64_t begin = capture->tick_end;
    const uint64_t end = begin + ticks;
    const uint64_t first = samples_through_tick(begin);
    const uint64_t expected_count = samples_through_tick(end) - first;
    cv_status status;

    if (!advance_counted(machine, ticks, work, NULL)) return 0;
    memset(block_samples, 0x35,
           (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*block_samples));
    memset(&info, 0xA5, sizeof(info));
    status = cv_machine_copy_audio_block(machine, block_samples,
                                         CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                         &info);
    if (status != CV_STATUS_OK || expected_count > CV_AUDIO_MAX_SAMPLES_PER_ADVANCE ||
        info.sample_rate_hz != CV_AUDIO_SAMPLE_RATE_HZ ||
        info.format != CV_AUDIO_FORMAT_S16_MONO ||
        info.sample_count != (uint32_t)expected_count || info.reserved != 0 ||
        info.first_sample_index != first || info.guest_tick_begin != begin ||
        info.guest_tick_end != end ||
        !audio_metadata_padding_is_zero(&info) ||
        capture->sample_count + (size_t)info.sample_count > AV_REPLAY_SAMPLES) {
        fprintf(stderr,
                "A/V replay block mismatch interval=(%llu,%llu] status=%s samples=%u expected=%llu first=%llu expected_first=%llu\n",
                (unsigned long long)begin, (unsigned long long)end,
                status_name(status), (unsigned int)info.sample_count,
                (unsigned long long)expected_count,
                (unsigned long long)info.first_sample_index,
                (unsigned long long)first);
        return 0;
    }
    memcpy(capture->samples + capture->sample_count, block_samples,
           (size_t)info.sample_count * sizeof(*block_samples));
    capture->sample_count += (size_t)info.sample_count;
    capture->tick_end = end;
    return 1;
}

static int replay_ram_matches(const cv_machine *machine, unsigned int epoch) {
    const uint16_t scans = (uint16_t)(2u * (epoch + 1u));
    unsigned int index;
    for (index = 0; index < 4u; ++index) {
        static const uint16_t addresses[4] = {
            AV_RAM_SCAN_P1_JOYSTICK, AV_RAM_SCAN_P2_JOYSTICK,
            AV_RAM_SCAN_P1_KEYPAD, AV_RAM_SCAN_P2_KEYPAD
        };
        if (!byte_is(machine, addresses[index], AV_REPLAY_EXPECTED_RAW[epoch][index],
                     "epoch controller scan")) {
            return 0;
        }
    }
    return word_is(machine, AV_RAM_SCAN_COUNT_LOW, scans, "epoch scan count") &&
           word_is(machine, AV_RAM_NMI_COUNT_LOW, scans, "epoch VDP NMI count") &&
           byte_is(machine, AV_RAM_LAST_VDP_STATUS, UINT8_C(0x80),
                   "epoch acknowledged status") &&
           byte_is(machine, AV_RAM_SOUND_READY, UINT8_C(0x34),
                   "epoch sound-ready marker") &&
           byte_is(machine, AV_RAM_SETUP_MARKER, UINT8_C(0xA5),
                   "epoch setup marker");
}

static int replay_pixels_match(const uint8_t *pixels, const uint8_t raw[4]) {
    unsigned int y;
    unsigned int x;
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            uint8_t expected = UINT8_C(4);
            if (y < 8u && x < 32u) {
                const uint8_t value = raw[x / 8u];
                const unsigned int bit = 7u - (x % 8u);
                if ((value & (uint8_t)(1u << bit)) != 0) expected = UINT8_C(2);
            }
            if (pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x] != expected) {
                fprintf(stderr,
                        "A/V replay pixel mismatch at (%u,%u) expected=%u actual=%u\n",
                        x, y, (unsigned int)expected,
                        (unsigned int)pixels[(size_t)y * CV_VIDEO_ROW_BYTES + x]);
                return 0;
            }
        }
    }
    return 1;
}

static int replay_epoch_matches(cv_machine *machine, unsigned int epoch,
                                uint8_t *pixels) {
    cv_video_frame_info info = {0};
    const uint64_t tick = (uint64_t)(epoch + 1u) * AV_EXPECTED_TICKS;
    if (!replay_ram_matches(machine, epoch)) return 0;
    if (cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES,
                                    &info) != CV_STATUS_OK ||
        info.width != CV_VIDEO_WIDTH || info.height != CV_VIDEO_HEIGHT ||
        info.row_bytes != CV_VIDEO_ROW_BYTES ||
        info.pixel_bytes != CV_VIDEO_PIXEL_BYTES ||
        info.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 ||
        info.frame_number != UINT64_C(2) * (epoch + 1u) ||
        info.completed_at_tick != tick ||
        !replay_pixels_match(pixels, AV_REPLAY_EXPECTED_RAW[epoch])) {
        fprintf(stderr,
                "A/V replay frame metadata mismatch epoch=%u frame=%llu tick=%llu expected_frame=%u expected_tick=%llu\n",
                epoch + 1u, (unsigned long long)info.frame_number,
                (unsigned long long)info.completed_at_tick,
                2u * (epoch + 1u), (unsigned long long)tick);
        return 0;
    }
    return 1;
}

static int set_epoch_inputs(cv_machine *machine, unsigned int epoch) {
    cv_controller_inputs inputs;
    cv_status status;
    inputs_for_epoch(epoch, &inputs);
    status = cv_machine_set_controller_inputs(machine, &inputs);
    if (status != CV_STATUS_OK) return fail_status("set replay epoch input", status);
    return 1;
}

static int run_epoch_replay(const uint8_t *fixture, replay_capture *capture,
                            int16_t *block_samples, uint8_t *pixels,
                            av_work_counter *work) {
    cv_machine *machine = NULL;
    unsigned int epoch;
    int result = 0;

    if (!create_machine_from_cartridge(fixture, &machine)) return 0;
    for (epoch = 0; epoch < AV_REPLAY_EPOCHS; ++epoch) {
        if (!set_epoch_inputs(machine, epoch) ||
            !capture_advance(machine, AV_EXPECTED_TICKS, capture,
                             block_samples, work) ||
            !replay_epoch_matches(machine, epoch, pixels)) {
            goto cleanup;
        }
    }
    result = capture->tick_end == AV_REPLAY_TICKS &&
             capture->sample_count == AV_REPLAY_SAMPLES;
    if (!result) report_failure("four-epoch replay did not produce 6408 indexed samples");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static void add_split_target(uint64_t targets[128], size_t *count,
                             uint64_t value) {
    size_t index;
    if (value == 0 || value >= AV_REPLAY_TICKS) return;
    for (index = 0; index < *count; ++index) {
        if (targets[index] == value) return;
        if (targets[index] > value) break;
    }
    if (*count >= 128u) return;
    for (size_t move = *count; move > index; --move) {
        targets[move] = targets[move - 1u];
    }
    targets[index] = value;
    ++*count;
}

static size_t build_split_targets(uint64_t targets[128]) {
    static const uint64_t sample_points[] = {
        1, 74, 75, 149, 150, 223, 224, 298, 299
    };
    size_t count = 0;
    size_t index;
    unsigned int field;
    for (index = 0; index < sizeof(AV_SOUND_ACCEPTANCE_TICKS) /
                            sizeof(AV_SOUND_ACCEPTANCE_TICKS[0]); ++index) {
        const uint64_t accepted = AV_SOUND_ACCEPTANCE_TICKS[index];
        add_split_target(targets, &count, accepted - 1u);
        add_split_target(targets, &count, accepted);
        add_split_target(targets, &count, accepted + 1u);
        add_split_target(targets, &count, accepted + 30u);
        add_split_target(targets, &count, accepted + 31u);
        add_split_target(targets, &count, accepted + 32u);
    }
    for (field = 0; field < AV_REPLAY_FIELDS; ++field) {
        const uint64_t base = (uint64_t)field * AV_FIELD_TICKS;
        for (index = 0; index < sizeof(sample_points) / sizeof(sample_points[0]); ++index) {
            add_split_target(targets, &count, base + sample_points[index]);
        }
        add_split_target(targets, &count, base + UINT64_C(43775));
        add_split_target(targets, &count, base + UINT64_C(43776));
        add_split_target(targets, &count, base + UINT64_C(43777));
        add_split_target(targets, &count, base + UINT64_C(44776));
        add_split_target(targets, &count, base + UINT64_C(59735));
        add_split_target(targets, &count, base + UINT64_C(59736));
        add_split_target(targets, &count, base + UINT64_C(59737));
    }
    return count;
}

static int partial_field_matches(cv_machine *machine, unsigned int field_index,
                                 uint8_t *pixels) {
    const uint16_t expected_nmis = (uint16_t)(field_index + 1u);
    cv_video_frame_info info;

    if (!word_is(machine, AV_RAM_NMI_COUNT_LOW, expected_nmis,
                 "partial-field NMI progress") ||
        !byte_is(machine, AV_RAM_LAST_VDP_STATUS, UINT8_C(0x80),
                 "partial-field NMI status")) {
        return 0;
    }
    if (field_index == 0u) {
        memset(pixels, 0x55, CV_VIDEO_PIXEL_BYTES);
        if (cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES,
                                        &info) != CV_STATUS_VIDEO_NOT_READY) {
            report_failure("partial first field published a frame before completion");
            return 0;
        }
        for (size_t index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
            if (pixels[index] != UINT8_C(0x55)) {
                report_failure("refused partial-frame copy changed caller pixels");
                return 0;
            }
        }
        return 1;
    }
    return cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES,
                                       &info) == CV_STATUS_OK &&
           info.frame_number == field_index &&
           info.completed_at_tick == (uint64_t)field_index * AV_FIELD_TICKS;
}

static int run_split_replay(const uint8_t *fixture, replay_capture *capture,
                            int16_t *block_samples, uint8_t *pixels,
                            av_work_counter *work) {
    uint64_t targets[128];
    const size_t target_count = build_split_targets(targets);
    cv_machine *machine = NULL;
    uint64_t current = 0;
    unsigned int epoch;
    size_t target_index = 0;
    int result = 0;

    if (!create_machine_from_cartridge(fixture, &machine)) return 0;
    for (epoch = 0; epoch < AV_REPLAY_EPOCHS; ++epoch) {
        const uint64_t end = (uint64_t)(epoch + 1u) * AV_EXPECTED_TICKS;
        if (!set_epoch_inputs(machine, epoch)) goto cleanup;
        while (target_index < target_count && targets[target_index] < end) {
            const uint64_t target = targets[target_index++];
            if (target <= current) continue;
            if (!capture_advance(machine, target - current, capture,
                                 block_samples, work)) {
                goto cleanup;
            }
            current = target;
            if ((current >= UINT64_C(44776)) &&
                ((current - UINT64_C(44776)) % AV_FIELD_TICKS) == 0) {
                const unsigned int field_index =
                    (unsigned int)((current - UINT64_C(44776)) / AV_FIELD_TICKS);
                if (field_index < AV_REPLAY_FIELDS &&
                    !partial_field_matches(machine, field_index, pixels)) {
                    goto cleanup;
                }
            }
        }
        if (current < end &&
            !capture_advance(machine, end - current, capture,
                             block_samples, work)) {
            goto cleanup;
        }
        current = end;
        if (!replay_epoch_matches(machine, epoch, pixels)) goto cleanup;
    }
    result = current == AV_REPLAY_TICKS &&
             capture->tick_end == AV_REPLAY_TICKS &&
             capture->sample_count == AV_REPLAY_SAMPLES;
    if (!result) report_failure("split replay missed the full timeline or sample count");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int snapshot_latest_audio(cv_machine *machine, int16_t samples[AV_SAMPLE_CAPACITY],
                                cv_audio_block_info *info) {
    return cv_machine_copy_audio_block(machine, samples, AV_SAMPLE_CAPACITY, info) ==
           CV_STATUS_OK;
}

static int run_interleaved_replays(const uint8_t *fixture,
                                   replay_capture *first_capture,
                                   replay_capture *second_capture,
                                   int16_t *block_samples, uint8_t *pixels,
                                   av_work_counter *work) {
    cv_machine *first = NULL;
    cv_machine *second = NULL;
    int16_t *first_latest = NULL;
    int16_t *second_latest = NULL;
    cv_audio_block_info first_info;
    cv_audio_block_info second_info;
    unsigned int epoch;
    int result = 0;

    first_latest = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*first_latest));
    second_latest = (int16_t *)malloc(
        (size_t)AV_SAMPLE_CAPACITY * sizeof(*second_latest));
    if (first_latest == NULL || second_latest == NULL ||
        !create_machine_from_cartridge(fixture, &first) ||
        !create_machine_from_cartridge(fixture, &second)) {
        report_failure("could not create the two independent replay handles");
        goto cleanup;
    }
    for (epoch = 0; epoch < AV_REPLAY_EPOCHS; ++epoch) {
        unsigned int field_part;
        if (!set_epoch_inputs(first, epoch) || !set_epoch_inputs(second, epoch)) {
            goto cleanup;
        }
        for (field_part = 0; field_part < 2u; ++field_part) {
            unsigned int half;
            if (!capture_advance(first, AV_FIELD_TICKS, first_capture,
                                 block_samples, work)) {
                goto cleanup;
            }
            for (half = 0; half < 2u; ++half) {
                if (!capture_advance(second, AV_FIELD_TICKS / UINT64_C(2),
                                     second_capture, block_samples, work)) {
                    goto cleanup;
                }
            }
        }
        if (!replay_epoch_matches(first, epoch, pixels) ||
            !replay_epoch_matches(second, epoch, pixels)) {
            goto cleanup;
        }
    }
    if (first_capture->tick_end != AV_REPLAY_TICKS ||
        second_capture->tick_end != AV_REPLAY_TICKS ||
        first_capture->sample_count != AV_REPLAY_SAMPLES ||
        second_capture->sample_count != AV_REPLAY_SAMPLES ||
        !snapshot_latest_audio(first, first_latest, &first_info) ||
        !snapshot_latest_audio(second, second_latest, &second_info)) {
        report_failure("interleaved handles did not retain their final audio blocks");
        goto cleanup;
    }
    if (cv_machine_reset(second) != CV_STATUS_OK ||
        cv_machine_copy_audio_block(second, second_latest, AV_SAMPLE_CAPACITY,
                                    &second_info) != CV_STATUS_AUDIO_NOT_READY ||
        cv_machine_load_flat_cartridge(
            second, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) !=
            CV_STATUS_OK ||
        cv_machine_copy_audio_block(second, second_latest, AV_SAMPLE_CAPACITY,
                                    &second_info) != CV_STATUS_AUDIO_NOT_READY ||
        cv_machine_copy_audio_block(first, second_latest, AV_SAMPLE_CAPACITY,
                                    &second_info) != CV_STATUS_OK ||
        !audio_infos_match(&first_info, &second_info) ||
        memcmp(first_latest, second_latest,
               (size_t)first_info.sample_count * sizeof(*first_latest)) != 0) {
        report_failure("reset/replacement on the second handle changed the first handle's pending output");
        goto cleanup;
    }
    result = 1;

cleanup:
    free(second_latest);
    free(first_latest);
    cv_machine_destroy(second);
    cv_machine_destroy(first);
    return result;
}

static int replay_samples_match_literal(const replay_capture *capture) {
    size_t index;
    if (capture->sample_count != AV_REPLAY_SAMPLES ||
        capture->tick_end != AV_REPLAY_TICKS) {
        report_failure("replay capture is incomplete");
        return 0;
    }
    for (index = 0; index < capture->sample_count; ++index) {
        const uint64_t event_tick = sample_event_tick((uint64_t)index + 1u);
        const int16_t expected = averaged_sample(index, boot_tone_level, NULL);
        if (capture->samples[index] != expected) {
            fprintf(stderr,
                    "A/V replay literal tone mismatch sample=%zu tick=%llu expected=%d actual=%d\n",
                    index, (unsigned long long)event_tick,
                    (int)expected, (int)capture->samples[index]);
            return 0;
        }
    }
    return 1;
}

static int test_five_run_coordinated_replay(const uint8_t *fixture,
                                            av_work_counter *work,
                                            uint64_t *out_corpus_bytes) {
    replay_capture *runs[5] = {NULL, NULL, NULL, NULL, NULL};
    int16_t *block_samples = NULL;
    uint8_t *pixels = NULL;
    size_t index;
    int result = 0;

    for (index = 0; index < 5u; ++index) {
        runs[index] = (replay_capture *)calloc(1, sizeof(*runs[index]));
        if (runs[index] == NULL) {
            report_failure("could not allocate fixed bounded replay sample corpus");
            goto cleanup;
        }
    }
    block_samples = (int16_t *)malloc(
        (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(*block_samples));
    pixels = (uint8_t *)malloc(CV_VIDEO_PIXEL_BYTES);
    if (block_samples == NULL || pixels == NULL) {
        report_failure("could not allocate bounded replay scratch buffers");
        goto cleanup;
    }
    *out_corpus_bytes =
        (uint64_t)(5u * AV_REPLAY_SAMPLES * sizeof(int16_t)) +
        (uint64_t)(4u * CV_AUDIO_MAX_SAMPLES_PER_ADVANCE * sizeof(int16_t));
    if (*out_corpus_bytes > AV_MAX_SAMPLE_CORPUS_BYTES) {
        report_failure("owned replay sample corpus exceeded 1 MiB");
        goto cleanup;
    }
    if (!run_epoch_replay(fixture, runs[0], block_samples, pixels, work) ||
        !run_epoch_replay(fixture, runs[1], block_samples, pixels, work) ||
        !run_split_replay(fixture, runs[2], block_samples, pixels, work) ||
        !run_interleaved_replays(fixture, runs[3], runs[4],
                                 block_samples, pixels, work)) {
        goto cleanup;
    }
    for (index = 0; index < 5u; ++index) {
        if (!replay_samples_match_literal(runs[index])) goto cleanup;
    }
    for (index = 1; index < 5u; ++index) {
        if (memcmp(runs[0]->samples, runs[index]->samples,
                   AV_REPLAY_SAMPLES * sizeof(int16_t)) != 0) {
            fprintf(stderr, "A/V replay stream differs between run 1 and run %zu\n",
                    index + 1u);
            goto cleanup;
        }
    }
    result = 1;

cleanup:
    free(pixels);
    free(block_samples);
    for (index = 0; index < 5u; ++index) free(runs[index]);
    return result;
}

int main(int argc, char **argv) {
    uint8_t *fixture = NULL;
    int16_t *samples = NULL;
    cv_audio_block_info audio_info;
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_capability_mask capabilities = 0;
    cv_controller_inputs neutral_inputs;
    cv_status status;
    av_work_counter work = {0};
    unsigned int literal_groups = 0;
    uint64_t corpus_bytes = 0;
    int exit_status = EXIT_FAILURE;

    if (argc != 2) {
        report_failure("expected one explicit av.bin fixture path");
        return EXIT_FAILURE;
    }
    if (!read_exact_fixture(argv[1], &fixture)) goto cleanup;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    status = cv_machine_create(&config, &machine);
    if (status != CV_STATUS_OK || machine == NULL) {
        fail_status("create installed A/V diagnostic machine", status);
        goto cleanup;
    }
    status = cv_machine_load_flat_cartridge(
        machine, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES});
    if (status != CV_STATUS_OK) {
        fail_status("load original coordinated A/V guest", status);
        goto cleanup;
    }
    memset(&neutral_inputs, 0, sizeof(neutral_inputs));
    status = cv_machine_set_controller_inputs(machine, &neutral_inputs);
    if (status != CV_STATUS_OK) {
        fail_status("set explicit neutral A/V input snapshot", status);
        goto cleanup;
    }
    status = cv_machine_get_capabilities(machine, &capabilities);
    if (status != CV_STATUS_OK ||
        (capabilities & (CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK |
                         CV_CAP_VIDEO_INDEXED_FRAME | CV_CAP_AUDIO_PCM_S16_MONO)) !=
            (CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK |
             CV_CAP_VIDEO_INDEXED_FRAME | CV_CAP_AUDIO_PCM_S16_MONO)) {
        if (status != CV_STATUS_OK) fail_status("query A/V capabilities", status);
        else report_failure("installed package omitted a required A/V capability");
        goto cleanup;
    }
    if (!profile_metadata_padding_is_zero(machine)) goto cleanup;
    if (!check_audio(machine, &samples, &audio_info, &work)) goto cleanup;
    literal_groups |= AV_LITERAL_BOOT_TONE;
    if (!check_guest_ram(machine)) goto cleanup;
    if (!check_video(machine)) goto cleanup;

    if (!test_public_audio_contract(fixture, &work) ||
        !test_literal_audio_probes(&work, &literal_groups) ||
        !test_five_run_coordinated_replay(fixture, &work, &corpus_bytes)) {
        goto cleanup;
    }
    if (literal_groups != AV_LITERAL_REQUIRED) {
        report_failure("not all five named literal audio oracle groups completed");
        goto cleanup;
    }
    if (work.guest_ticks > AV_MAX_GUEST_WORK ||
        corpus_bytes > AV_MAX_SAMPLE_CORPUS_BYTES) {
        report_failure("completed audio/replay proof exceeded a frozen resource bound");
        goto cleanup;
    }

    printf("AV_RESULT samples=%u frame=%llu guest_ticks=%llu scans=%u nmi=%u pixel_bytes=%u\n",
           (unsigned int)audio_info.sample_count,
           (unsigned long long)UINT64_C(2),
           (unsigned long long)AV_EXPECTED_TICKS,
           2u, 2u, (unsigned int)CV_VIDEO_PIXEL_BYTES);
    puts("AV_PROOF coordinated-av-tracer:passed");
    printf("AUDIO_RESULT rate=%u format=%u replay_runs=5 samples_per_run=%u final_tick=%u frame=8 nmi=8 literal_cases=%u public_contracts=1 guest_ticks=%llu corpus_bytes=%llu\n",
           (unsigned int)CV_AUDIO_SAMPLE_RATE_HZ,
           (unsigned int)CV_AUDIO_FORMAT_S16_MONO,
           (unsigned int)AV_REPLAY_SAMPLES,
           (unsigned int)AV_REPLAY_TICKS,
           audio_literal_group_count(literal_groups),
           (unsigned long long)work.guest_ticks,
           (unsigned long long)corpus_bytes);
    puts("AUDIO_PROOF coordinated-av-and-replay:passed");
    exit_status = EXIT_SUCCESS;

cleanup:
    cv_machine_destroy(machine);
    free(samples);
    free(fixture);
    return exit_status;
}

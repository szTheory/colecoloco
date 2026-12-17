/* A small host built only from the installed package: firmware and cartridge in,
   one field per step, then RGB from the public palette and the field's audio.

   Usage: colecoloco_host FIXTURE_DIR [CONTROL]

   A CONTROL changes one thing the host does, never what it expects, and the run
   must then fail for that control's own reason. */
#include <colecoloco.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FIRMWARE_MARKER_ADDRESS = 0x6000,
    CARTRIDGE_MARKER_ADDRESS = 0x60FF,
    SCENARIO_FIELDS = 32,
    REPLAY_FIELDS = 4
};

/* The host's input word for both controllers. The layout is a ColecoLoco
   proposal for this consumer, not the decision of any host SDK, and the library
   knows nothing about it. Port 2 is port 1 shifted by PAD_PORT2_SHIFT. The two
   keypad fields hold a key by value: 1 to 10 are digits 0 to 9, 11 is star, 12
   is hash, and 0 and 13 to 15 are no key. Every other bit is reserved. */
#define PAD_FIRE_LEFT (UINT32_C(1) << 0)
#define PAD_FIRE_RIGHT (UINT32_C(1) << 1)
#define PAD_UP (UINT32_C(1) << 4)
#define PAD_DOWN (UINT32_C(1) << 5)
#define PAD_LEFT (UINT32_C(1) << 6)
#define PAD_RIGHT (UINT32_C(1) << 7)
#define PAD_PORT2_SHIFT 8
#define PAD_KEY1_SHIFT 16
#define PAD_KEY2_SHIFT 20
/* The documented two-controller vector: P1 Up, left fire and key 1; P2 Down,
   Left, right fire and hash. */
#define PAD_VECTOR UINT32_C(0x00C26211)

typedef enum host_control {
    CONTROL_NONE = 0,
    CONTROL_DIAGNOSTIC_ROUTE,
    CONTROL_SHORT_STEP,
    CONTROL_LONG_STEP,
    CONTROL_STALE_FRAME,
    CONTROL_SWAP_CHANNELS,
    CONTROL_SHORT_AUDIO_BUFFER,
    CONTROL_LOST_AUDIO_BLOCK,
    CONTROL_NO_START,
    CONTROL_RAW_SHIFT,
    CONTROL_KEEP_OPPOSITES,
    CONTROL_WRAP_UNUSED_CODE,
    CONTROL_READ_RESERVED_BITS,
    CONTROL_COMPOSE_BY_VALUE,
    CONTROL_SKIP_RESTORE,
    CONTROL_SKIP_RESTORE_QUIET,
    CONTROL_SKIP_NEW_SESSION_RESTORE,
    CONTROL_SKIP_NEW_SESSION_RESTORE_QUIET,
    CONTROL_BLANK_ON_REFUSAL,
    CONTROL_STOP_ON_REFUSAL,
    CONTROL_LATCH_ON_REFUSAL,
    CONTROL_MUTE_ON_REFUSAL,
    CONTROL_DROP_INPUT_ON_REFUSAL
} host_control;

typedef struct host_session {
    host_control control;
    cv_machine *machine;
    uint8_t palette[CV_PALETTE_RGB888_BYTES];
    uint8_t indexed[CV_VIDEO_PIXEL_BYTES];
    uint8_t presented[CV_VIDEO_PIXEL_BYTES * 3]; /* RGB; black until a step. */
    uint32_t fields;
    uint64_t sample_total;
    uint32_t sample_count;
    int refused; /* The last step's video mode was refused. */
    int stopped; /* Set only by a control: later steps do not advance. */
    int latched; /* Set only by a control: later frames are not presented. */
    int16_t audio[CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];
} host_session;

/* What a host keeps to resume: the machine's state and its own two counters. */
typedef struct host_snapshot {
    uint8_t *state;
    size_t size;
    uint32_t fields;
    uint64_t sample_total;
} host_snapshot;

/* The presented output of REPLAY_FIELDS steps. */
typedef struct host_recording {
    uint8_t video[REPLAY_FIELDS][CV_VIDEO_PIXEL_BYTES * 3];
    int16_t audio[REPLAY_FIELDS][CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];
    uint32_t sample_counts[REPLAY_FIELDS];
} host_recording;

static host_session session;
static host_recording reference_output;
static host_recording replayed_output;

static void fail(const char *reason) {
    fprintf(stderr, "host consumer: %s\n", reason);
    cv_machine_destroy(session.machine);
    exit(1);
}

static void require_ok(cv_status status, const char *operation) {
    char reason[96];
    if (status != CV_STATUS_OK) {
        snprintf(reason, sizeof(reason), "%s: status %d", operation, (int)status);
        fail(reason);
    }
}

static uint8_t *read_exact(const char *directory, const char *name, size_t size) {
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", directory, name);
    FILE *file;
    uint8_t *bytes;
    int complete;

    if (length < 0 || (size_t)length >= sizeof(path)) fail("load: fixture path too long");
    file = fopen(path, "rb");
    if (file == NULL) fail("load: could not open a fixture");
    bytes = (uint8_t *)malloc(size);
    if (bytes == NULL) {
        fclose(file);
        fail("load: out of memory");
    }
    complete = fread(bytes, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0 || !complete) {
        free(bytes);
        fail("load: fixture has the wrong size");
    }
    return bytes;
}

/* firmware_name is NULL for the synthetic route. */
static void session_load(host_session *host, const char *directory,
                         const char *firmware_name, const char *cartridge_name) {
    cv_machine_config config = {
        CV_PROFILE_BASE_NTSC, CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM, {NULL, 0}};
    uint8_t *firmware = NULL;
    uint8_t *cartridge;
    cv_byte_span image;
    cv_status status;

    cv_machine_destroy(host->machine);
    host->machine = NULL;
    host->fields = 0;
    host->sample_total = 0;
    host->refused = 0;
    host->stopped = 0;
    host->latched = 0;
    memset(host->presented, 0, sizeof(host->presented));

    require_ok(cv_get_palette_rgb888(CV_PROFILE_BASE_NTSC, host->palette,
                                     sizeof(host->palette)), "load: palette");
    if (firmware_name != NULL) {
        firmware = read_exact(directory, firmware_name, CV_FIRMWARE_SIZE_BYTES);
        config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
        config.firmware.data = firmware;
        config.firmware.size = CV_FIRMWARE_SIZE_BYTES;
    }
    status = cv_machine_create(&config, &host->machine);
    free(firmware); /* The machine holds its own copy. */
    require_ok(status, "load: create");

    cartridge = read_exact(directory, cartridge_name, CV_CARTRIDGE_SIZE_BYTES);
    image.data = cartridge;
    image.size = CV_CARTRIDGE_SIZE_BYTES;
    status = cv_machine_load_flat_cartridge(host->machine, image);
    free(cartridge);
    require_ok(status, "load: cartridge");
}

static void present(host_session *host) {
    size_t pixel;
    for (pixel = 0; pixel < CV_VIDEO_PIXEL_BYTES; ++pixel) {
        const uint8_t index = host->indexed[pixel];
        const uint8_t *entry;
        uint8_t *out = &host->presented[pixel * 3];
        if (index >= CV_PALETTE_ENTRY_COUNT) fail("step: pixel outside the palette");
        entry = &host->palette[(size_t)index * 3];
        if (host->control == CONTROL_SWAP_CHANNELS) {
            out[0] = entry[2];
            out[1] = entry[1];
            out[2] = entry[0];
        } else {
            out[0] = entry[0];
            out[1] = entry[1];
            out[2] = entry[2];
        }
    }
}

/* One controller from its bits of the word. Anything the console cannot do is
   made neutral here, before the core sees it. */
static cv_controller_state unpack_port(host_control control, uint32_t pad, uint32_t code) {
    static const uint16_t keys[16] = {
        0,           CV_KEYPAD_0, CV_KEYPAD_1,    CV_KEYPAD_2,    CV_KEYPAD_3, CV_KEYPAD_4,
        CV_KEYPAD_5, CV_KEYPAD_6, CV_KEYPAD_7,    CV_KEYPAD_8,    CV_KEYPAD_9, CV_KEYPAD_STAR,
        CV_KEYPAD_HASH};
    cv_controller_state state = {0, 0, 0};

    if (control != CONTROL_KEEP_OPPOSITES) {
        if ((pad & (PAD_UP | PAD_DOWN)) == (PAD_UP | PAD_DOWN)) pad &= ~(PAD_UP | PAD_DOWN);
        if ((pad & (PAD_LEFT | PAD_RIGHT)) == (PAD_LEFT | PAD_RIGHT)) {
            pad &= ~(PAD_LEFT | PAD_RIGHT);
        }
    }
    if ((pad & PAD_FIRE_LEFT) != 0) state.fire_buttons |= CV_FIRE_LEFT;
    if ((pad & PAD_FIRE_RIGHT) != 0) state.fire_buttons |= CV_FIRE_RIGHT;
    if (control == CONTROL_RAW_SHIFT) {
        /* Wrong on purpose: the native order is N, E, S, W. */
        state.directions = (uint8_t)((pad >> 4) & 0x0F);
    } else {
        if ((pad & PAD_UP) != 0) state.directions |= CV_DIRECTION_NORTH;
        if ((pad & PAD_DOWN) != 0) state.directions |= CV_DIRECTION_SOUTH;
        if ((pad & PAD_LEFT) != 0) state.directions |= CV_DIRECTION_WEST;
        if ((pad & PAD_RIGHT) != 0) state.directions |= CV_DIRECTION_EAST;
    }
    code &= 0x0F;
    if (control == CONTROL_WRAP_UNUSED_CODE && code > 12) code -= 12;
    state.keypad_keys = keys[code];
    /* Wrong on purpose: bits 2 and 3 of a port are reserved. */
    if (control == CONTROL_READ_RESERVED_BITS && (pad & 0x0C) != 0) {
        state.fire_buttons |= CV_FIRE_LEFT;
    }
    return state;
}

/* One step is one field, with both controllers taken from one word. Returns 1
   with a new presented frame, or 0 when the core refused the video mode; audio
   and input carry on either way. */
static int session_step(host_session *host, uint32_t word) {
    cv_controller_inputs inputs;
    cv_advance_result advanced;
    cv_video_frame_info video;
    cv_audio_block_info audio;
    cv_status status;
    uint64_t ticks = CV_NTSC_FIELD_TICKS;
    size_t capacity = CV_NTSC_MAX_FIELD_AUDIO_SAMPLES;
    char reason[96];
    int fresh = 1;

    if (host->stopped) return 0;
    if (host->control == CONTROL_DROP_INPUT_ON_REFUSAL && host->refused) word = 0;
    inputs.ports[0] = unpack_port(host->control, word, word >> PAD_KEY1_SHIFT);
    inputs.ports[1] =
        unpack_port(host->control, word >> PAD_PORT2_SHIFT, word >> PAD_KEY2_SHIFT);
    if (cv_machine_set_controller_inputs(host->machine, &inputs) != CV_STATUS_OK) {
        fail("input: core refused controller state");
    }

    if (host->control == CONTROL_SHORT_STEP) ticks /= 2;
    if (host->control == CONTROL_LONG_STEP) ticks += 1;
    if (!(host->control == CONTROL_STALE_FRAME && host->fields == 1)) {
        require_ok(cv_machine_advance(host->machine, ticks, &advanced), "step: advance");
    }
    ++host->fields;

    status = cv_machine_copy_video_frame(host->machine, host->indexed,
                                         sizeof(host->indexed), &video);
    if (status == CV_STATUS_VIDEO_UNSUPPORTED) {
        /* This consumer's choice: leave the last good frame presented and carry
           on. A host SDK may instead prefer to flag no valid video. */
        if (host->control == CONTROL_STOP_ON_REFUSAL) host->stopped = 1;
        if (host->control == CONTROL_LATCH_ON_REFUSAL) host->latched = 1;
        if (host->control == CONTROL_BLANK_ON_REFUSAL) {
            memset(host->presented, 0, sizeof(host->presented));
        }
        fresh = 0;
    } else if (status != CV_STATUS_OK) {
        fail("step: no video frame was ready");
    } else if (video.frame_number != host->fields) {
        fail("step: frame is not this step's field");
    } else if (!host->latched) {
        present(host);
    }

    if (host->control == CONTROL_SHORT_AUDIO_BUFFER) capacity = 801;
    status = cv_machine_copy_audio_block(host->machine, host->audio, capacity, &audio);
    if (status != CV_STATUS_OK) {
        snprintf(reason, sizeof(reason), "audio: block refused at field %u (status %d)",
                 (unsigned)host->fields, (int)status);
        fail(reason);
    }
    if (audio.first_sample_index != host->sample_total) {
        fail("audio: block does not follow the previous one");
    }
    if (audio.guest_tick_end != (uint64_t)host->fields * CV_NTSC_FIELD_TICKS) {
        fail("audio: block does not end at the field boundary");
    }
    if (host->control == CONTROL_MUTE_ON_REFUSAL && !fresh) {
        memset(host->audio, 0, sizeof(host->audio));
    }
    host->sample_count = audio.sample_count;
    if (!(host->control == CONTROL_LOST_AUDIO_BLOCK && host->fields == 2)) {
        host->sample_total += audio.sample_count;
    }
    host->refused = !fresh;
    return fresh;
}

static int rgb_is(const host_session *host, unsigned int x, unsigned int y, uint32_t rgb) {
    const uint8_t *at = &host->presented[((size_t)y * CV_VIDEO_WIDTH + x) * 3];
    return at[0] == ((rgb >> 16) & 0xFF) && at[1] == ((rgb >> 8) & 0xFF) &&
           at[2] == (rgb & 0xFF);
}

/* Field 4 of the Gem Grid title, from the written board and tile rules. */
static void check_title(const host_session *host) {
    uint8_t firmware_marker = 0;
    uint8_t cartridge_marker = 0;
    unsigned int x;
    unsigned int y;
    unsigned int white = 0;

    require_ok(cv_machine_peek_ram(host->machine, FIRMWARE_MARKER_ADDRESS,
                                   &firmware_marker), "boot: peek");
    require_ok(cv_machine_peek_ram(host->machine, CARTRIDGE_MARKER_ADDRESS,
                                   &cartridge_marker), "boot: peek");
    if (firmware_marker != 0xA1 || cartridge_marker != 0xA5) {
        fail("boot: firmware and cartridge did not both run");
    }
    for (y = 0; y < CV_VIDEO_HEIGHT; ++y) {
        for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
            if (rgb_is(host, x, y, 0xFFFFFF)) ++white;
        }
    }
    /* 44 border tiles with 40 set pixels each. */
    if (!rgb_is(host, 72, 40, 0xFFFFFF) || !rgb_is(host, 73, 41, 0x000000) ||
        !rgb_is(host, 107, 56, 0xD4524D) || !rgb_is(host, 120, 56, 0xFC5554) ||
        white != 1760) {
        fail("video: RGB probe mismatch");
    }
}

static uint64_t sample_boundary(uint64_t sample) {
    return (sample * CV_NTSC_CPU_CLOCK_HZ + CV_AUDIO_SAMPLE_RATE_HZ - 1) /
           CV_AUDIO_SAMPLE_RATE_HZ;
}

/* Tone 0 with period 52 at gain 258: each 48 kHz sample is the mean of the
   square wave over its ticks, truncated toward zero. */
static int expected_tone(uint64_t sample_index) {
    const uint64_t first = sample_boundary(sample_index) + 1;
    const uint64_t last = sample_boundary(sample_index + 1);
    int sum = 0;
    uint64_t tick;
    for (tick = first; tick <= last; ++tick) {
        sum += ((tick / 832) % 2) != 0 ? 258 : -258;
    }
    return sum / (int)(last - first + 1);
}

static void run_scenario(host_session *host) {
    uint32_t field;

    for (field = 1; field <= SCENARIO_FIELDS; ++field) {
        uint32_t buttons = 0;
        uint64_t first;
        uint32_t i;

        if (field >= 5 && field <= 8 && host->control != CONTROL_NO_START) {
            buttons = PAD_FIRE_LEFT;
        }
        first = host->sample_total;
        if (!session_step(host, buttons)) fail("step: no new video frame");
        if (field == 4) check_title(host);
        if (host->sample_count != (field == SCENARIO_FIELDS ? 802u : 801u)) {
            fail("audio: sample count mismatch");
        }
        /* Silence through field 4; field 5 is the start transition. */
        for (i = 0; i < host->sample_count; ++i) {
            if ((field <= 4 && host->audio[i] != 0) ||
                (field >= 6 && host->audio[i] != expected_tone(first + i))) {
                fail("audio: PCM does not match the period-52 tone");
            }
        }
    }
    if (host->sample_total != 25633) fail("audio: sample count mismatch");
}

/* adapter-input.bin scans both controllers and stores four bytes at $6080: P1
   joystick, P2 joystick, P1 keypad, P2 keypad. A byte is $30 with that strobe's
   fire button pressed, else $70, plus a nibble. */
static void require_scan(host_session *host, uint8_t joy1, uint8_t joy2, uint8_t pad1,
                         uint8_t pad2, const char *reason) {
    const uint8_t expected[4] = {joy1, joy2, pad1, pad2};
    unsigned int i;

    for (i = 0; i < 4; ++i) {
        uint8_t actual = 0;
        require_ok(cv_machine_peek_ram(host->machine, (uint16_t)(0x6080 + i), &actual),
                   "input: peek");
        if (actual != expected[i]) fail(reason);
    }
}

static void expect_scan(host_session *host, uint32_t word, uint8_t joy1, uint8_t joy2,
                        uint8_t pad1, uint8_t pad2, const char *reason) {
    session_step(host, word);
    require_scan(host, joy1, joy2, pad1, pad2, reason);
}

static void expect_bytes(host_session *host, uint32_t word, uint8_t joy1, uint8_t joy2,
                         uint8_t pad1, uint8_t pad2) {
    expect_scan(host, word, joy1, joy2, pad1, pad2, "input: guest bytes mismatch");
}

static void run_packed_input(host_session *host, const char *directory) {
    static const struct {
        uint32_t bit;
        uint8_t bytes[4];
    } singles[] = {
        {PAD_UP, {0x7E, 0x7F, 0x7F, 0x7F}},
        {PAD_DOWN, {0x7B, 0x7F, 0x7F, 0x7F}},
        {PAD_LEFT, {0x77, 0x7F, 0x7F, 0x7F}},
        {PAD_RIGHT, {0x7D, 0x7F, 0x7F, 0x7F}},
        {PAD_FIRE_LEFT, {0x3F, 0x7F, 0x7F, 0x7F}},
        {PAD_FIRE_RIGHT, {0x7F, 0x7F, 0x3F, 0x7F}},
        {PAD_UP << PAD_PORT2_SHIFT, {0x7F, 0x7E, 0x7F, 0x7F}},
        {PAD_DOWN << PAD_PORT2_SHIFT, {0x7F, 0x7B, 0x7F, 0x7F}},
        {PAD_LEFT << PAD_PORT2_SHIFT, {0x7F, 0x77, 0x7F, 0x7F}},
        {PAD_RIGHT << PAD_PORT2_SHIFT, {0x7F, 0x7D, 0x7F, 0x7F}},
        {PAD_FIRE_LEFT << PAD_PORT2_SHIFT, {0x7F, 0x3F, 0x7F, 0x7F}},
        {PAD_FIRE_RIGHT << PAD_PORT2_SHIFT, {0x7F, 0x7F, 0x7F, 0x3F}},
    };
    /* Keypad bytes for codes 1 to 12: digits 0 to 9, star, hash. */
    static const uint8_t key_bytes[12] = {0x7A, 0x7D, 0x77, 0x7C, 0x72, 0x73,
                                          0x7E, 0x75, 0x71, 0x7B, 0x79, 0x76};
    uint32_t code;
    size_t i;

    session_load(host, directory, "firmware.bin", "adapter-input.bin");
    session_step(host, 0);
    session_step(host, 0);

    expect_bytes(host, 0, 0x7F, 0x7F, 0x7F, 0x7F);
    for (i = 0; i < sizeof(singles) / sizeof(singles[0]); ++i) {
        expect_bytes(host, singles[i].bit, singles[i].bytes[0], singles[i].bytes[1],
                     singles[i].bytes[2], singles[i].bytes[3]);
    }
    /* Both keypads at once, port 2 sweeping the other way. */
    for (code = 1; code <= 12; ++code) {
        expect_bytes(host, (code << PAD_KEY1_SHIFT) | ((13 - code) << PAD_KEY2_SHIFT),
                     0x7F, 0x7F, key_bytes[code - 1], key_bytes[12 - code]);
    }
    expect_bytes(host, PAD_VECTOR, 0x3E, 0x73, 0x7D, 0x36);

    /* Combinations the console cannot produce act as neutral. */
    expect_bytes(host, PAD_UP | PAD_DOWN, 0x7F, 0x7F, 0x7F, 0x7F);
    expect_bytes(host, (PAD_LEFT | PAD_RIGHT) << PAD_PORT2_SHIFT, 0x7F, 0x7F, 0x7F, 0x7F);
    expect_bytes(host, PAD_UP | PAD_DOWN | PAD_LEFT, 0x77, 0x7F, 0x7F, 0x7F);
    for (code = 13; code <= 15; ++code) {
        expect_scan(host, (code << PAD_KEY1_SHIFT) | (code << PAD_KEY2_SHIFT), 0x7F, 0x7F, 0x7F,
                    0x7F, "input: an unused keypad code reached the guest");
    }
    {
        static const uint32_t reserved[3] = {UINT32_C(0x0000000C), UINT32_C(0x00000C00),
                                             UINT32_C(0xFF000000)};
        for (i = 0; i < 3; ++i) {
            expect_scan(host, reserved[i], 0x7F, 0x7F, 0x7F, 0x7F,
                        "input: a reserved bit reached the guest");
        }
    }
    /* The session carried on. */
    expect_bytes(host, PAD_VECTOR, 0x3E, 0x73, 0x7D, 0x36);
}

/* How a player must not merge two sources of one keypad. */
static uint32_t merge_codes(host_control control, uint32_t held, uint32_t latest) {
    return control == CONTROL_COMPOSE_BY_VALUE ? latest : held | latest;
}

/* Runs on the session the input scenario loaded. A keypad code is a value, not a
   set of bits: OR-ing two of them can give a third, valid key. The library sees
   only the result and cannot detect this, so a player must compose a key by
   value (one source wins) before it builds the word. */
static void run_keypad_hazard(host_session *host) {
    const uint32_t key1 = 2;
    const uint32_t key3 = 4;
    const uint32_t key0 = 1;
    const uint32_t hash = 12;

    expect_bytes(host, key1 << PAD_KEY1_SHIFT, 0x7F, 0x7F, 0x7D, 0x7F);
    expect_bytes(host, key3 << PAD_KEY1_SHIFT, 0x7F, 0x7F, 0x7C, 0x7F);
    /* Keys 1 and 3 read as key 5. */
    expect_scan(host, merge_codes(host->control, key1, key3) << PAD_KEY1_SHIFT,
                0x7F, 0x7F, 0x73, 0x7F, "hazard: OR-ed keypad codes did not read as key 5");
    /* Hash and key 0 give code 13, which is no key. */
    expect_scan(host, merge_codes(host->control, hash, key0) << PAD_KEY1_SHIFT,
                0x7F, 0x7F, 0x7F, 0x7F, "hazard: OR-ed hash and key 0 did not read as no key");
}

static void save_snapshot(const host_session *host, host_snapshot *snapshot) {
    size_t written = 0;

    require_ok(cv_machine_get_state_size(host->machine, &snapshot->size), "save: size");
    free(snapshot->state);
    snapshot->state = (uint8_t *)malloc(snapshot->size);
    if (snapshot->state == NULL) fail("save: out of memory");
    require_ok(cv_machine_save_state(host->machine, snapshot->state, snapshot->size, &written),
               "save: state");
    if (written != snapshot->size) fail("save: wrong state length");
    snapshot->fields = host->fields;
    snapshot->sample_total = host->sample_total;
}

/* The counters follow the machine, so they move only after the load succeeds. */
static void restore_snapshot(host_session *host, const host_snapshot *snapshot) {
    require_ok(cv_machine_load_state(host->machine, snapshot->state, snapshot->size),
               "restore: load");
    host->fields = snapshot->fields;
    host->sample_total = snapshot->sample_total;
}

static void record_output(host_session *host, const uint32_t words[REPLAY_FIELDS],
                          host_recording *recording) {
    unsigned int i;

    memset(recording, 0, sizeof(*recording));
    for (i = 0; i < REPLAY_FIELDS; ++i) {
        if (!session_step(host, words[i])) fail("step: no new video frame");
        memcpy(recording->video[i], host->presented, sizeof(recording->video[i]));
        memcpy(recording->audio[i], host->audio, host->sample_count * sizeof(host->audio[0]));
        recording->sample_counts[i] = host->sample_count;
    }
}

static void require_same_video(const host_recording *expected, const host_recording *actual,
                               const char *reason) {
    unsigned int i;

    for (i = 0; i < REPLAY_FIELDS; ++i) {
        if (memcmp(expected->video[i], actual->video[i], sizeof(expected->video[i])) != 0) {
            fail(reason);
        }
    }
}

static void require_same_audio(const host_recording *expected, const host_recording *actual,
                               const char *reason) {
    unsigned int i;

    for (i = 0; i < REPLAY_FIELDS; ++i) {
        if (expected->sample_counts[i] != actual->sample_counts[i] ||
            memcmp(expected->audio[i], actual->audio[i], sizeof(expected->audio[i])) != 0) {
            fail(reason);
        }
    }
}

/* The output named first is compared first, so a failure names what the pass is
   there to show. */
static void require_same_output(const host_recording *expected, const host_recording *actual,
                                int audio_first, const char *video_reason,
                                const char *audio_reason) {
    if (audio_first) require_same_audio(expected, actual, audio_reason);
    require_same_video(expected, actual, video_reason);
    require_same_audio(expected, actual, audio_reason);
}

/* Replays the recorded words from the snapshot, first in the session that saved
   it and then in a new one. */
static void require_replay(host_session *host, const char *directory,
                           const host_snapshot *snapshot,
                           const uint32_t words[REPLAY_FIELDS], int audio_first,
                           int skip_first_restore, int skip_new_restore) {
    if (!skip_first_restore) restore_snapshot(host, snapshot);
    record_output(host, words, &replayed_output);
    require_same_output(&reference_output, &replayed_output, audio_first,
                        "restore: replayed video differs", "restore: replayed audio differs");

    session_load(host, directory, "firmware.bin", "gem-grid.bin");
    if (!skip_new_restore) restore_snapshot(host, snapshot);
    record_output(host, words, &replayed_output);
    require_same_output(&reference_output, &replayed_output, audio_first,
                        "restore: new session video differs",
                        "restore: new session audio differs");
}

static void run_save_restore(host_session *host, const char *directory) {
    static const uint32_t lead_in[8] = {0, 0, 0, 0, PAD_FIRE_LEFT, PAD_FIRE_LEFT, 0, 0};
    static const uint32_t moving[REPLAY_FIELDS] = {PAD_RIGHT, PAD_RIGHT, 0, 0};
    static const uint32_t quiet[REPLAY_FIELDS] = {0, 0, 0, 0};
    host_snapshot snapshot = {NULL, 0, 0, 0};
    unsigned int i;
    uint32_t sample;
    int audible = 0;

    session_load(host, directory, "firmware.bin", "gem-grid.bin");
    for (i = 0; i < sizeof(lead_in) / sizeof(lead_in[0]); ++i) session_step(host, lead_in[i]);

    save_snapshot(host, &snapshot);
    record_output(host, moving, &reference_output);
    if (memcmp(reference_output.video[0], reference_output.video[REPLAY_FIELDS - 1],
               sizeof(reference_output.video[0])) == 0) {
        fail("restore: recorded frames do not change");
    }
    require_replay(host, directory, &snapshot, moving, 0, host->control == CONTROL_SKIP_RESTORE,
                   host->control == CONTROL_SKIP_NEW_SESSION_RESTORE);

    /* With no input the picture holds still, so only the sound can show a
       restore that did not happen. */
    save_snapshot(host, &snapshot);
    record_output(host, quiet, &reference_output);
    for (i = 0; i < REPLAY_FIELDS; ++i) {
        for (sample = 0; sample < reference_output.sample_counts[i]; ++sample) {
            if (reference_output.audio[i][sample] != 0) audible = 1;
        }
    }
    if (!audible) fail("restore: quiet pass recorded silence");
    require_replay(host, directory, &snapshot, quiet, 1,
                   host->control == CONTROL_SKIP_RESTORE_QUIET,
                   host->control == CONTROL_SKIP_NEW_SESSION_RESTORE_QUIET);
    free(snapshot.state);
}

/* field is the machine field this step must complete, counted by the caller. */
static void require_refused_video(host_session *host, uint32_t word, uint32_t field) {
    cv_video_status_info status;

    if (session_step(host, word)) fail("refused: external video was not refused");
    require_ok(cv_machine_get_video_status(host->machine, &status), "refused: video status");
    if (status.refusal_reason != CV_VIDEO_REFUSAL_EXTERNAL_VIDEO) {
        fail("refused: external video was not reported");
    }
    if (status.frame_number != field) fail("refused: session did not continue");
}

static void require_held_frame(const host_session *host, const uint8_t *held) {
    if (memcmp(host->presented, held, sizeof(host->presented)) != 0) {
        fail("refused: presented frame is not the last good frame");
    }
}

/* A refused field of a guest that is playing a tone at full volume: the held frame
   stays and the field's PCM is still a square wave at 4096, with an averaged value
   in between at a transition. The tone has period 52, so it changes level every
   832 ticks: a field of 59736 ticks holds at most 72 transitions, and each full
   level fills well over 300 of its 801 samples. Phase is not checked. */
static void require_refused_playing(host_session *host, uint32_t word, uint32_t field,
                                    const uint8_t *held) {
    int high = 0;
    int low = 0;
    int between = 0;
    uint32_t i;

    memset(host->audio, 0, sizeof(host->audio));
    require_refused_video(host, word, field);
    require_held_frame(host, held);
    for (i = 0; i < 801; ++i) {
        if (host->audio[i] == 4096) {
            ++high;
        } else if (host->audio[i] == -4096) {
            ++low;
        } else if (host->audio[i] > -4096 && host->audio[i] < 4096) {
            ++between;
        }
    }
    /* Silence and arbitrary values fail: neither fills the two full levels. */
    if (high < 300 || low < 300 || between > 72 || high + low + between != 801) {
        fail("refused: audio did not continue");
    }
}

/* A guest that selects external video from its first field: nothing good was ever
   drawn, so the presented image stays black. */
static void run_refused_from_start(host_session *host, const char *directory) {
    static const uint8_t black[sizeof(session.presented)];
    unsigned int step;

    session_load(host, directory, "firmware.bin", "adapter-refused.bin");
    for (step = 0; step < 3; ++step) {
        require_refused_video(host, 0, step + 1);
        require_held_frame(host, black);
    }
}

/* A mode that goes away and comes back. av.bin is used, by the synthetic route,
   because it is the only fixture that runs its interrupt handler from RAM: the
   host replaces that handler with its own through the public memory span. */
static void run_refused_and_back(host_session *host, const char *directory) {
    /* Original to this project, Apache-2.0. */
    uint8_t handler[14] = {
        0xF5,       /* PUSH AF */
        0xDB, 0xA1, /* IN A,($A1): acknowledge the field interrupt */
        0x3E, 0x01, /* LD A,$01: external video on */
        0xD3, 0xA1, /* OUT ($A1),A */
        0x3E, 0x80, /* LD A,$80: write register 0 */
        0xD3, 0xA1, /* OUT ($A1),A */
        0xF1,       /* POP AF */
        0xED, 0x45  /* RETN */
    };
    static uint8_t held[sizeof(session.presented)];
    cv_mutable_byte_span ram = {NULL, 0};
    unsigned int step;

    session_load(host, directory, NULL, "av.bin");
    for (step = 0; step < 3; ++step) {
        if (!session_step(host, 0)) fail("step: no new video frame");
    }
    if (!rgb_is(host, 0, 0, 0x5455ED) || !rgb_is(host, 1, 0, 0x21C842)) {
        fail("refused: RGB probe mismatch before the change");
    }

    require_ok(cv_machine_get_memory_span(host->machine, CV_MEMORY_SYSTEM_RAM, &ram),
               "refused: memory span");
    if (ram.size != CV_RAM_SIZE_BYTES) fail("refused: unexpected RAM size");
    memcpy(ram.data, handler, sizeof(handler));

    /* The handler runs during this step, which is still drawn in the old mode. */
    if (!session_step(host, 0)) fail("step: no new video frame");
    memcpy(held, host->presented, sizeof(held));
    /* av.bin keeps scanning both controllers, so the guest's four bytes show
       what reached it on a refused field: the vector, neutral, the vector. */
    for (step = 0; step < 3; ++step) {
        const int pressed = step != 1;
        require_refused_playing(host, pressed ? PAD_VECTOR : 0, 5 + step, held);
        require_scan(host, pressed ? 0x3E : 0x7F, pressed ? 0x73 : 0x7F, pressed ? 0x7D : 0x7F,
                     pressed ? 0x36 : 0x7F, "refused: input did not continue");
    }

    handler[4] = 0x00; /* The same handler, now switching external video off. */
    memcpy(ram.data, handler, sizeof(handler));
    require_refused_playing(host, 0, 8, held);

    /* The guest's indicator at (1,0) turns from foreground to background only if
       a frame drawn after the return is the one presented. */
    for (step = 0; step < 3; ++step) session_step(host, PAD_FIRE_LEFT | PAD_UP);
    if (!rgb_is(host, 1, 0, 0x5455ED)) fail("refused: returned frame was not presented");
}

static int parse_control(const char *name, host_control *control) {
    static const struct {
        const char *name;
        host_control control;
    } controls[] = {
        {"diagnostic-route", CONTROL_DIAGNOSTIC_ROUTE},
        {"short-step", CONTROL_SHORT_STEP},
        {"long-step", CONTROL_LONG_STEP},
        {"stale-frame", CONTROL_STALE_FRAME},
        {"swap-channels", CONTROL_SWAP_CHANNELS},
        {"short-audio-buffer", CONTROL_SHORT_AUDIO_BUFFER},
        {"lost-audio-block", CONTROL_LOST_AUDIO_BLOCK},
        {"no-start", CONTROL_NO_START},
        {"raw-shift", CONTROL_RAW_SHIFT},
        {"keep-opposites", CONTROL_KEEP_OPPOSITES},
        {"wrap-unused-code", CONTROL_WRAP_UNUSED_CODE},
        {"read-reserved-bits", CONTROL_READ_RESERVED_BITS},
        {"compose-by-value", CONTROL_COMPOSE_BY_VALUE},
        {"skip-restore", CONTROL_SKIP_RESTORE},
        {"skip-restore-quiet", CONTROL_SKIP_RESTORE_QUIET},
        {"skip-new-session-restore", CONTROL_SKIP_NEW_SESSION_RESTORE},
        {"skip-new-session-restore-quiet", CONTROL_SKIP_NEW_SESSION_RESTORE_QUIET},
        {"blank-on-refusal", CONTROL_BLANK_ON_REFUSAL},
        {"stop-on-refusal", CONTROL_STOP_ON_REFUSAL},
        {"latch-on-refusal", CONTROL_LATCH_ON_REFUSAL},
        {"mute-on-refusal", CONTROL_MUTE_ON_REFUSAL},
        {"drop-input-on-refusal", CONTROL_DROP_INPUT_ON_REFUSAL},
    };
    size_t i;
    for (i = 0; i < sizeof(controls) / sizeof(controls[0]); ++i) {
        if (strcmp(name, controls[i].name) == 0) {
            *control = controls[i].control;
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && !parse_control(argv[2], &session.control))) {
        fprintf(stderr, "usage: colecoloco_host FIXTURE_DIR [CONTROL]\n");
        return 2;
    }
    session_load(&session, argv[1],
                 session.control == CONTROL_DIAGNOSTIC_ROUTE ? NULL : "firmware.bin",
                 "gem-grid.bin");
    run_scenario(&session);
    puts("HOST_PROOF step-video-audio:passed");
    run_packed_input(&session, argv[1]);
    puts("HOST_PROOF packed-input:passed");
    run_keypad_hazard(&session);
    puts("HOST_PROOF keypad-or-hazard:observed");
    run_save_restore(&session, argv[1]);
    puts("HOST_PROOF save-restore:passed");
    run_refused_from_start(&session, argv[1]);
    run_refused_and_back(&session, argv[1]);
    puts("HOST_PROOF refused-mode:passed");
    cv_machine_destroy(session.machine);
    return 0;
}

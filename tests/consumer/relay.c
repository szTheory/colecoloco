#include <colecoloco.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

enum {
    NORTH = CV_DIRECTION_NORTH, EAST = CV_DIRECTION_EAST,
    SOUTH = CV_DIRECTION_SOUTH, WEST = CV_DIRECTION_WEST,
    RIGHT_FIRE = 0x10, KEYPAD_1 = 0x20, FIRE = 0x40
};
enum { TITLE, RACE, P1_WINS, P2_WINS, DRAW };
enum { DONT_CHECK_PCM, SILENT, SCORE_CUE };

typedef struct landmark {
    const char *name;
    uint8_t left_input, right_input;
    uint8_t mode, left_score, right_score;
    uint8_t pcm;
} landmark;

static const landmark common[] = {
    {"title", 0, 0, TITLE, 0, 0, SILENT},
    {"start", FIRE, 0, RACE, 0, 0, SILENT},
};

static const landmark match[] = {
    {"wrong-directions", EAST, WEST, RACE, 0, 0, SILENT},
    {"ignored-controls", NORTH | RIGHT_FIRE | KEYPAD_1,
                         SOUTH | RIGHT_FIRE | KEYPAD_1, RACE, 0, 0, SILENT},
    {"both-score", WEST, EAST, RACE, 1, 1, SCORE_CUE},
    {"fire-during-race", FIRE | WEST, EAST, RACE, 1, 1, DONT_CHECK_PCM},
    {"held-directions", WEST, EAST, RACE, 1, 1, DONT_CHECK_PCM},
    {"second-point", EAST, WEST, RACE, 2, 2, SCORE_CUE},
    {"p1-wins", WEST, 0, P1_WINS, 3, 2, SCORE_CUE},
    {"terminal-stays", 0, EAST, P1_WINS, 3, 2, DONT_CHECK_PCM},
    {"p2-restarts", 0, FIRE | EAST, RACE, 0, 0, SILENT},
    {"held-restart-direction", 0, FIRE | EAST, RACE, 0, 0, SILENT},
    {"restart-release", 0, 0, RACE, 0, 0, SILENT},
    {"p2-scores", 0, EAST, RACE, 0, 1, SCORE_CUE},
    {"p2-scores-again", 0, WEST, RACE, 0, 2, SCORE_CUE},
    {"p2-wins", 0, EAST, P2_WINS, 0, 3, SCORE_CUE},
    {"p1-restarts", FIRE, 0, RACE, 0, 0, SILENT},
    {"draw-first", WEST, EAST, RACE, 1, 1, SCORE_CUE},
    {"draw-second", EAST, WEST, RACE, 2, 2, SCORE_CUE},
    {"draw-third", WEST, EAST, DRAW, 3, 3, SCORE_CUE},
    {"draw-hold-1", 0, 0, DRAW, 3, 3, DONT_CHECK_PCM},
    {"draw-hold-2", 0, 0, DRAW, 3, 3, DONT_CHECK_PCM},
    {"draw-hold-3", 0, 0, DRAW, 3, 3, DONT_CHECK_PCM},
    {"cue-expired", 0, 0, DRAW, 3, 3, SILENT},
};

/* The three one-step branches use the same boot/start schedule and differ
   at exactly one input port each. */
static const landmark independent[] = {
    {"both-neutral", 0, 0, RACE, 0, 0, SILENT},
    {"p1-only", WEST, 0, RACE, 1, 0, SCORE_CUE},
    {"p2-only", 0, EAST, RACE, 0, 1, SCORE_CUE},
};

/* Authored five-column glyph rows. Decode the expected screen from the
   published rules and artwork without consuming ROM or emulator VRAM. */
static const uint8_t glyphs[96][7] = {
    ['0'] = {14,17,19,21,25,17,14}, ['1'] = {4,12,4,4,4,4,14},
    ['2'] = {14,17,1,2,4,8,31}, ['3'] = {30,1,1,6,1,1,30},
    ['A'] = {14,17,17,31,17,17,17}, ['D'] = {30,17,17,17,17,17,30},
    ['E'] = {31,16,16,30,16,16,31}, ['F'] = {31,16,16,30,16,16,16},
    ['G'] = {14,17,16,23,17,17,14}, ['H'] = {17,17,17,31,17,17,17},
    ['I'] = {14,4,4,4,4,4,14}, ['L'] = {16,16,16,16,16,16,31},
    ['N'] = {17,25,25,21,19,19,17}, ['O'] = {14,17,17,17,17,17,14},
    ['P'] = {30,17,17,30,16,16,16}, ['R'] = {30,17,17,30,20,18,17},
    ['S'] = {15,16,16,14,1,1,30}, ['T'] = {31,4,4,4,4,4,4},
    ['W'] = {17,17,17,21,21,21,10}, ['Y'] = {17,17,10,4,4,4,4},
    ['C'] = {15,16,16,16,16,16,15}, ['/'] = {1,1,2,4,8,16,16},
    ['-'] = {0,0,0,31,0,0,0}, ['<'] = {0,2,4,8,4,2,0},
    ['>'] = {0,8,4,2,4,8,0},
};

static void put(char screen[24][40], unsigned y, unsigned x, const char *text) {
    memcpy(&screen[y][x], text, strlen(text));
}

static int compare_frame(cv_machine *machine, const landmark *expected, unsigned fields,
                         int wrong_frame) {
    static const char *const messages[] = {
        "FIRE TO START", "RACE", "P1 WINS  FIRE TO RACE",
        "P2 WINS  FIRE TO RACE", "DRAW  FIRE TO RACE"
    };
    char screen[24][40];
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info frame;
    cv_video_status_info mode;
    memset(screen, ' ', sizeof(screen));
    put(screen, 3, 14, "SIGNAL RELAY");
    put(screen, 6, 11, "FIRST TO 3 POINTS");
    put(screen, 8, 8, "------------------------");
    put(screen, 14, 8, "------------------------");
    put(screen, 9, 9, "P1  0/3  <");
    put(screen, 13, 9, "P2  0/3  >");
    screen[9][13] = (char)('0' + expected->left_score);
    screen[13][13] = (char)('0' + expected->right_score);
    screen[9][18] = expected->left_score % 2 == 0 ? '<' : '>';
    screen[13][18] = expected->right_score % 2 == 0 ? '>' : '<';
    put(screen, 17, 9, messages[expected->mode]);
    put(screen, 20, 9, "FOLLOW THE ARROW");

    if (cv_machine_get_video_status(machine, &mode) != CV_STATUS_OK ||
        !mode.supported || mode.latched_mode != CV_VIDEO_MODE_TEXT ||
        mode.refusal_reason != CV_VIDEO_REFUSAL_NONE ||
        cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &frame) != CV_STATUS_OK ||
        frame.width != 256 || frame.height != 192 || frame.row_bytes != 256 ||
        frame.format != CV_VIDEO_FORMAT_PALETTE_INDEX8 || frame.pixel_bytes != sizeof(pixels) ||
        frame.frame_number != fields ||
        frame.completed_at_tick != (uint64_t)fields * CV_NTSC_FIELD_TICKS) {
        fprintf(stderr, "signal relay: %s frame metadata\n", expected->name);
        return 0;
    }
    for (unsigned y = 0; y < 192; ++y) {
        for (unsigned x = 0; x < 256; ++x) {
            uint8_t color = 4;
            if (x >= 6 && x < 246 && y % 8 < 7) {
                unsigned col = (x - 6) / 6;
                unsigned dot = (x - 6) % 6;
                uint8_t row = glyphs[(unsigned char)screen[y / 8][col]][y % 8];
                if (dot < 5 && (row & (16u >> dot)) != 0) color = 15;
            }
            if (wrong_frame && x == 0 && y == 0) color = 5;
            if (pixels[y * 256 + x] != color) {
                fprintf(stderr, "signal relay: %s pixel mismatch at %u,%u\n", expected->name, x, y);
                return 0;
            }
        }
    }
    return 1;
}

static int compare_pcm(cv_machine *machine, const landmark *expected, unsigned fields,
                       int wrong_audio) {
    const uint64_t end = (uint64_t)fields * CV_NTSC_FIELD_TICKS;
    const uint64_t start = end - CV_NTSC_FIELD_TICKS;
    const uint64_t first_sample = start * 48000 / 3579545;
    const uint64_t count = end * 48000 / 3579545 - first_sample;
    cv_audio_block_info info;
    int16_t samples[CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];

    if (expected->pcm == DONT_CHECK_PCM) return 1;
    if (cv_machine_copy_audio_block(machine, samples, CV_NTSC_MAX_FIELD_AUDIO_SAMPLES,
                                    &info) != CV_STATUS_OK ||
        info.format != CV_AUDIO_FORMAT_S16_MONO || info.sample_rate_hz != 48000 ||
        info.first_sample_index != first_sample || info.sample_count != count ||
        info.guest_tick_begin != start || info.guest_tick_end != end) {
        fprintf(stderr, "signal relay: %s PCM metadata\n", expected->name);
        return 0;
    }
    for (uint32_t i = 0; i < info.sample_count; ++i) {
        /* The mean over the ticks of this sample's interval. */
        const uint64_t first_tick = ((first_sample + i) * 3579545 + 47999) / 48000 + 1;
        const uint64_t last_tick = ((first_sample + i + 1) * 3579545 + 47999) / 48000;
        int value = 0;
        if (expected->pcm == SCORE_CUE) {
            for (uint64_t tick = first_tick; tick <= last_tick; ++tick) {
                value += (tick / 2048) % 2 != 0 ? 4096 : -4096;
            }
            value /= (int)(last_tick - first_tick + 1);
            if (wrong_audio && i == 0) value = -value;
        }
        if (samples[i] != value) {
            fprintf(stderr, "signal relay: %s PCM mismatch at sample %u\n", expected->name, i);
            return 0;
        }
    }
    return 1;
}

static cv_controller_state controller(uint8_t input) {
    const uint8_t buttons = ((input & FIRE) != 0 ? CV_FIRE_LEFT : 0) |
                            ((input & RIGHT_FIRE) != 0 ? CV_FIRE_RIGHT : 0);
    return (cv_controller_state){
        input & (NORTH | EAST | SOUTH | WEST), buttons,
        (input & KEYPAD_1) != 0 ? CV_KEYPAD_1 : 0
    };
}

static int step(cv_machine *machine, const landmark *expected, unsigned *fields,
                int wrong_frame, int wrong_audio) {
    const cv_controller_inputs inputs = {{
        controller(expected->left_input), controller(expected->right_input)
    }};
    const uint8_t state[] = {expected->mode, expected->left_score, expected->right_score};
    const unsigned advance_fields = *fields == 0 ? 4 : 2;
    if (cv_machine_set_controller_inputs(machine, &inputs) != CV_STATUS_OK) return 0;
    for (unsigned i = 0; i < advance_fields; ++i) {
        cv_advance_result result;
        if (cv_machine_advance(machine, CV_NTSC_FIELD_TICKS, &result) != CV_STATUS_OK ||
            result.ticks_advanced != CV_NTSC_FIELD_TICKS ||
            result.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED) return 0;
        ++*fields;
    }
    for (unsigned i = 0; i < sizeof(state); ++i) {
        uint8_t actual;
        if (cv_machine_peek_ram(machine, (uint16_t)(0x6100 + i), &actual) != CV_STATUS_OK ||
            actual != state[i]) {
            fprintf(stderr, "signal relay: %s state mismatch at byte %u\n", expected->name, i);
            return 0;
        }
    }
    return compare_frame(machine, expected, *fields, wrong_frame) &&
           compare_pcm(machine, expected, *fields, wrong_audio);
}

static int read_image(const char *root, const char *name, uint8_t *bytes, size_t size) {
    char path[4096];
    int length = snprintf(path, sizeof(path), "%s/%s", root, name);
    if (length < 0 || (size_t)length >= sizeof(path)) return 0;
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0;
    int ok = fread(bytes, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

static int play(const cv_machine_config *config, cv_byte_span cartridge,
                const landmark *script, size_t count, int wrong_frame, int wrong_audio) {
    cv_machine *machine = NULL;
    unsigned fields = 0;
    if (cv_machine_create(config, &machine) != CV_STATUS_OK) return 0;

    int ok = cv_machine_load_flat_cartridge(machine, cartridge) == CV_STATUS_OK;
    for (size_t i = 0; ok && i < sizeof(common) / sizeof(common[0]); ++i) {
        ok = step(machine, &common[i], &fields, wrong_frame, wrong_audio);
    }
    for (size_t i = 0; ok && i < count; ++i) {
        ok = step(machine, &script[i], &fields, wrong_frame, wrong_audio);
    }
    cv_machine_destroy(machine);
    return ok;
}

int main(int argc, char **argv) {
    uint8_t firmware[CV_FIRMWARE_SIZE_BYTES], game[8192];
    if (argc < 2 || argc > 3) return 2;
    const char *control = argc == 3 ? argv[2] : "";
    int wrong_frame = strcmp(control, "--wrong-frame") == 0;
    int wrong_audio = strcmp(control, "--wrong-audio") == 0;
    int omit_proof = strcmp(control, "--omit-proof") == 0;
    if (argc == 3 && !wrong_frame && !wrong_audio && !omit_proof) return 2;
    if (!read_image(argv[1], "firmware.bin", firmware, sizeof(firmware)) ||
        !read_image(argv[1], "signal-relay.bin", game, sizeof(game))) {
        fputs("signal relay: required fixture missing or wrong extent\n", stderr);
        return 1;
    }
    const cv_machine_config config = {
        CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE, {firmware, sizeof(firmware)}
    };
    const cv_byte_span cartridge = {game, sizeof(game)};
    if (!play(&config, cartridge, match, sizeof(match) / sizeof(match[0]),
              wrong_frame, wrong_audio)) return 1;
    for (size_t i = 0; i < sizeof(independent) / sizeof(independent[0]); ++i) {
        if (!play(&config, cartridge, &independent[i], 1, 0, 0)) return 1;
    }
    if (!omit_proof) puts("RELAY_PROOF match-both-winners-draw-restart-two-ports-text-pcm:passed");
    return 0;
}

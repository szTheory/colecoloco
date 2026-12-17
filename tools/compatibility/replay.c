#include <colecoloco.h>

#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FIELD_COUNT = 10, FIRST_FIRE_FIELD = 5, CHECKPOINT_FIELD = 8 };
enum replay_mode { REPLAY, SAVE, SAVE_NEUTRAL, RESUME, REFUSE };

/* A checkpoint keeps the length its producer wrote; older state schemas are
 * shorter than the current one, and the core decides which lengths it accepts. */
static size_t read_checkpoint(const char *name, uint8_t *bytes, size_t capacity) {
    FILE *file = fopen(name, "rb");
    size_t length;
    int ok;
    if (file == NULL) return 0;
    length = fread(bytes, 1, capacity, file);
    ok = fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok ? length : 0;
}

static int read_fixture(const char *name, uint8_t *bytes, size_t size) {
    FILE *file = fopen(name, "rb");
    int ok;
    if (file == NULL) return 0;
    ok = fread(bytes, 1, size, file) == size && fgetc(file) == EOF && !ferror(file);
    return fclose(file) == 0 && ok;
}

static int create_machine(const char *firmware_path, const char *cart_path,
                          cv_machine **machine) {
    uint8_t firmware[CV_FIRMWARE_SIZE_BYTES];
    uint8_t cart[CV_CARTRIDGE_SIZE_BYTES];
    const cv_machine_config config = {
        CV_PROFILE_BASE_NTSC, CV_BOOT_NORMAL_FIRMWARE, {firmware, sizeof(firmware)}
    };

    return read_fixture(firmware_path, firmware, sizeof(firmware)) &&
        read_fixture(cart_path, cart, sizeof(cart)) &&
        cv_machine_create(&config, machine) == CV_STATUS_OK &&
        cv_machine_load_flat_cartridge(*machine, (cv_byte_span){cart, sizeof(cart)}) ==
            CV_STATUS_OK;
}

static int advance_field(cv_machine *machine, unsigned int field, int neutral) {
    cv_controller_inputs inputs = {0};
    cv_advance_result result;
    if (!neutral && field >= FIRST_FIRE_FIELD && field <= CHECKPOINT_FIELD) {
        inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
    }
    return cv_machine_set_controller_inputs(machine, &inputs) == CV_STATUS_OK &&
        cv_machine_advance(machine, CV_NTSC_FIELD_TICKS, &result) == CV_STATUS_OK &&
        result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED &&
        result.ticks_advanced == CV_NTSC_FIELD_TICKS;
}

static int capture_field(cv_machine *machine, FILE *capture) {
    cv_video_status_info video_status;
    cv_video_frame_info video;
    cv_audio_block_info audio;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    int16_t samples[CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];
    uint8_t pcm[2 * CV_NTSC_MAX_FIELD_AUDIO_SAMPLES];
    const cv_status status_result = cv_machine_get_video_status(machine, &video_status);
    const cv_status video_result = cv_machine_copy_video_frame(
        machine, pixels, sizeof(pixels), &video);
    const cv_status audio_result = cv_machine_copy_audio_block(
        machine, samples, CV_NTSC_MAX_FIELD_AUDIO_SAMPLES, &audio);

    if (status_result != CV_STATUS_OK || video_result != CV_STATUS_OK ||
        audio_result != CV_STATUS_OK || video.pixel_bytes != sizeof(pixels) ||
        audio.sample_count > CV_NTSC_MAX_FIELD_AUDIO_SAMPLES) {
        fprintf(stderr, "output unavailable or invalid (status=%d video=%d audio=%d)\n",
                (int)status_result, (int)video_result, (int)audio_result);
        return 0;
    }
    for (size_t index = 0; index < audio.sample_count; ++index) {
        const uint16_t bits = (uint16_t)samples[index];
        pcm[2 * index] = (uint8_t)bits;
        pcm[2 * index + 1] = (uint8_t)(bits >> 8);
    }
    return fprintf(capture,
                   "%" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu64 " %" PRIu64
                   " %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32
                   " %" PRIu64 " %" PRIu64
                   " %" PRIu32 " %" PRIu32 " %" PRIu32 " %" PRIu32
                   " %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
                   video_status.supported, video_status.latched_mode, video_status.refusal_reason,
                   video_status.frame_number, video_status.completed_at_tick,
                   video.width, video.height, video.row_bytes, video.pixel_bytes, video.format,
                   video.frame_number, video.completed_at_tick,
                   audio.sample_rate_hz, audio.format, audio.sample_count, audio.reserved,
                   audio.first_sample_index, audio.guest_tick_begin, audio.guest_tick_end) > 0 &&
        fwrite(pixels, 1, sizeof(pixels), capture) == sizeof(pixels) &&
        fwrite(pcm, 2, audio.sample_count, capture) == audio.sample_count;
}

static int write_state(cv_machine *machine, const char *path) {
    size_t size, written;
    uint8_t *bytes;
    FILE *file;
    int ok = 0;

    if (cv_machine_get_state_size(machine, &size) != CV_STATUS_OK) return 0;
    bytes = malloc(size);
    if (bytes == NULL) return 0;
    if (cv_machine_save_state(machine, bytes, size, &written) == CV_STATUS_OK && written == size) {
        file = fopen(path, "wb");
        if (file != NULL) {
            ok = fwrite(bytes, 1, size, file) == size;
            if (fclose(file) != 0) ok = 0;
        }
    }
    free(bytes);
    return ok;
}

static int import_state(cv_machine *machine, const char *path, enum replay_mode mode) {
    size_t size, written, length = 0;
    uint8_t *bytes = NULL, *before = NULL, *after = NULL;
    cv_status status;
    int ok = 0;

    if (cv_machine_get_state_size(machine, &size) != CV_STATUS_OK) goto cleanup;
    bytes = malloc(size);
    if (bytes != NULL) length = read_checkpoint(path, bytes, size);
    if (length == 0) {
        fprintf(stderr, "checkpoint missing or invalid extent\n");
        goto cleanup;
    }
    if (mode == REFUSE) {
        before = malloc(size);
        after = malloc(size);
        if (before == NULL || after == NULL ||
            cv_machine_save_state(machine, before, size, &written) != CV_STATUS_OK ||
            written != size) goto cleanup;
    }
    status = cv_machine_load_state(machine, bytes, length);
    if (mode == REFUSE) {
        ok = status == CV_STATUS_STATE_MISMATCH &&
            cv_machine_save_state(machine, after, size, &written) == CV_STATUS_OK &&
            written == size && memcmp(before, after, size) == 0;
        if (ok) puts("identity mismatch refused; live state preserved");
    } else {
        cv_video_status_info video;
        cv_audio_block_info audio;
        int16_t sample;
        ok = status == CV_STATUS_OK &&
            cv_machine_get_video_status(machine, &video) == CV_STATUS_VIDEO_NOT_READY &&
            cv_machine_copy_audio_block(machine, &sample, 1, &audio) == CV_STATUS_AUDIO_NOT_READY;
    }
    if (!ok) fprintf(stderr, "unexpected checkpoint import or postcondition (status=%d)\n",
                     (int)status);

cleanup:
    free(after);
    free(before);
    free(bytes);
    return ok;
}

static int guest_ram_matches(cv_machine *machine, const uint8_t expected[10]) {
    for (unsigned int index = 0; index < 10; ++index) {
        uint8_t actual;
        if (cv_machine_peek_ram(machine, (uint16_t)(0x6100u + index), &actual) != CV_STATUS_OK ||
            actual != expected[index]) return 0;
    }
    return 1;
}

static int replay_identity(FILE *stream) {
    return fprintf(stream, "%s %u\n", CV_VERSION_STRING, (unsigned int)CV_BEHAVIOR_REVISION) > 0;
}

int main(int argc, char **argv) {
    /* Literal start-scenario expectations from tests/consumer/game.c. */
    const uint8_t title[10] = {0, 1, 1, 0, 0, 0, 0, 0, 4, 0};
    const uint8_t checkpoint_playing[10] = {1, 1, 1, 0, 0, 0, 1, 1, 8, 0};
    const uint8_t playing[10] = {1, 1, 1, 0, 0, 0, 0, 1, 10, 0};
    enum replay_mode mode = REPLAY;
    cv_machine *machine = NULL;
    FILE *capture = NULL;
    unsigned int first_field = 1;
    int ok = 0;

    if (argc == 2 && strcmp(argv[1], "--identity") == 0) return replay_identity(stdout) ? 0 : 1;
    if (argc == 6) {
        if (strcmp(argv[4], "save") == 0) mode = SAVE;
        else if (strcmp(argv[4], "save-neutral") == 0) mode = SAVE_NEUTRAL;
        else if (strcmp(argv[4], "resume") == 0) mode = RESUME;
        else if (strcmp(argv[4], "refuse") == 0) mode = REFUSE;
        else return 1;
    } else if (argc != 4) {
        return 1;
    }
    if (!create_machine(argv[1], argv[2], &machine)) {
        fprintf(stderr, "cannot initialize replay\n");
        goto cleanup;
    }
    if (mode == RESUME || mode == REFUSE) {
        for (unsigned int field = 1; field < FIRST_FIRE_FIELD; ++field) {
            if (!advance_field(machine, field, 1)) goto cleanup;
        }
        if (!guest_ram_matches(machine, title)) {
            fprintf(stderr, "consumer did not reach its distinct title state\n");
            goto cleanup;
        }
        if (!import_state(machine, argv[5], mode)) goto cleanup;
        if (mode == REFUSE) {
            ok = 1;
            goto cleanup;
        }
        first_field = CHECKPOINT_FIELD + 1;
    }
    capture = fopen(argv[3], "wb");
    if (capture == NULL || !replay_identity(capture)) {
        fprintf(stderr, "cannot open replay capture\n");
        goto cleanup;
    }
    for (unsigned int field = first_field; field <= FIELD_COUNT; ++field) {
        if (!advance_field(machine, field, mode == SAVE_NEUTRAL) ||
            !capture_field(machine, capture)) {
            fprintf(stderr, "incomplete replay at field %u\n", field);
            goto cleanup;
        }
        if (field == CHECKPOINT_FIELD && (mode == SAVE || mode == SAVE_NEUTRAL) &&
            ((mode == SAVE && !guest_ram_matches(machine, checkpoint_playing)) ||
             !write_state(machine, argv[5]))) {
            fprintf(stderr, "could not write historical checkpoint\n");
            goto cleanup;
        }
    }
    if ((mode == SAVE || mode == RESUME) && !guest_ram_matches(machine, playing)) {
        fprintf(stderr, "continuation does not match Gem Grid start guest RAM\n");
        goto cleanup;
    }
    ok = 1;

cleanup:
    if (capture != NULL && fclose(capture) != 0) ok = 0;
    cv_machine_destroy(machine);
    return ok ? 0 : 1;
}

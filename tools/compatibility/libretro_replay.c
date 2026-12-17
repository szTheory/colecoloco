/* Headless frontend used by check_libretro_replay.py. */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "libretro.h"

enum { WIDTH = 256, HEIGHT = 192, RAM_OFFSET = 0x100, RAM_BYTES = 10,
       MAX_AUDIO_FRAMES = 4096, FIELDS = 18, CHECKPOINT_FIELD = 14,
       STATE_LIMIT = 1024 * 1024 };

typedef void (RETRO_CALLCONV *set_environment_fn)(retro_environment_t);
typedef void (RETRO_CALLCONV *set_video_refresh_fn)(retro_video_refresh_t);
typedef void (RETRO_CALLCONV *set_audio_sample_batch_fn)(retro_audio_sample_batch_t);
typedef void (RETRO_CALLCONV *set_input_poll_fn)(retro_input_poll_t);
typedef void (RETRO_CALLCONV *set_input_state_fn)(retro_input_state_t);
typedef unsigned (RETRO_CALLCONV *api_version_fn)(void);
typedef void (RETRO_CALLCONV *get_system_info_fn)(struct retro_system_info *);
typedef void (RETRO_CALLCONV *get_system_av_info_fn)(struct retro_system_av_info *);
typedef void (RETRO_CALLCONV *init_fn)(void);
typedef void (RETRO_CALLCONV *deinit_fn)(void);
typedef bool (RETRO_CALLCONV *load_game_fn)(const struct retro_game_info *);
typedef void (RETRO_CALLCONV *unload_game_fn)(void);
typedef void (RETRO_CALLCONV *run_fn)(void);
typedef size_t (RETRO_CALLCONV *serialize_size_fn)(void);
typedef bool (RETRO_CALLCONV *serialize_fn)(void *, size_t);
typedef bool (RETRO_CALLCONV *unserialize_fn)(const void *, size_t);
typedef void *(RETRO_CALLCONV *get_memory_data_fn)(unsigned);
typedef size_t (RETRO_CALLCONV *get_memory_size_fn)(unsigned);

typedef struct frontend {
    const char *system_dir;
    unsigned field;
    unsigned buttons;
    unsigned video_calls;
    unsigned input_polls;
    unsigned audio_calls;
    size_t audio_frames;
    unsigned width;
    unsigned height;
    size_t pitch;
    bool pixel_format_accepted;
    unsigned fps_millihz;
    unsigned sample_rate;
    uint16_t pixels[WIDTH * HEIGHT];
    int16_t audio[MAX_AUDIO_FRAMES * 2];
    char error[160];
} frontend;

static frontend host;

static void fail(const char *message) {
    if (host.error[0] == '\0')
        snprintf(host.error, sizeof(host.error), "%s", message);
}

static bool RETRO_CALLCONV environment(unsigned command, void *data) {
    switch (command) {
    case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
        *(const char **)data = host.system_dir;
        return true;
    case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
        host.pixel_format_accepted = *(enum retro_pixel_format *)data == RETRO_PIXEL_FORMAT_RGB565;
        return host.pixel_format_accepted;
    case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION:
        *(unsigned *)data = 2;
        return true;
    case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2:
    case RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS:
        return true;
    case RETRO_ENVIRONMENT_GET_VARIABLE: {
        struct retro_variable *variable = (struct retro_variable *)data;
        if (strcmp(variable->key, "colecoloco_keypad_modifier") == 0)
            variable->value = "L3";
        else if (strcmp(variable->key, "colecoloco_keypad_layout") == 0)
            variable->value = "Shoulder";
        else if (strcmp(variable->key, "colecoloco_keypad_suppress") == 0)
            variable->value = "On";
        else
            return false;
        return true;
    }
    case RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE:
        *(bool *)data = false;
        return true;
    default:
        return false;
    }
}

static void RETRO_CALLCONV video_refresh(const void *data, unsigned width,
                                         unsigned height, size_t pitch) {
    unsigned row;
    ++host.video_calls;
    host.width = width;
    host.height = height;
    host.pitch = pitch;
    if (!data || width != WIDTH || height != HEIGHT || pitch < WIDTH * 2u ||
        pitch > 4096 || (pitch & 1u) != 0) {
        fail("invalid video callback geometry or payload");
        return;
    }
    for (row = 0; row < HEIGHT; ++row)
        memcpy((uint8_t *)host.pixels + (size_t)row * WIDTH * 2u,
               (const uint8_t *)data + (size_t)row * pitch, WIDTH * 2u);
}

static size_t RETRO_CALLCONV audio_batch(const int16_t *data, size_t frames) {
    ++host.audio_calls;
    if (!data || frames == 0 || frames > MAX_AUDIO_FRAMES ||
        frames > MAX_AUDIO_FRAMES - host.audio_frames) {
        fail("invalid or oversized audio callback payload");
        return 0;
    }
    memcpy(host.audio + host.audio_frames * 2u, data,
           frames * 2u * sizeof(int16_t));
    host.audio_frames += frames;
    return frames;
}

static void RETRO_CALLCONV input_poll(void) {
    ++host.input_polls;
}

static int16_t RETRO_CALLCONV input_state(unsigned port, unsigned device,
                                          unsigned index, unsigned id) {
    (void)index;
    if (port != 0 || device != RETRO_DEVICE_JOYPAD)
        return 0;
    if (id == RETRO_DEVICE_ID_JOYPAD_RIGHT && (host.buttons & 1u))
        return 1;
    if (id == RETRO_DEVICE_ID_JOYPAD_B && (host.buttons & 2u))
        return 1;
    return 0;
}

static int write_u32(FILE *file, uint32_t value) {
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8),
                        (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    return fwrite(bytes, 1, sizeof(bytes), file) == sizeof(bytes);
}

static unsigned scheduled_buttons(unsigned field, int mutant) {
    unsigned buttons = 0;
    if (field >= 5 && field <= 6)
        buttons |= 2u;
    if ((field >= 9 && field <= 12) || (field >= 15 && field <= 16))
        buttons |= 1u;
    if (mutant && field >= 15 && field <= 16)
        buttons &= ~1u;
    return buttons;
}

static int read_state(const char *path, uint8_t **data, size_t *size) {
    FILE *file = fopen(path, "rb");
    struct stat info;
    if (!file || fstat(fileno(file), &info) != 0 || info.st_size <= 0 ||
        info.st_size > STATE_LIMIT) {
        if (file) fclose(file);
        fail("checkpoint state has an invalid extent");
        return 0;
    }
    *size = (size_t)info.st_size;
    *data = (uint8_t *)malloc(*size);
    if (!*data || fread(*data, 1, *size, file) != *size) {
        fclose(file);
        free(*data);
        *data = NULL;
        fail("checkpoint state read failed");
        return 0;
    }
    fclose(file);
    return 1;
}

static int write_state(const char *path, serialize_size_fn size_fn,
                       serialize_fn save_fn) {
    size_t size = size_fn();
    uint8_t *data;
    FILE *file;
    int ok;
    if (!size || size > STATE_LIMIT) {
        fail("core reported an invalid checkpoint size");
        return 0;
    }
    data = (uint8_t *)malloc(size);
    if (!data || !save_fn(data, size)) {
        free(data);
        fail("core refused checkpoint serialization");
        return 0;
    }
    file = fopen(path, "wb");
    if (!file) {
        free(data);
        fail("checkpoint state file could not be created");
        return 0;
    }
    ok = fwrite(data, 1, size, file) == size;
    if (fclose(file) != 0) ok = 0;
    free(data);
    if (!ok) fail("checkpoint state write failed");
    return ok;
}

static int record_field(FILE *capture, unsigned field, get_memory_data_fn data_fn,
                        get_memory_size_fn size_fn) {
    void *memory = data_fn(RETRO_MEMORY_SYSTEM_RAM);
    size_t memory_size = size_fn(RETRO_MEMORY_SYSTEM_RAM);
    uint8_t *ram;
    unsigned i;
    if (host.error[0]) return 0;
    if (host.video_calls != 1 || host.input_polls != 1 ||
        host.audio_calls != 1 || host.audio_frames == 0 ||
        memory == NULL || memory_size < RAM_OFFSET + RAM_BYTES) {
        fail("field observations are incomplete");
        return 0;
    }
    ram = (uint8_t *)memory + RAM_OFFSET;
    if (!write_u32(capture, field) || !write_u32(capture, host.buttons) ||
        fwrite(ram, 1, RAM_BYTES, capture) != RAM_BYTES ||
        !write_u32(capture, host.video_calls) || !write_u32(capture, host.input_polls) ||
        !write_u32(capture, host.audio_calls) ||
        !write_u32(capture, (uint32_t)host.audio_frames) ||
        !write_u32(capture, host.width) || !write_u32(capture, host.height) ||
        !write_u32(capture, (uint32_t)host.pitch) ||
        fwrite(host.pixels, sizeof(host.pixels), 1, capture) != 1) {
        fail("capture write failed");
        return 0;
    }
    for (i = 0; i < host.audio_frames * 2u; ++i) {
        uint16_t sample = (uint16_t)host.audio[i];
        uint8_t bytes[2] = {(uint8_t)sample, (uint8_t)(sample >> 8)};
        if (fwrite(bytes, 1, sizeof(bytes), capture) != sizeof(bytes)) {
            fail("capture audio write failed");
            return 0;
        }
    }
    return 1;
}

static void *required_symbol(void *library, const char *name) {
    void *symbol = dlsym(library, name);
    if (!symbol) {
        fprintf(stderr, "missing libretro symbol %s\n", name);
        exit(2);
    }
    return symbol;
}

#define LOAD_FN(LIB, NAME) NAME##_fn NAME = (NAME##_fn)required_symbol(LIB, "retro_" #NAME)

int main(int argc, char **argv) {
    void *library;
    const char *mode;
    const char *state_path;
    const char *capture_path;
    struct retro_game_info game;
    FILE *capture;
    unsigned first_field = 1, last_field = FIELDS, field;
    int mutant = 0;
    int loaded = 0;
    uint8_t *state = NULL;
    size_t state_size = 0;
    int exit_code = 1;

    if (argc != 7 && argc != 8) {
        fprintf(stderr, "usage: frontend CORE SYSTEM_DIR CARTRIDGE MODE CAPTURE STATE [VERSION]\n");
        return 2;
    }
    host.system_dir = argv[2];
    mode = argv[4];
    capture_path = argv[5];
    state_path = argv[6];
    if (strcmp(mode, "baseline") != 0 && strcmp(mode, "repeat") != 0 &&
        strcmp(mode, "mutant") != 0 && strcmp(mode, "restore") != 0) {
        fprintf(stderr, "unknown frontend mode\n");
        return 2;
    }
    mutant = strcmp(mode, "mutant") == 0;
    if (strcmp(mode, "restore") == 0) first_field = CHECKPOINT_FIELD + 1;
    library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        fprintf(stderr, "dlopen failed: %s\n", dlerror());
        return 2;
    }
    LOAD_FN(library, set_environment);
    LOAD_FN(library, set_video_refresh);
    LOAD_FN(library, set_audio_sample_batch);
    LOAD_FN(library, set_input_poll);
    LOAD_FN(library, set_input_state);
    LOAD_FN(library, api_version);
    LOAD_FN(library, get_system_info);
    LOAD_FN(library, get_system_av_info);
    LOAD_FN(library, init);
    LOAD_FN(library, deinit);
    LOAD_FN(library, load_game);
    LOAD_FN(library, unload_game);
    LOAD_FN(library, run);
    LOAD_FN(library, serialize_size);
    LOAD_FN(library, serialize);
    LOAD_FN(library, unserialize);
    LOAD_FN(library, get_memory_data);
    LOAD_FN(library, get_memory_size);
    if (api_version() != RETRO_API_VERSION) {
        fail("libretro API version mismatch");
        goto cleanup;
    }
    set_environment(environment);
    set_video_refresh(video_refresh);
    set_audio_sample_batch(audio_batch);
    set_input_poll(input_poll);
    set_input_state(input_state);
    init();
    {
        struct retro_system_info info;
        struct retro_system_av_info av;
        memset(&info, 0, sizeof(info));
        memset(&av, 0, sizeof(av));
        get_system_info(&info);
        if (argc == 8) {
            if (!info.library_version || strcmp(info.library_version, argv[7]) != 0) {
                fail("libretro runtime adapter version differs from package metadata");
                goto deinit;
            }
            printf("%s\n", info.library_version);
        }
        get_system_av_info(&av);
        if (!info.library_name || strcmp(info.library_name, "ColecoLoco") != 0 ||
            av.geometry.base_width != WIDTH || av.geometry.base_height != HEIGHT ||
            av.geometry.max_width < WIDTH || av.geometry.max_height < HEIGHT ||
            av.timing.sample_rate != 48000.0 || av.timing.fps < 59.9 ||
            av.timing.fps > 60.0) {
            fail("libretro system identity or audio-video timing differs from the supported target");
            goto deinit;
        }
        host.fps_millihz = (unsigned)(av.timing.fps * 1000.0 + 0.5);
        host.sample_rate = (unsigned)av.timing.sample_rate;
    }
    memset(&game, 0, sizeof(game));
    game.path = argv[3];
    if (!load_game(&game)) {
        fail("libretro cartridge or original firmware load failed");
        goto deinit;
    }
    loaded = 1;
    if (strcmp(mode, "restore") == 0) {
        if (!read_state(state_path, &state, &state_size) ||
            !unserialize(state, state_size)) {
            fail("libretro checkpoint restore failed");
            goto unload;
        }
        free(state);
        state = NULL;
    }
    capture = fopen(capture_path, "wb");
    if (!capture) {
        fail("capture file could not be created");
        goto unload;
    }
    if (fwrite("LRP1", 1, 4, capture) != 4 ||
        !write_u32(capture, host.fps_millihz) ||
        !write_u32(capture, host.sample_rate)) {
        fail("capture header write failed");
        fclose(capture);
        goto unload;
    }
    if (!host.pixel_format_accepted) {
        fail("RGB565 pixel format was not explicitly accepted");
        fclose(capture);
        goto unload;
    }
    for (field = first_field; field <= last_field; ++field) {
        host.field = field;
        host.buttons = scheduled_buttons(field, mutant);
        host.video_calls = host.input_polls = host.audio_calls = 0;
        host.audio_frames = 0;
        host.width = host.height = 0;
        host.pitch = 0;
        memset(host.error, 0, sizeof(host.error));
        run();
        if (!record_field(capture, field, get_memory_data, get_memory_size)) break;
        if (field == CHECKPOINT_FIELD && strcmp(mode, "baseline") == 0 &&
            !write_state(state_path, serialize_size, serialize)) break;
    }
    if (fclose(capture) != 0 && !host.error[0])
        fail("capture close failed");
    if (!host.error[0] && field > last_field) exit_code = 0;
unload:
    if (loaded) unload_game();
deinit:
    deinit();
cleanup:
    free(state);
    if (host.error[0]) fprintf(stderr, "%s\n", host.error);
    dlclose(library);
    return exit_code;
}

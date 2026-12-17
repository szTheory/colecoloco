/*
 * Deterministic save-state fuzzer. It mutates states saved by two original
 * guests, mostly one field at a time with the checksum repaired, and loads each
 * from an allocation of exactly its length, so a sanitizer sees any overread.
 * A refused state must leave the machine as it was; an accepted one must run,
 * give its output, save, and load its own save.
 *
 * Random draws rarely hit a range check, so a table of one out-of-range value
 * per checked field runs first and each must be refused. A range check that is
 * missing from the table is only tested by those draws.
 *
 * --plant-overread declares one byte more than it allocates. It is the negative
 * control for AddressSanitizer and must not survive under it.
 *
 * Copyright 2026 ColecoLoco contributors
 * SPDX-License-Identifier: Apache-2.0
 */

#include "internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FUZZ_SEED UINT32_C(0x5EEDC01E)
#define FUZZ_ITERATIONS 600u
/* Kinds 0 to 8 are drawn; kind 9 changes the length, which needs few cases. */
#define LENGTH_KIND 9u
#define LENGTH_EVERY 41u
#define MIN_ACCEPTED_FIELDS 100u
#define BASE_COUNT 6u
#define MAX_FIELDS 160u
#define MAX_EXTENSION 16u
#define FIRST_FIELD \
    ((size_t)CV_MACHINE_STATE_HEADER_SIZE + (size_t)CV_MACHINE_STATE_IDENTITY_SIZE)

#define COUNT_ONE(type, name, count) +1
enum {
    CPU_FIELD_COUNT = 0 CV_MACHINE_CPU_FIELDS(COUNT_ONE),
    BUS_FIELD_COUNT = 0 CV_MACHINE_BUS_FIELDS(COUNT_ONE),
    /* control_pending is the sixth VDP field. */
    CONTROL_PENDING_FIELD = CPU_FIELD_COUNT + 1 + BUS_FIELD_COUNT + 5
};
#undef COUNT_ONE

/* The position of each field in a state, in the order src/state.c writes them.
   The input fields are numbered from F_input; the bank and, after it, the sample
   sum follow them. */
#define CPU_INDEX(type, name, count) F_cpu_##name,
#define BUS_INDEX(type, name, count) F_bus_##name,
#define VDP_INDEX(type, name, count) F_vdp_##name,
#define PSG_INDEX(type, name, count) F_psg_##name,
#define COUNT_ONE(type, name, count) +1
enum {
    CV_MACHINE_CPU_FIELDS(CPU_INDEX)
    F_ram,
    CV_MACHINE_BUS_FIELDS(BUS_INDEX)
    CV_MACHINE_VDP_FIELDS(VDP_INDEX)
    CV_MACHINE_PSG_FIELDS(PSG_INDEX)
    F_input,
    F_bank = F_input + (0 CV_MACHINE_INPUT_FIELDS(COUNT_ONE))
};
#undef CPU_INDEX
#undef BUS_INDEX
#undef VDP_INDEX
#undef PSG_INDEX
#undef COUNT_ONE

/* A value that stands for the base's own draw_index. */
#define DRAWN_BUFFER UINT32_MAX
/* After the bank in a MegaCart state, in its place in a flat one. */
#define F_sample_sum (F_bank + 1)

/* width bytes of value, written at byte at of a field. */
typedef struct bad_value {
    unsigned field;
    size_t at;
    unsigned width;
    uint32_t value;
} bad_value;

static const bad_value bad_values[] = {
    {F_cpu_step, 0, 2, CV_Z80_MAX_DECODER_STEP + 1},
    {F_cpu_hlx_idx, 0, 1, 3},
    {F_cpu_im, 0, 1, 3},
    {F_vdp_frames, 0, 1, CV_PALETTE_ENTRY_COUNT},
    {F_vdp_sprite_color, 0, 1, CV_PALETTE_ENTRY_COUNT},
    {F_vdp_draw_index, 0, 1, 2},
    {F_vdp_completed_index, 0, 1, 2},
    /* The completed field in the buffer still being drawn. */
    {F_vdp_completed_index, 0, 1, DRAWN_BUFFER},
    {F_vdp_raster_line, 0, 2, CV_VDP_LINES_PER_FIELD},
    {F_vdp_raster_dot, 0, 2, CV_VDP_DOTS_PER_LINE},
    {F_vdp_address, 0, 2, CV_VDP_VRAM_SIZE},
    {F_vdp_mode_latched_line, 0, 2, CV_VDP_LINES_PER_FIELD},
    {F_vdp_sprite_line_number, 0, 2, CV_VDP_LINES_PER_FIELD},
    {F_psg_tone_period, 0, 2, 0x400},
    {F_psg_tone_elapsed, 0, 2, 1025},
    {F_psg_tone_output, 0, 1, 2},
    {F_psg_attenuation, 0, 1, 16},
    {F_psg_latched_register, 0, 1, 8},
    {F_psg_noise_control, 0, 1, 8},
    {F_psg_noise_lfsr, 0, 2, 0x8000},
    {F_psg_noise_elapsed, 0, 2, 2049},
    {F_psg_noise_output, 0, 1, 2},
    {F_psg_divider_phase, 0, 1, 16},
    {F_psg_ready_busy_edges, 0, 1, 33},
    {F_psg_sample_phase, 0, 4, CV_NTSC_CPU_CLOCK_HZ},
    {F_psg_block_sample_count, 0, 4, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE + 1},
    /* A nonzero sample past the block. */
    {F_psg_audio_samples, 2 * (CV_AUDIO_MAX_SAMPLES_PER_ADVANCE - 1), 2, 1},
    /* Per port: directions, fire buttons, keypad. */
    {F_input + 0, 0, 1, 0x10},
    {F_input + 1, 0, 1, 0x10},
    {F_input + 2, 0, 2, CV_KEYPAD_1 | CV_KEYPAD_2},
    {F_input + 3, 0, 1, CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH},
    {F_input + 3, 0, 1, CV_DIRECTION_EAST | CV_DIRECTION_WEST},
    {F_input + 4, 0, 1, 0x10},
    {F_input + 5, 0, 2, 0x1000},
    /* MegaCart only: the first bank past a 64 KiB image, and the largest. */
    {F_bank, 0, 1, CV_MEGACART_SIZE_64K_BYTES / CV_MEGACART_BANK_SIZE_BYTES},
    {F_bank, 0, 1, 0xFF},
    {F_sample_sum, 0, 4, 0x7FFFFFFF},
};

/* DI; a short loud tone; one byte of a two-byte VDP command; then read the
   $C000-$FFFF window forever, so a loaded MegaCart bank is used. */
static const uint8_t program[] = {
    0xF3,
    0x3E, 0x8E, 0xD3, 0xFF, /* tone 0 period, low bits */
    0x3E, 0x01, 0xD3, 0xFF, /* high bits */
    0x3E, 0x90, 0xD3, 0xFF, /* full volume */
    0x3E, 0x34, 0xD3, 0xBF, /* first control byte, never completed */
    0x3A, 0x00, 0xC0,       /* LD A,($C000) */
    0x18, 0xFB              /* back to the read */
};

typedef struct base_state {
    cv_machine *machine;
    uint8_t *bytes;
    size_t length;
} base_state;

static uint8_t megacart_image[CV_MEGACART_SIZE_64K_BYTES];
static uint8_t flat_image[64];
static uint8_t video[CV_VIDEO_PIXEL_BYTES];
static int16_t audio[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
static uint32_t random_state = FUZZ_SEED;

static void require(int condition, const char *message) {
    if (condition) return;
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
}

static void *allocate(size_t size) {
    void *memory = malloc(size ? size : 1u);
    require(memory != NULL, "out of memory");
    return memory;
}

static uint32_t next_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

static size_t below(size_t limit) { return (size_t)next_random() % limit; }

static uint32_t read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void write_u32(uint8_t *p, uint32_t value) {
    unsigned i;
    for (i = 0; i < 4u; i++) p[i] = (uint8_t)(value >> (i * 8u));
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
    size_t index;
    unsigned bit;
    for (index = 0; index < size; ++index) {
        crc ^= (uint32_t)data[index];
        for (bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^
                  (UINT32_C(0xEDB88320) & (uint32_t)(0u - (crc & UINT32_C(1))));
    }
    return crc;
}

/* The envelope checksum, as src/state.c computes it. */
static void recompute_envelope_crc(uint8_t *buffer, size_t length) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    crc = crc32_update(crc, buffer, (size_t)CV_MACHINE_STATE_CRC_OFFSET);
    crc = crc32_update(crc, buffer + CV_MACHINE_STATE_HEADER_SIZE,
                       length - (size_t)CV_MACHINE_STATE_HEADER_SIZE);
    write_u32(buffer + CV_MACHINE_STATE_CRC_OFFSET, crc ^ UINT32_C(0xFFFFFFFF));
}

static void build_guest(uint8_t *bank) {
    bank[0] = 0x55;
    bank[1] = 0xAA;
    bank[2] = 0xC3; /* JP $8010 */
    bank[3] = 0x10;
    bank[4] = 0x80;
    bank[0x0A] = 0x10;
    bank[0x0B] = 0x80;
    memcpy(bank + 0x10, program, sizeof(program));
}

static cv_machine *create_machine(int megacart) {
    cv_machine_config config;
    cv_machine *machine = NULL;
    cv_status status;

    memset(&config, 0, sizeof(config));
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    require(cv_machine_create(&config, &machine) == CV_STATUS_OK, "create failed");
    status = megacart
        ? cv_machine_load_megacart(
              machine, (cv_byte_span){megacart_image, sizeof(megacart_image)})
        : cv_machine_load_flat_cartridge(
              machine, (cv_byte_span){flat_image, sizeof(flat_image)});
    require(status == CV_STATUS_OK, "guest load failed");
    return machine;
}

static void advance(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    require(cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK,
            "guest advance failed");
}

static uint8_t *save(const cv_machine *machine, size_t *length) {
    size_t size = 0;
    uint8_t *bytes;
    require(cv_machine_get_state_size(machine, &size) == CV_STATUS_OK,
            "state size failed");
    bytes = allocate(size);
    require(cv_machine_save_state(machine, bytes, size, length) == CV_STATUS_OK,
            "save failed");
    return bytes;
}

/* The offset of each length prefix, in order. */
static size_t find_fields(const uint8_t *buffer, size_t length, size_t *offsets) {
    size_t cursor = FIRST_FIELD;
    size_t count = 0;
    while (cursor < length) {
        require(count < MAX_FIELDS, "too many fields");
        offsets[count++] = cursor;
        cursor += 4u + (size_t)read_u32(buffer + cursor);
    }
    require(cursor == length, "fields do not end the state");
    return count;
}

static void check_base(const base_state *base) {
    require(cv_machine_load_state(base->machine, base->bytes, base->length) ==
                CV_STATUS_OK,
            "an unmutated base did not load");
}

static void check_pending(const base_state *base) {
    size_t offsets[MAX_FIELDS];
    require(find_fields(base->bytes, base->length, offsets) > CONTROL_PENDING_FIELD,
            "too few fields");
    require(read_u32(base->bytes + offsets[CONTROL_PENDING_FIELD]) == 1u &&
                base->bytes[offsets[CONTROL_PENDING_FIELD] + 4u] == 1u,
            "the guest left no pending VDP command");
}

/* Three bases for one machine: mid-field, later, and later in the old layout. */
static void build_bases(base_state *bases, int megacart) {
    cv_machine *machine = create_machine(megacart);
    cv_audio_block_info info;
    size_t length = 0;
    unsigned i;

    advance(machine, 12345u);
    bases[0].machine = machine;
    bases[0].bytes = save(machine, &bases[0].length);
    for (i = 0; i < 3u; i++) advance(machine, CV_NTSC_FIELD_TICKS);
    advance(machine, 1000u);
    require(cv_machine_copy_audio_block(machine, audio,
                                        CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &info) == CV_STATUS_OK,
            "no audio block");
    for (i = 0; i < info.sample_count && audio[i] == 0; i++) {}
    require(i < info.sample_count, "the guest is silent");
    bases[1].machine = machine;
    bases[1].bytes = save(machine, &bases[1].length);
    check_pending(&bases[0]);
    check_pending(&bases[1]);

    /* The legacy layout drops the trailing sample sum (4 + 4 bytes). */
    length = bases[1].length - 8u;
    bases[2].machine = machine;
    bases[2].length = length;
    bases[2].bytes = allocate(length);
    memcpy(bases[2].bytes, bases[1].bytes, length);
    write_u32(bases[2].bytes + 8, megacart ? 2u : 1u);
    write_u32(bases[2].bytes + 16,
              (uint32_t)(length - (size_t)CV_MACHINE_STATE_HEADER_SIZE));
    recompute_envelope_crc(bases[2].bytes, length);
    for (i = 0; i < 3u; i++) check_base(&bases[i]);
}

/* One draw per statement: C leaves the order of two calls in one unspecified,
   and a seed must give the same mutants on every compiler. */
static void flip_bit(uint8_t *buffer, size_t offset, size_t size) {
    const size_t at = offset + below(size);
    const unsigned bit = (unsigned)below(8u);
    buffer[at] ^= (uint8_t)(1u << bit);
}

/* Writes a mutant of base into out and returns its length. repaired says the
   checksum was recomputed over the change. */
static size_t mutate(const base_state *base, uint8_t *out, unsigned kind,
                     size_t *field, int *repaired) {
    size_t offsets[MAX_FIELDS];
    const size_t count = find_fields(base->bytes, base->length, offsets);
    size_t length = base->length;
    size_t offset, size, i, at;
    int random_fill;

    memcpy(out, base->bytes, length);
    *field = below(count);
    offset = offsets[*field] + 4u;
    size = (size_t)read_u32(base->bytes + offsets[*field]);
    switch (kind) {
    case 0:
    case 1:
        flip_bit(out, offset, size);
        break;
    case 2:
    case 3:
        at = offset + below(size);
        out[at] = (uint8_t)next_random();
        break;
    case 4:
    case 5:
        random_fill = kind == 4u;
        if (size > 8u) {
            at = offset + below(size);
            out[at] = random_fill ? (uint8_t)next_random() : 0xFF;
            break;
        }
        for (i = 0; i < size; i++)
            out[offset + i] = random_fill ? (uint8_t)next_random() : 0xFF;
        break;
    case 6: {
        const size_t pick = below(3u);
        write_u32(out + offsets[*field],
                  pick == 0 ? (uint32_t)size - 1u
                  : pick == 1 ? (uint32_t)size + 1u
                              : next_random());
        break;
    }
    case 7:
        flip_bit(out, 0, (size_t)CV_MACHINE_STATE_HEADER_SIZE);
        break;
    case 8:
        flip_bit(out, (size_t)CV_MACHINE_STATE_IDENTITY_OFFSET,
                 (size_t)CV_MACHINE_STATE_IDENTITY_SIZE);
        break;
    default:
        if (below(2u) != 0) {
            const size_t extra = 1u + below(MAX_EXTENSION);
            for (i = 0; i < extra; i++) out[length++] = (uint8_t)next_random();
        } else {
            /* The loader refuses every wrong length before it parses, so
               these test the length check alone. */
            length = below(2u) != 0 ? length - 1u - below(MAX_EXTENSION)
                                    : below(length);
        }
        if (below(2u) != 0 && length >= (size_t)CV_MACHINE_STATE_HEADER_SIZE)
            write_u32(out + 16,
                      (uint32_t)(length - (size_t)CV_MACHINE_STATE_HEADER_SIZE));
        break;
    }
    *repaired = below(8u) != 0 && length >= (size_t)CV_MACHINE_STATE_HEADER_SIZE;
    if (*repaired) recompute_envelope_crc(out, length);
    return length;
}

/* Every table value, with the checksum repaired, must be refused and leave the
   machine as it was. An accepted one is never run: it could hang the decoder. */
static void check_bad_values(const base_state *base, int megacart) {
    size_t offsets[MAX_FIELDS];
    const size_t count = find_fields(base->bytes, base->length, offsets);
    uint8_t *input = allocate(base->length);
    uint8_t *before, *after;
    size_t before_length = 0, after_length = 0, row;

    before = save(base->machine, &before_length);
    require(base->bytes[offsets[F_vdp_has_completed_field] + 4u] == 1u,
            "the base holds no completed field");
    for (row = 0; row < sizeof(bad_values) / sizeof(bad_values[0]); row++) {
        const bad_value *bad = &bad_values[row];
        unsigned field = bad->field;
        uint32_t value = bad->value;
        cv_status status;
        unsigned i;

        if (field == F_bank && !megacart) continue;
        if (field == F_sample_sum && !megacart) field = F_bank;
        if (value == DRAWN_BUFFER)
            value = base->bytes[offsets[F_vdp_draw_index] + 4u];
        require(field < count && bad->at + bad->width <=
                    (size_t)read_u32(base->bytes + offsets[field]),
                "a table entry is outside its field");
        memcpy(input, base->bytes, base->length);
        for (i = 0; i < bad->width; i++)
            input[offsets[field] + 4u + bad->at + i] =
                (uint8_t)(value >> (i * 8u));
        recompute_envelope_crc(input, base->length);
        status = cv_machine_load_state(base->machine, input, base->length);
        if (status != CV_STATUS_STATE_INVALID) {
            fprintf(stderr,
                    "FAIL: out-of-range row=%zu field=%u value=%" PRIu32
                    " status=%d\n",
                    row, field, value, (int)status);
            exit(1);
        }
    }
    after = save(base->machine, &after_length);
    require(after_length == before_length &&
                memcmp(after, before, after_length) == 0,
            "a refused table value changed the machine");
    free(after);
    free(before);
    free(input);
}

/* The documented behavior after one load. Returns 0 on a violation. */
static int check_load(const base_state *base, const uint8_t *input, size_t length,
                      int must_refuse, uint8_t **before, size_t *before_length,
                      cv_status *status) {
    cv_machine *machine = base->machine;
    cv_advance_result result;
    cv_video_frame_info video_info;
    cv_audio_block_info audio_info;
    cv_status advanced, copied_video, copied_audio;
    uint8_t *after;
    size_t after_length = 0;
    int same;

    *status = cv_machine_load_state(machine, input, length);
    if (*status == CV_STATUS_STATE_INVALID || *status == CV_STATUS_STATE_MISMATCH) {
        after = save(machine, &after_length);
        same = after_length == *before_length &&
               memcmp(after, *before, after_length) == 0;
        free(after);
        return same;
    }
    if (*status != CV_STATUS_OK || must_refuse) return 0;
    /* A huge stored sample index is refused at the next advance. */
    advanced = cv_machine_advance(machine, CV_NTSC_FIELD_TICKS, &result);
    if (advanced != CV_STATUS_OK && advanced != CV_STATUS_TIME_OVERFLOW) return 0;
    copied_video =
        cv_machine_copy_video_frame(machine, video, sizeof(video), &video_info);
    copied_audio = cv_machine_copy_audio_block(
        machine, audio, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE, &audio_info);
    /* One advanced field completes a frame and an audio block. */
    if (advanced == CV_STATUS_OK &&
        ((copied_video != CV_STATUS_OK &&
          copied_video != CV_STATUS_VIDEO_UNSUPPORTED) ||
         copied_audio != CV_STATUS_OK))
        return 0;
    after = save(machine, &after_length);
    same = cv_machine_load_state(machine, after, after_length) == CV_STATUS_OK;
    free(after);
    check_base(base);
    free(*before);
    *before = save(machine, before_length);
    return same;
}

static int plant_overread(const base_state *base) {
    uint8_t *shorter = allocate(base->length - 1u);
    memcpy(shorter, base->bytes, base->length - 1u);
    (void)cv_machine_load_state(base->machine, shorter, base->length);
    free(shorter);
    puts("fuzz_state: the planted overread was not detected");
    return 0;
}

int main(int argc, char **argv) {
    base_state bases[BASE_COUNT];
    uint8_t *before[2];
    size_t before_length[2];
    unsigned accepted = 0, accepted_fields = 0, refused = 0, iteration;

    build_guest(flat_image);
    build_guest(megacart_image + sizeof(megacart_image) - CV_MEGACART_BANK_SIZE_BYTES);
    build_bases(&bases[0], 0);
    build_bases(&bases[3], 1);
    if (argc == 2 && strcmp(argv[1], "--plant-overread") == 0)
        return plant_overread(&bases[0]);
    require(argc == 1, "usage: fuzz_state [--plant-overread]");

    check_bad_values(&bases[1], 0);
    check_bad_values(&bases[4], 1);
    before[0] = save(bases[0].machine, &before_length[0]);
    before[1] = save(bases[3].machine, &before_length[1]);
    for (iteration = 0; iteration < FUZZ_ITERATIONS; iteration++) {
        const unsigned index = iteration % BASE_COUNT;
        const base_state *base = &bases[index];
        const unsigned target = index / 3u;
        const unsigned kind = iteration % LENGTH_EVERY == LENGTH_EVERY - 1u
                                  ? LENGTH_KIND
                                  : (unsigned)below(LENGTH_KIND);
        uint8_t *mutant = allocate(base->length + MAX_EXTENSION);
        uint8_t *input;
        size_t field = 0;
        size_t length;
        cv_status status = CV_STATUS_OK;
        int repaired = 0, must_refuse;

        /* A draw can write the value already there; draw again. */
        do {
            length = mutate(base, mutant, kind, &field, &repaired);
        } while (length == base->length &&
                 memcmp(mutant, base->bytes, length) == 0);

        input = allocate(length);
        memcpy(input, mutant, length);
        free(mutant);
        /* A wrong length, a stale checksum, a changed length prefix (kind 6)
           or a changed identity (kind 8) can never load. */
        must_refuse = length != base->length || !repaired || kind == 6u ||
                      kind == 8u;
        if (!check_load(base, input, length, must_refuse, &before[target],
                        &before_length[target], &status)) {
            fprintf(stderr,
                    "FAIL: seed=0x%08" PRIX32 " iteration=%u base=%u kind=%u "
                    "field=%zu status=%d\n",
                    FUZZ_SEED, iteration, index, kind, field, (int)status);
            return 1;
        }
        free(input);
        if (status != CV_STATUS_OK) {
            refused++;
            continue;
        }
        accepted++;
        if (kind < 6u) accepted_fields++; /* kinds 0 to 5 change one field */
    }
    require(refused > 0, "no mutant was refused");
    /* Without the checksum repair no changed field would reach the parser. */
    require(accepted_fields >= MIN_ACCEPTED_FIELDS,
            "too few changed fields were accepted");
    printf("fuzz_state: seed=0x%08" PRIX32
           " iterations=%u accepted=%u changed_fields=%u refused=%u\n",
           FUZZ_SEED, FUZZ_ITERATIONS, accepted, accepted_fields, refused);

    for (iteration = 0; iteration < BASE_COUNT; iteration++) free(bases[iteration].bytes);
    free(before[0]);
    free(before[1]);
    cv_machine_destroy(bases[0].machine);
    cv_machine_destroy(bases[3].machine);
    return 0;
}

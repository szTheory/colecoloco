#include "internal.h"

#include <stdint.h>
#include <string.h>

/* Fixed-width little-endian encoding. There is no struct memcpy: every listed
   field is written and read by name. */

#define CV_STATE_CTYPE_u8 uint8_t
#define CV_STATE_CTYPE_u16 uint16_t
#define CV_STATE_CTYPE_u32 uint32_t
#define CV_STATE_CTYPE_u64 uint64_t
#define CV_STATE_CTYPE_b bool
#define CV_STATE_CTYPE_mode cv_vdp_mode
#define CV_STATE_CTYPE_samples int16_t

#define CV_STATE_WIDTH_u8 ((size_t)1)
#define CV_STATE_WIDTH_u16 ((size_t)2)
#define CV_STATE_WIDTH_u32 ((size_t)4)
#define CV_STATE_WIDTH_u64 ((size_t)8)
#define CV_STATE_WIDTH_b ((size_t)1)
#define CV_STATE_WIDTH_mode ((size_t)1)
#define CV_STATE_WIDTH_samples \
    ((size_t)sizeof(int16_t) * (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE)

#define CV_STATE_FIELD_SIZE(type, name, count) \
    (CV_STATE_WIDTH_##type * (size_t)(count))

uint64_t cv_state_fnv1a64(const uint8_t *data, size_t size) {
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t index;

    for (index = 0; index < size; ++index) {
        hash ^= (uint64_t)data[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

/* ------------------------------------------------------------------------- */
/* Little-endian primitives                                                  */
/* ------------------------------------------------------------------------- */

static void cv_state_put_u8(uint8_t **cursor, uint8_t value) {
    *(*cursor)++ = value;
}

static void cv_state_put_u16(uint8_t **cursor, uint16_t value) {
    (*cursor)[0] = (uint8_t)(value & UINT16_C(0x00FF));
    (*cursor)[1] = (uint8_t)((value >> 8) & UINT16_C(0x00FF));
    *cursor += 2;
}

static void cv_state_put_u32(uint8_t **cursor, uint32_t value) {
    (*cursor)[0] = (uint8_t)(value & UINT32_C(0x000000FF));
    (*cursor)[1] = (uint8_t)((value >> 8) & UINT32_C(0x000000FF));
    (*cursor)[2] = (uint8_t)((value >> 16) & UINT32_C(0x000000FF));
    (*cursor)[3] = (uint8_t)((value >> 24) & UINT32_C(0x000000FF));
    *cursor += 4;
}

static void cv_state_put_u64(uint8_t **cursor, uint64_t value) {
    unsigned int index;
    for (index = 0; index < 8; ++index) {
        (*cursor)[index] = (uint8_t)((value >> (index * 8u)) & UINT64_C(0xFF));
    }
    *cursor += 8;
}

static void cv_state_put_i16(uint8_t **cursor, int16_t value) {
    cv_state_put_u16(cursor, (uint16_t)value);
}

static void cv_state_put_b(uint8_t **cursor, bool value) {
    *(*cursor)++ = value ? UINT8_C(1) : UINT8_C(0);
}

static void cv_state_put_mode(uint8_t **cursor, cv_vdp_mode value) {
    *(*cursor)++ = (uint8_t)value;
}

static bool cv_state_get_u8(const uint8_t **cursor, const uint8_t *end, uint8_t *out) {
    if (*cursor >= end) return false;
    *out = *(*cursor)++;
    return true;
}

static bool cv_state_get_u16(const uint8_t **cursor, const uint8_t *end, uint16_t *out) {
    if ((size_t)(end - *cursor) < 2) return false;
    *out = (uint16_t)(((uint16_t)(*cursor)[0]) | ((uint16_t)((*cursor)[1]) << 8));
    *cursor += 2;
    return true;
}

static bool cv_state_get_u32(const uint8_t **cursor, const uint8_t *end, uint32_t *out) {
    if ((size_t)(end - *cursor) < 4) return false;
    *out = ((uint32_t)(*cursor)[0]) |
           ((uint32_t)((*cursor)[1]) << 8) |
           ((uint32_t)((*cursor)[2]) << 16) |
           ((uint32_t)((*cursor)[3]) << 24);
    *cursor += 4;
    return true;
}

static bool cv_state_get_u64(const uint8_t **cursor, const uint8_t *end, uint64_t *out) {
    uint64_t value = 0;
    unsigned int index;
    if ((size_t)(end - *cursor) < 8) return false;
    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)((*cursor)[index]) << (index * 8u);
    }
    *cursor += 8;
    *out = value;
    return true;
}

static bool cv_state_get_i16(const uint8_t **cursor, const uint8_t *end, int16_t *out) {
    uint16_t raw = 0;
    if (!cv_state_get_u16(cursor, end, &raw)) return false;
    *out = (int16_t)raw;
    return true;
}

static bool cv_state_get_b(const uint8_t **cursor, const uint8_t *end, bool *out) {
    uint8_t raw = 0;
    if (!cv_state_get_u8(cursor, end, &raw)) return false;
    if (raw > UINT8_C(1)) return false;
    *out = raw != 0;
    return true;
}

static bool cv_state_get_mode(const uint8_t **cursor, const uint8_t *end,
                              cv_vdp_mode *out) {
    uint8_t raw = 0;
    if (!cv_state_get_u8(cursor, end, &raw)) return false;
    if (raw > (uint8_t)CV_VDP_MODE_ILLEGAL) return false;
    *out = (cv_vdp_mode)raw;
    return true;
}

/* ------------------------------------------------------------------------- */
/* CRC-32/ISO-HDLC integrity                                                 */
/* ------------------------------------------------------------------------- */

static uint32_t cv_state_crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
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

static uint32_t cv_state_crc32_envelope(const uint8_t *buffer, size_t total) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    crc = cv_state_crc32_update(crc, buffer, (size_t)CV_MACHINE_STATE_CRC_OFFSET);
    crc = cv_state_crc32_update(crc, buffer + CV_MACHINE_STATE_HEADER_SIZE,
                                total - (size_t)CV_MACHINE_STATE_HEADER_SIZE);
    return crc ^ UINT32_C(0xFFFFFFFF);
}

/* ------------------------------------------------------------------------- */
/* Schemas                                                                   */
/* ------------------------------------------------------------------------- */

/* Load-only layouts written before PCM averaging: the current layout without
   the trailing partial sum. */
enum {
    CV_STATE_LEGACY_SCHEMA_FLAT = 1,
    CV_STATE_LEGACY_SCHEMA_MEGACART = 2
};

static uint32_t cv_state_read_schema(const uint8_t *buffer) {
    return ((uint32_t)buffer[8]) |
           ((uint32_t)buffer[9] << 8) |
           ((uint32_t)buffer[10] << 16) |
           ((uint32_t)buffer[11] << 24);
}

/* ------------------------------------------------------------------------- */
/* Measurement                                                               */
/* ------------------------------------------------------------------------- */

#define CV_STATE_MEASURE_ONE(type, name, count) \
    + (size_t)CV_MACHINE_STATE_FIELD_LENGTH_SIZE + CV_STATE_FIELD_SIZE(type, name, count)

/* Bytes the current schemas append to the legacy layout. */
static const size_t cv_state_sample_sum_size =
    0 CV_MACHINE_SAMPLE_SUM_FIELDS(CV_STATE_MEASURE_ONE);

static bool cv_state_is_megacart(const cv_machine *machine) {
    return machine->cartridge_kind == CV_CARTRIDGE_MEGACART;
}

static size_t cv_state_measure(const cv_machine *machine) {
    size_t total = (size_t)CV_MACHINE_STATE_HEADER_SIZE +
                   (size_t)CV_MACHINE_STATE_IDENTITY_SIZE;
    total += 0 CV_MACHINE_CPU_FIELDS(CV_STATE_MEASURE_ONE);
    total += (size_t)CV_MACHINE_STATE_FIELD_LENGTH_SIZE + (size_t)CV_RAM_SIZE_BYTES;
    total += 0 CV_MACHINE_BUS_FIELDS(CV_STATE_MEASURE_ONE);
    total += 0 CV_MACHINE_VDP_FIELDS(CV_STATE_MEASURE_ONE);
    total += 0 CV_MACHINE_PSG_FIELDS(CV_STATE_MEASURE_ONE);
    total += 0 CV_MACHINE_INPUT_FIELDS(CV_STATE_MEASURE_ONE);
    /* MegaCart schemas append the selected bank as one length-prefixed byte. */
    if (cv_state_is_megacart(machine)) {
        total += (size_t)CV_MACHINE_STATE_FIELD_LENGTH_SIZE + (size_t)1;
    }
    return total + cv_state_sample_sum_size;
}

/* ------------------------------------------------------------------------- */
/* Field writers                                                             */
/* ------------------------------------------------------------------------- */

static void cv_state_write_u8(uint8_t **cursor, const void *values, size_t count,
                              const cv_machine *machine) {
    const uint8_t *bytes = (const uint8_t *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_u8(cursor, bytes[index]);
}

static void cv_state_write_u16(uint8_t **cursor, const void *values, size_t count,
                               const cv_machine *machine) {
    const uint16_t *numbers = (const uint16_t *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_u16(cursor, numbers[index]);
}

static void cv_state_write_u32(uint8_t **cursor, const void *values, size_t count,
                               const cv_machine *machine) {
    const uint32_t *numbers = (const uint32_t *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_u32(cursor, numbers[index]);
}

static void cv_state_write_u64(uint8_t **cursor, const void *values, size_t count,
                               const cv_machine *machine) {
    const uint64_t *numbers = (const uint64_t *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_u64(cursor, numbers[index]);
}

static void cv_state_write_b(uint8_t **cursor, const void *values, size_t count,
                             const cv_machine *machine) {
    const bool *flags = (const bool *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_b(cursor, flags[index]);
}

static void cv_state_write_mode(uint8_t **cursor, const void *values, size_t count,
                                const cv_machine *machine) {
    const cv_vdp_mode *modes = (const cv_vdp_mode *)values;
    size_t index;
    (void)machine;
    for (index = 0; index < count; ++index) cv_state_put_mode(cursor, modes[index]);
}

/* The sample block is canonical: only the meaningful prefix is serialized and
   the unused fixed-width tail is zero. The width does not depend on the
   block_sample_count, so the envelope size is a pure schema function. */
static void cv_state_write_samples(uint8_t **cursor, const void *values, size_t count,
                                   const cv_machine *machine) {
    const int16_t *samples = (const int16_t *)values;
    uint32_t meaningful = machine->psg.block_sample_count;
    size_t index;
    (void)count;

    if (meaningful > (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE) {
        meaningful = (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE;
    }
    for (index = 0; index < (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE; ++index) {
        cv_state_put_i16(cursor, index < (size_t)meaningful ? samples[index] : INT16_C(0));
    }
}

#define CV_STATE_WRITE_ONE(type, name, count) \
    do { \
        cv_state_put_u32(cursor, (uint32_t)CV_STATE_FIELD_SIZE(type, name, count)); \
        cv_state_write_##type(cursor, (const void *)&base->name, (size_t)(count), machine); \
    } while (0);

static void cv_state_write_cpu(uint8_t **cursor, const z80_t *base,
                               const cv_machine *machine) {
    CV_MACHINE_CPU_FIELDS(CV_STATE_WRITE_ONE)
}

static void cv_state_write_bus(uint8_t **cursor, const cv_machine *base,
                               const cv_machine *machine) {
    CV_MACHINE_BUS_FIELDS(CV_STATE_WRITE_ONE)
}

static void cv_state_write_vdp(uint8_t **cursor, const cv_vdp_state *base,
                               const cv_machine *machine) {
    CV_MACHINE_VDP_FIELDS(CV_STATE_WRITE_ONE)
}

static void cv_state_write_psg(uint8_t **cursor, const cv_psg_state *base,
                               const cv_machine *machine) {
    CV_MACHINE_PSG_FIELDS(CV_STATE_WRITE_ONE)
}

static void cv_state_write_sample_sum(uint8_t **cursor, const cv_psg_state *base,
                                      const cv_machine *machine) {
    CV_MACHINE_SAMPLE_SUM_FIELDS(CV_STATE_WRITE_ONE)
}

static void cv_state_write_input(uint8_t **cursor, const cv_machine *base,
                                 const cv_machine *machine) {
    CV_MACHINE_INPUT_FIELDS(CV_STATE_WRITE_ONE)
}

#undef CV_STATE_WRITE_ONE

/* ------------------------------------------------------------------------- */
/* Field readers and block decoders                                          */
/* ------------------------------------------------------------------------- */

static bool cv_state_read_u8(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_u8(cursor, end, (uint8_t *)out);
}

static bool cv_state_read_u16(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_u16(cursor, end, (uint16_t *)out);
}

static bool cv_state_read_u32(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_u32(cursor, end, (uint32_t *)out);
}

static bool cv_state_read_u64(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_u64(cursor, end, (uint64_t *)out);
}

static bool cv_state_read_b(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_b(cursor, end, (bool *)out);
}

static bool cv_state_read_mode(const uint8_t **cursor, const uint8_t *end, void *out) {
    return cv_state_get_mode(cursor, end, (cv_vdp_mode *)out);
}

static bool cv_state_read_samples(const uint8_t **cursor, const uint8_t *end, void *out) {
    int16_t *samples = (int16_t *)out;
    size_t index;

    if ((size_t)(end - *cursor) < CV_STATE_WIDTH_samples) return false;
    for (index = 0; index < (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE; ++index) {
        if (!cv_state_get_i16(cursor, end, &samples[index])) return false;
    }
    return true;
}

/* Compact staging mirrors so validation never mutates the live machine and
   never allocates a whole cv_machine on the stack. */
typedef struct cv_state_bus_fields {
    uint64_t pins;
    bool non_psg_wait;
    bool m1_wait_issued;
    bool bus_cycle_active;
    bool write_serviced;
    bool read_serviced;
    uint8_t read_latch;
    uint64_t bus_signature;
} cv_state_bus_fields;

typedef struct cv_state_input_fields {
    cv_controller_state controller_ports[2];
    bool controller_keypad_selected;
} cv_state_input_fields;

#define CV_STATE_DECODE_ONE(type, name, count) \
    do { \
        uint32_t cv_declared = 0; \
        size_t cv_index; \
        if (!cv_state_get_u32(cursor, end, &cv_declared)) return false; \
        if (cv_declared != (uint32_t)CV_STATE_FIELD_SIZE(type, name, count)) return false; \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            if (!cv_state_read_##type(cursor, end, \
                    &((CV_STATE_CTYPE_##type *)&base->name)[cv_index])) return false; \
        } \
    } while (0);

static bool cv_state_decode_cpu(const uint8_t **cursor, const uint8_t *end, z80_t *base) {
    CV_MACHINE_CPU_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

static bool cv_state_decode_ram(const uint8_t **cursor, const uint8_t *end, uint8_t *ram) {
    uint32_t declared = 0;
    if (!cv_state_get_u32(cursor, end, &declared)) return false;
    if (declared != (uint32_t)CV_RAM_SIZE_BYTES) return false;
    if ((size_t)(end - *cursor) < (size_t)CV_RAM_SIZE_BYTES) return false;
    memcpy(ram, *cursor, (size_t)CV_RAM_SIZE_BYTES);
    *cursor += (size_t)CV_RAM_SIZE_BYTES;
    return true;
}

static bool cv_state_decode_bus(const uint8_t **cursor, const uint8_t *end,
                                cv_state_bus_fields *base) {
    CV_MACHINE_BUS_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

static bool cv_state_decode_vdp(const uint8_t **cursor, const uint8_t *end,
                                cv_vdp_state *base) {
    CV_MACHINE_VDP_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

static bool cv_state_decode_psg(const uint8_t **cursor, const uint8_t *end,
                                cv_psg_state *base) {
    CV_MACHINE_PSG_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

static bool cv_state_decode_sample_sum(const uint8_t **cursor, const uint8_t *end,
                                       cv_psg_state *base) {
    CV_MACHINE_SAMPLE_SUM_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

/* The unfinished interval holds sample_phase / 48000 ticks, each mixing to at
   most 16384 in magnitude. sample_phase is range-checked by the caller. */
static bool cv_state_validate_sample_sum(const cv_psg_state *psg) {
    const int32_t bound =
        (int32_t)(psg->sample_phase / (uint32_t)CV_AUDIO_SAMPLE_RATE_HZ) * INT32_C(16384);
    return psg->sample_sum >= -bound && psg->sample_sum <= bound;
}

static bool cv_state_decode_input(const uint8_t **cursor, const uint8_t *end,
                                  cv_state_input_fields *base) {
    CV_MACHINE_INPUT_FIELDS(CV_STATE_DECODE_ONE)
    return true;
}

#undef CV_STATE_DECODE_ONE

/* ------------------------------------------------------------------------- */
/* Semantic validation                                                       */
/* ------------------------------------------------------------------------- */

static bool cv_state_validate_cpu(const z80_t *cpu) {
    /* z80_tick() switches on step and ends in __builtin_unreachable(); the
       pinned decoder's reachable steps are exactly 0..CV_Z80_MAX_DECODER_STEP. */
    if (cpu->step > (uint16_t)CV_Z80_MAX_DECODER_STEP) return false;
    if (cpu->hlx_idx > UINT8_C(2)) return false;
    if (cpu->im > UINT8_C(2)) return false;
    return true;
}

/* Both buffers hold color indices that reach published frames, whose public
   contract is an index into the CV_PALETTE_ENTRY_COUNT palette. */
static bool cv_state_colors_are_valid(const uint8_t *colors, size_t count) {
    size_t index;
    for (index = 0; index < count; ++index) {
        if (colors[index] >= (uint8_t)CV_PALETTE_ENTRY_COUNT) return false;
    }
    return true;
}

static bool cv_state_validate_vdp(const cv_vdp_state *vdp) {
    if (!cv_state_colors_are_valid(&vdp->frames[0][0], sizeof(vdp->frames)) ||
        !cv_state_colors_are_valid(vdp->sprite_color, sizeof(vdp->sprite_color))) {
        return false;
    }
    if (vdp->draw_index > UINT8_C(1) || vdp->completed_index > UINT8_C(1)) return false;
    if (vdp->raster_line >= (uint16_t)CV_VDP_LINES_PER_FIELD) return false;
    if (vdp->raster_dot >= (uint16_t)CV_VDP_DOTS_PER_LINE) return false;
    if (vdp->address >= (uint16_t)CV_VDP_VRAM_SIZE) return false;
    if (vdp->mode_latched_line != UINT16_MAX &&
        vdp->mode_latched_line >= (uint16_t)CV_VDP_LINES_PER_FIELD) {
        return false;
    }
    if (vdp->sprite_line_number >= (uint16_t)CV_VDP_LINES_PER_FIELD) return false;
    if (vdp->has_completed_field && vdp->draw_index == vdp->completed_index) return false;
    return true;
}

static bool cv_state_validate_psg(const cv_psg_state *psg) {
    size_t index;

    for (index = 0; index < 3; ++index) {
        if (psg->tone_period[index] > UINT16_C(0x03FF)) return false;
        if (psg->tone_elapsed[index] > UINT16_C(1024)) return false;
        if (psg->tone_output[index] > UINT8_C(1)) return false;
    }
    for (index = 0; index < 4; ++index) {
        if (psg->attenuation[index] > UINT8_C(15)) return false;
    }
    if (psg->latched_register > UINT8_C(7)) return false;
    if (psg->noise_control > UINT8_C(7)) return false;
    if (psg->noise_lfsr > UINT16_C(0x7FFF)) return false;
    if (psg->noise_elapsed > UINT16_C(2048)) return false;
    if (psg->noise_output > UINT8_C(1)) return false;
    if (psg->divider_phase >= UINT8_C(16)) return false;
    if (psg->ready_busy_edges > UINT8_C(32)) return false;
    if (psg->sample_phase >= (uint32_t)CV_NTSC_CPU_CLOCK_HZ) return false;
    if (psg->block_sample_count > (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE) return false;
    for (index = (size_t)psg->block_sample_count;
         index < (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE; ++index) {
        if (psg->audio_samples[index] != INT16_C(0)) return false;
    }
    return true;
}

static bool cv_state_controller_is_valid(const cv_controller_state *state) {
    const uint8_t direction_mask = (uint8_t)(CV_DIRECTION_NORTH | CV_DIRECTION_EAST |
                                             CV_DIRECTION_SOUTH | CV_DIRECTION_WEST);
    const uint8_t fire_mask = (uint8_t)(CV_FIRE_LEFT | CV_FIRE_RIGHT | CV_FIRE_PURPLE | CV_FIRE_BLUE);
    const uint16_t key_mask = (uint16_t)(CV_KEYPAD_0 | CV_KEYPAD_1 | CV_KEYPAD_2 |
                                         CV_KEYPAD_3 | CV_KEYPAD_4 | CV_KEYPAD_5 |
                                         CV_KEYPAD_6 | CV_KEYPAD_7 | CV_KEYPAD_8 |
                                         CV_KEYPAD_9 | CV_KEYPAD_STAR | CV_KEYPAD_HASH);
    const uint16_t keys = state->keypad_keys;

    if ((state->directions & (uint8_t)~direction_mask) != 0) return false;
    if ((state->fire_buttons & (uint8_t)~fire_mask) != 0) return false;
    if ((keys & (uint16_t)~key_mask) != 0) return false;
    if ((state->directions & (CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH)) ==
        (CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH)) {
        return false;
    }
    if ((state->directions & (CV_DIRECTION_EAST | CV_DIRECTION_WEST)) ==
        (CV_DIRECTION_EAST | CV_DIRECTION_WEST)) {
        return false;
    }
    return keys == 0 || (keys & (uint16_t)(keys - 1u)) == 0;
}

static bool cv_state_validate_input(const cv_state_input_fields *input) {
    return cv_state_controller_is_valid(&input->controller_ports[0]) &&
           cv_state_controller_is_valid(&input->controller_ports[1]);
}

/* ------------------------------------------------------------------------- */
/* Buffer aliasing                                                           */
/* ------------------------------------------------------------------------- */

static bool cv_state_ranges_overlap(const void *first, size_t first_size,
                                    const void *second, size_t second_size) {
    const uintptr_t first_begin = (uintptr_t)first;
    const uintptr_t second_begin = (uintptr_t)second;
    uintptr_t first_end;
    uintptr_t second_end;

    if ((uintmax_t)first_size > (uintmax_t)(UINTPTR_MAX - first_begin) ||
        (uintmax_t)second_size > (uintmax_t)(UINTPTR_MAX - second_begin)) {
        return true;
    }
    first_end = first_begin + (uintptr_t)first_size;
    second_end = second_begin + (uintptr_t)second_size;
    return first_begin < second_end && second_begin < first_end;
}

static bool cv_state_buffer_aliases_machine(const cv_machine *machine,
                                            const void *buffer, size_t size) {
    if (cv_state_ranges_overlap(buffer, size, machine, sizeof(*machine))) return true;
    if (machine->cartridge != NULL && machine->cartridge_size != 0 &&
        cv_state_ranges_overlap(buffer, size, machine->cartridge,
                                (size_t)machine->cartridge_size)) {
        return true;
    }
    return false;
}

/* ------------------------------------------------------------------------- */
/* Validation and commit                                                     */
/* ------------------------------------------------------------------------- */

static cv_status cv_state_validate(cv_machine *machine, const uint8_t *buffer,
                                   size_t length) {
    const uint8_t *end;
    const uint8_t *cursor;
    const uint8_t *identity;
    uint32_t schema;
    uint32_t block_count;
    uint32_t payload_length;
    uint32_t flags;
    uint32_t stored_crc;
    uint32_t expected_schema;
    uint32_t legacy_schema;
    uint32_t other_schema;
    uint32_t other_legacy_schema;
    size_t required;
    bool legacy;
    uint32_t expected_blocks;
    z80_t cpu;
    uint8_t ram[CV_RAM_SIZE_BYTES];
    cv_state_bus_fields bus;
    cv_vdp_state *vdp = &machine->staging_vdp;
    cv_psg_state *psg = &machine->staging_psg;
    cv_state_input_fields input;

    if (length < (size_t)CV_MACHINE_STATE_HEADER_SIZE) return CV_STATUS_STATE_INVALID;
    expected_schema = (uint32_t)CV_MACHINE_STATE_SCHEMA_VERSION;
    legacy_schema = (uint32_t)CV_STATE_LEGACY_SCHEMA_FLAT;
    other_schema = (uint32_t)CV_STATE_SCHEMA_VERSION_MEGACART;
    other_legacy_schema = (uint32_t)CV_STATE_LEGACY_SCHEMA_MEGACART;
    expected_blocks = (uint32_t)CV_MACHINE_STATE_BLOCK_COUNT;
    if (cv_state_is_megacart(machine)) {
        expected_schema = (uint32_t)CV_STATE_SCHEMA_VERSION_MEGACART;
        legacy_schema = (uint32_t)CV_STATE_LEGACY_SCHEMA_MEGACART;
        other_schema = (uint32_t)CV_MACHINE_STATE_SCHEMA_VERSION;
        other_legacy_schema = (uint32_t)CV_STATE_LEGACY_SCHEMA_FLAT;
        expected_blocks += UINT32_C(1);
    }
    /* A state of the other cartridge kind has another length, so it is named a
       mismatch before the length check. The header is long enough to read. */
    schema = cv_state_read_schema(buffer);
    if (memcmp(buffer, CV_MACHINE_STATE_MAGIC, (size_t)CV_MACHINE_STATE_MAGIC_SIZE) == 0 &&
        (schema == other_schema || schema == other_legacy_schema)) {
        return CV_STATUS_STATE_MISMATCH;
    }
    /* Each accepted schema has exactly one length. */
    legacy = schema == legacy_schema;
    required = cv_state_measure(machine) - (legacy ? cv_state_sample_sum_size : (size_t)0);
    if (length != required) return CV_STATUS_STATE_INVALID;
    end = buffer + length;
    if (memcmp(buffer, CV_MACHINE_STATE_MAGIC, (size_t)CV_MACHINE_STATE_MAGIC_SIZE) != 0) {
        return CV_STATUS_STATE_INVALID;
    }

    if (!legacy && schema != expected_schema) {
        return CV_STATUS_STATE_MISMATCH;
    }
    block_count = ((uint32_t)buffer[12]) |
                  ((uint32_t)buffer[13] << 8) |
                  ((uint32_t)buffer[14] << 16) |
                  ((uint32_t)buffer[15] << 24);
    if (block_count != expected_blocks) {
        return CV_STATUS_STATE_INVALID;
    }
    payload_length = ((uint32_t)buffer[16]) |
                     ((uint32_t)buffer[17] << 8) |
                     ((uint32_t)buffer[18] << 16) |
                     ((uint32_t)buffer[19] << 24);
    if (payload_length != (uint32_t)(length - (size_t)CV_MACHINE_STATE_HEADER_SIZE)) {
        return CV_STATUS_STATE_INVALID;
    }
    flags = ((uint32_t)buffer[20]) |
            ((uint32_t)buffer[21] << 8) |
            ((uint32_t)buffer[22] << 16) |
            ((uint32_t)buffer[23] << 24);
    if (flags != UINT32_C(0)) return CV_STATUS_STATE_INVALID;

    identity = buffer + CV_MACHINE_STATE_IDENTITY_OFFSET;
    {
        uint32_t profile = ((uint32_t)identity[0]) |
                           ((uint32_t)identity[1] << 8) |
                           ((uint32_t)identity[2] << 16) |
                           ((uint32_t)identity[3] << 24);
        uint32_t boot_route = ((uint32_t)identity[4]) |
                              ((uint32_t)identity[5] << 8) |
                              ((uint32_t)identity[6] << 16) |
                              ((uint32_t)identity[7] << 24);
        uint32_t cartridge_kind = ((uint32_t)identity[8]) |
                                  ((uint32_t)identity[9] << 8) |
                                  ((uint32_t)identity[10] << 16) |
                                  ((uint32_t)identity[11] << 24);
        uint32_t cartridge_size = ((uint32_t)identity[12]) |
                                  ((uint32_t)identity[13] << 8) |
                                  ((uint32_t)identity[14] << 16) |
                                  ((uint32_t)identity[15] << 24);
        uint64_t firmware_digest = 0;
        uint64_t cartridge_digest = 0;
        unsigned int index;

        for (index = 0; index < 8; ++index) {
            firmware_digest |= (uint64_t)identity[16 + index] << (index * 8u);
            cartridge_digest |= (uint64_t)identity[24 + index] << (index * 8u);
        }
        if (profile != (uint32_t)machine->profile ||
            boot_route != (uint32_t)machine->boot_route ||
            cartridge_kind != (uint32_t)machine->cartridge_kind ||
            cartridge_size != machine->cartridge_size ||
            firmware_digest != machine->firmware_digest ||
            cartridge_digest != machine->cartridge_digest) {
            return CV_STATUS_STATE_MISMATCH;
        }
    }

    stored_crc = ((uint32_t)buffer[CV_MACHINE_STATE_CRC_OFFSET]) |
                 ((uint32_t)buffer[CV_MACHINE_STATE_CRC_OFFSET + 1] << 8) |
                 ((uint32_t)buffer[CV_MACHINE_STATE_CRC_OFFSET + 2] << 16) |
                 ((uint32_t)buffer[CV_MACHINE_STATE_CRC_OFFSET + 3] << 24);
    if (stored_crc != cv_state_crc32_envelope(buffer, length)) {
        return CV_STATUS_STATE_INVALID;
    }

    cursor = buffer + CV_MACHINE_STATE_HEADER_SIZE + CV_MACHINE_STATE_IDENTITY_SIZE;

    memset(&cpu, 0, sizeof(cpu));
    if (!cv_state_decode_cpu(&cursor, end, &cpu) || !cv_state_validate_cpu(&cpu)) {
        return CV_STATUS_STATE_INVALID;
    }
    if (!cv_state_decode_ram(&cursor, end, ram)) return CV_STATUS_STATE_INVALID;
    memset(&bus, 0, sizeof(bus));
    if (!cv_state_decode_bus(&cursor, end, &bus)) return CV_STATUS_STATE_INVALID;
    memset(vdp, 0, sizeof(*vdp));
    if (!cv_state_decode_vdp(&cursor, end, vdp) || !cv_state_validate_vdp(vdp)) {
        return CV_STATUS_STATE_INVALID;
    }
    memset(psg, 0, sizeof(*psg));
    if (!cv_state_decode_psg(&cursor, end, psg) || !cv_state_validate_psg(psg)) {
        return CV_STATUS_STATE_INVALID;
    }
    memset(&input, 0, sizeof(input));
    if (!cv_state_decode_input(&cursor, end, &input) || !cv_state_validate_input(&input)) {
        return CV_STATUS_STATE_INVALID;
    }
    if (cv_state_is_megacart(machine)) {
        const uint32_t banks = machine->cartridge_size / (uint32_t)CV_MEGACART_BANK_SIZE_BYTES;
        uint32_t declared = 0;
        uint8_t bank = 0;
        if (!cv_state_get_u32(&cursor, end, &declared) || declared != UINT32_C(1) ||
            !cv_state_get_u8(&cursor, end, &bank) || (uint32_t)bank >= banks) {
            return CV_STATUS_STATE_INVALID;
        }
    }
    if (!legacy && (!cv_state_decode_sample_sum(&cursor, end, psg) ||
                    !cv_state_validate_sample_sum(psg))) {
        return CV_STATUS_STATE_INVALID;
    }
    if (cursor != end) return CV_STATUS_STATE_INVALID;
    return CV_STATUS_OK;
}

/* length is the one cv_state_validate accepted. */
static void cv_state_commit(cv_machine *machine, const uint8_t *buffer, size_t length) {
    const uint8_t *end = buffer + length;
    const bool legacy =
        cv_state_read_schema(buffer) != (cv_state_is_megacart(machine)
                                             ? (uint32_t)CV_STATE_SCHEMA_VERSION_MEGACART
                                             : (uint32_t)CV_MACHINE_STATE_SCHEMA_VERSION);
    const uint8_t *cursor =
        buffer + CV_MACHINE_STATE_HEADER_SIZE + CV_MACHINE_STATE_IDENTITY_SIZE;
    z80_t cpu;
    uint8_t ram[CV_RAM_SIZE_BYTES];
    cv_state_bus_fields bus;
    cv_vdp_state *vdp = &machine->staging_vdp;
    cv_psg_state *psg = &machine->staging_psg;
    cv_state_input_fields input;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    cv_vdp_work saved_work;
#endif
    uint64_t guest_ticks = 0;
    uint8_t cartridge_bank = 0;
    size_t index;

    for (index = 0; index < 8; ++index) {
        guest_ticks |= (uint64_t)buffer[24 + index] << (index * 8u);
    }

    memset(&cpu, 0, sizeof(cpu));
    (void)cv_state_decode_cpu(&cursor, end, &cpu);
    (void)cv_state_decode_ram(&cursor, end, ram);
    memset(&bus, 0, sizeof(bus));
    (void)cv_state_decode_bus(&cursor, end, &bus);
    memset(vdp, 0, sizeof(*vdp));
    (void)cv_state_decode_vdp(&cursor, end, vdp);
    /* cv_state_validate has already rejected addresses outside the 14-bit VRAM
       domain. Reconcile only valid pending commands, including legacy saves,
       which acquire the first control byte without masking malformed state. */
    if (vdp->control_pending) {
        vdp->address = (uint16_t)((vdp->address & UINT16_C(0x3F00)) |
                                  vdp->control_latch);
    }
    memset(psg, 0, sizeof(*psg));
    (void)cv_state_decode_psg(&cursor, end, psg);
    memset(&input, 0, sizeof(input));
    (void)cv_state_decode_input(&cursor, end, &input);
    if (cv_state_is_megacart(machine)) {
        uint32_t declared = 0;
        (void)cv_state_get_u32(&cursor, end, &declared);
        (void)cv_state_get_u8(&cursor, end, &cartridge_bank);
    }
    if (!legacy) (void)cv_state_decode_sample_sum(&cursor, end, psg);

    machine->cpu = cpu;
    memcpy(machine->ram, ram, (size_t)CV_RAM_SIZE_BYTES);
    machine->pins = bus.pins;
    machine->non_psg_wait = bus.non_psg_wait;
    machine->m1_wait_issued = bus.m1_wait_issued;
    machine->bus_cycle_active = bus.bus_cycle_active;
    machine->write_serviced = bus.write_serviced;
    machine->read_serviced = bus.read_serviced;
    machine->read_latch = bus.read_latch;
    machine->bus_signature = bus.bus_signature;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    saved_work = machine->vdp.work;
    machine->vdp = *vdp;
    machine->vdp.work = saved_work;
#else
    machine->vdp = *vdp;
#endif
    for (index = (size_t)psg->block_sample_count;
         index < (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE; ++index) {
        psg->audio_samples[index] = INT16_C(0);
    }
    machine->psg = *psg;
    if (legacy) {
        /* A legacy state holds no partial sum. Assume the output has been what
           it is now for the whole unfinished interval; only an output change
           inside it can make the first sample differ. */
        machine->psg.sample_sum =
            (int32_t)(machine->psg.sample_phase / (uint32_t)CV_AUDIO_SAMPLE_RATE_HZ) *
            cv_psg_mix(machine);
    }
    machine->controller_ports[0] = input.controller_ports[0];
    machine->controller_ports[1] = input.controller_ports[1];
    machine->controller_keypad_selected = input.controller_keypad_selected;
    machine->guest_ticks = guest_ticks;
    machine->cartridge_bank = cartridge_bank;

    /* No stale pre-save output or diagnostic attribution survives a load. */
    machine->vdp.has_completed_field = false;
    machine->vdp.field_refused = false;
    machine->vdp.field_refused_mode = CV_VDP_MODE_GRAPHICS_I;
    machine->vdp.field_refused_reason = CV_VIDEO_REFUSAL_NONE;
    machine->psg.block_available = false;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                */
/* ------------------------------------------------------------------------- */

cv_status cv_machine_get_state_size(const cv_machine *machine, size_t *out_size) {
    if (machine == NULL || out_size == NULL) return CV_STATUS_INVALID_ARGUMENT;
    *out_size = cv_state_measure(machine);
    return CV_STATUS_OK;
}

cv_status cv_machine_save_state(const cv_machine *machine, uint8_t *buffer,
                                size_t capacity, size_t *out_len) {
    size_t required;
    uint8_t *cursor;
    uint8_t *crc_slot;
    uint32_t crc;

    if (machine == NULL || buffer == NULL || out_len == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    required = cv_state_measure(machine);
    if (cv_state_buffer_aliases_machine(machine, buffer, required)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (capacity < required) return CV_STATUS_BUFFER_TOO_SMALL;

    cursor = buffer;
    memcpy(cursor, CV_MACHINE_STATE_MAGIC, (size_t)CV_MACHINE_STATE_MAGIC_SIZE);
    cursor += CV_MACHINE_STATE_MAGIC_SIZE;
    cv_state_put_u32(&cursor, cv_state_is_megacart(machine)
                                  ? (uint32_t)CV_STATE_SCHEMA_VERSION_MEGACART
                                  : (uint32_t)CV_MACHINE_STATE_SCHEMA_VERSION);
    cv_state_put_u32(&cursor, (uint32_t)CV_MACHINE_STATE_BLOCK_COUNT +
                                  (cv_state_is_megacart(machine) ? UINT32_C(1) : UINT32_C(0)));
    cv_state_put_u32(&cursor,
                     (uint32_t)(required - (size_t)CV_MACHINE_STATE_HEADER_SIZE));
    cv_state_put_u32(&cursor, UINT32_C(0));
    cv_state_put_u64(&cursor, machine->guest_ticks);
    crc_slot = cursor;
    cv_state_put_u32(&cursor, UINT32_C(0));

    cv_state_put_u32(&cursor, (uint32_t)machine->profile);
    cv_state_put_u32(&cursor, (uint32_t)machine->boot_route);
    cv_state_put_u32(&cursor, (uint32_t)machine->cartridge_kind);
    cv_state_put_u32(&cursor, machine->cartridge_size);
    cv_state_put_u64(&cursor, machine->firmware_digest);
    cv_state_put_u64(&cursor, machine->cartridge_digest);

    cv_state_write_cpu(&cursor, &machine->cpu, machine);
    cv_state_put_u32(&cursor, (uint32_t)CV_RAM_SIZE_BYTES);
    memcpy(cursor, machine->ram, (size_t)CV_RAM_SIZE_BYTES);
    cursor += CV_RAM_SIZE_BYTES;
    cv_state_write_bus(&cursor, machine, machine);
    cv_state_write_vdp(&cursor, &machine->vdp, machine);
    cv_state_write_psg(&cursor, &machine->psg, machine);
    cv_state_write_input(&cursor, machine, machine);
    if (cv_state_is_megacart(machine)) {
        cv_state_put_u32(&cursor, UINT32_C(1));
        cv_state_put_u8(&cursor, machine->cartridge_bank);
    }
    cv_state_write_sample_sum(&cursor, &machine->psg, machine);

    crc = cv_state_crc32_envelope(buffer, required);
    crc_slot[0] = (uint8_t)(crc & UINT32_C(0x000000FF));
    crc_slot[1] = (uint8_t)((crc >> 8) & UINT32_C(0x000000FF));
    crc_slot[2] = (uint8_t)((crc >> 16) & UINT32_C(0x000000FF));
    crc_slot[3] = (uint8_t)((crc >> 24) & UINT32_C(0x000000FF));

    *out_len = required;
    return CV_STATUS_OK;
}

cv_status cv_machine_load_state(cv_machine *machine, const uint8_t *buffer,
                                size_t length) {
    cv_status status;

    if (machine == NULL || buffer == NULL) return CV_STATUS_INVALID_ARGUMENT;
    if (cv_state_buffer_aliases_machine(machine, buffer, length)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    status = cv_state_validate(machine, buffer, length);
    if (status != CV_STATUS_OK) return status;
    cv_state_commit(machine, buffer, length);
    return CV_STATUS_OK;
}

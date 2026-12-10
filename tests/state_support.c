#include "state_support.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    CV_STATE_HEADER_SIZE = CV_VDP_STATE_MAGIC_SIZE + 4 + 4 + 4 + 8,
    CV_STATE_LENGTH_SIZE = 4
};

#define CV_STATE_WIDTH_u8 1
#define CV_STATE_WIDTH_u16 2
#define CV_STATE_WIDTH_u64 8
#define CV_STATE_WIDTH_b 1
#define CV_STATE_WIDTH_mode 1

#define CV_STATE_CTYPE_u8 uint8_t
#define CV_STATE_CTYPE_u16 uint16_t
#define CV_STATE_CTYPE_u64 uint64_t
#define CV_STATE_CTYPE_b bool
#define CV_STATE_CTYPE_mode cv_vdp_mode

#define CV_STATE_FIELD_SIZE(type, name, count) \
    ((size_t)CV_STATE_WIDTH_##type * (size_t)(count))

#define CV_STATE_COUNT_ONE(type, name, count) + 1
enum { CV_STATE_FIELD_COUNT = 0 CV_VDP_STATE_FIELDS(CV_STATE_COUNT_ONE) };
#undef CV_STATE_COUNT_ONE

#define CV_STATE_PAYLOAD_ONE(type, name, count) \
    + (CV_STATE_LENGTH_SIZE + CV_STATE_FIELD_SIZE(type, name, count))
enum { CV_STATE_PAYLOAD_SIZE = 0 CV_VDP_STATE_FIELDS(CV_STATE_PAYLOAD_ONE) };
#undef CV_STATE_PAYLOAD_ONE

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
    if (end - *cursor < 2) return false;
    *out = (uint16_t)(((uint16_t)(*cursor)[0]) |
                      ((uint16_t)((*cursor)[1]) << 8));
    *cursor += 2;
    return true;
}

static bool cv_state_get_u32(const uint8_t **cursor, const uint8_t *end, uint32_t *out) {
    if (end - *cursor < 4) return false;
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
    if (end - *cursor < 8) return false;
    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)((*cursor)[index]) << (index * 8u);
    }
    *cursor += 8;
    *out = value;
    return true;
}

static bool cv_state_get_b(const uint8_t **cursor, const uint8_t *end, bool *out) {
    uint8_t raw = 0;
    if (!cv_state_get_u8(cursor, end, &raw)) return false;
    if (raw > UINT8_C(1)) return false;
    *out = raw != 0;
    return true;
}

static bool cv_state_get_mode(const uint8_t **cursor, const uint8_t *end, cv_vdp_mode *out) {
    uint8_t raw = 0;
    if (!cv_state_get_u8(cursor, end, &raw)) return false;
    if (raw > (uint8_t)CV_VDP_MODE_ILLEGAL) return false;
    *out = (cv_vdp_mode)raw;
    return true;
}

size_t cv_state_required_size(void) {
    return (size_t)CV_STATE_HEADER_SIZE + (size_t)CV_STATE_PAYLOAD_SIZE;
}

cv_status cv_state_export(const cv_machine *machine, uint8_t *buffer,
                          size_t capacity, size_t *out_len) {
    const cv_vdp_state *state;
    uint8_t *cursor;
    size_t required;

    if (machine == NULL || buffer == NULL || out_len == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    required = cv_state_required_size();
    if (capacity < required) {
        return CV_STATUS_BUFFER_TOO_SMALL;
    }

    state = &machine->vdp;
    cursor = buffer;
    memcpy(cursor, CV_VDP_STATE_MAGIC, CV_VDP_STATE_MAGIC_SIZE);
    cursor += CV_VDP_STATE_MAGIC_SIZE;
    cv_state_put_u32(&cursor, (uint32_t)CV_VDP_STATE_SCHEMA_VERSION);
    cv_state_put_u32(&cursor, (uint32_t)CV_STATE_FIELD_COUNT);
    cv_state_put_u32(&cursor, (uint32_t)CV_STATE_PAYLOAD_SIZE);
    cv_state_put_u64(&cursor, machine->guest_ticks);

#define CV_STATE_EXPORT_ONE(type, name, count) \
    do { \
        size_t cv_index; \
        cv_state_put_u32(&cursor, (uint32_t)CV_STATE_FIELD_SIZE(type, name, count)); \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            cv_state_put_##type(&cursor, \
                ((CV_STATE_CTYPE_##type *)&state->name)[cv_index]); \
        } \
    } while (0);
    CV_VDP_STATE_FIELDS(CV_STATE_EXPORT_ONE)
#undef CV_STATE_EXPORT_ONE

    *out_len = (size_t)(cursor - buffer);
    return CV_STATUS_OK;
}

static bool cv_state_parse(const uint8_t *buffer, size_t length,
                           cv_vdp_state *state, uint64_t *out_ticks) {
    const uint8_t *cursor = buffer;
    const uint8_t *end;
    uint32_t version = 0;
    uint32_t field_count = 0;
    uint32_t payload_size = 0;
    uint64_t ticks = 0;

    if (length < (size_t)CV_STATE_HEADER_SIZE) return false;
    end = buffer + length;
    if (memcmp(cursor, CV_VDP_STATE_MAGIC, CV_VDP_STATE_MAGIC_SIZE) != 0) return false;
    cursor += CV_VDP_STATE_MAGIC_SIZE;
    if (!cv_state_get_u32(&cursor, end, &version) ||
        !cv_state_get_u32(&cursor, end, &field_count) ||
        !cv_state_get_u32(&cursor, end, &payload_size) ||
        !cv_state_get_u64(&cursor, end, &ticks)) {
        return false;
    }
    if (version != (uint32_t)CV_VDP_STATE_SCHEMA_VERSION) return false;
    if (field_count != (uint32_t)CV_STATE_FIELD_COUNT) return false;
    if (payload_size != (uint32_t)CV_STATE_PAYLOAD_SIZE) return false;
    if (length != (size_t)CV_STATE_HEADER_SIZE + (size_t)payload_size) return false;

    memset(state, 0, sizeof(*state));
#define CV_STATE_IMPORT_ONE(type, name, count) \
    do { \
        uint32_t declared = 0; \
        size_t cv_index; \
        if (!cv_state_get_u32(&cursor, end, &declared)) return false; \
        if (declared != (uint32_t)CV_STATE_FIELD_SIZE(type, name, count)) return false; \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            if (!cv_state_get_##type(&cursor, end, \
                &((CV_STATE_CTYPE_##type *)&state->name)[cv_index])) return false; \
        } \
    } while (0);
    CV_VDP_STATE_FIELDS(CV_STATE_IMPORT_ONE)
#undef CV_STATE_IMPORT_ONE

    if (cursor != end) return false;
    if (state->draw_index > UINT8_C(1) || state->completed_index > UINT8_C(1)) return false;
    if (state->mode_latched > CV_VDP_MODE_ILLEGAL) return false;
    /* Reject semantically impossible values before commit: imported state is
       bounded untrusted input, and an out-of-range raster/address would make the
       deterministic timing or the double-buffer invariant incoherent. */
    if (state->raster_line >= CV_VDP_LINES_PER_FIELD) return false;
    if (state->raster_dot >= CV_VDP_DOTS_PER_LINE) return false;
    if (state->address >= CV_VDP_VRAM_SIZE) return false;
    if (state->mode_latched_line != UINT16_MAX &&
        state->mode_latched_line >= CV_VDP_LINES_PER_FIELD) {
        return false;
    }
    if (state->sprite_line_number >= CV_VDP_LINES_PER_FIELD) return false;
    /* The draw and published buffers must differ while a field is available;
       otherwise the next render overwrites the frame copy publishes. */
    if (state->has_completed_field && state->draw_index == state->completed_index) {
        return false;
    }
    *out_ticks = ticks;
    return true;
}

cv_status cv_state_import(cv_machine *machine, const uint8_t *buffer, size_t length) {
    cv_vdp_state *temporary;
    uint64_t ticks = 0;

    if (machine == NULL || buffer == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    temporary = (cv_vdp_state *)calloc(1, sizeof(*temporary));
    if (temporary == NULL) {
        return CV_STATUS_NO_MEMORY;
    }
    if (!cv_state_parse(buffer, length, temporary, &ticks)) {
        free(temporary);
        return CV_STATUS_CONTENT_INVALID;
    }
    machine->vdp = *temporary;
    machine->guest_ticks = ticks;
    free(temporary);
    return CV_STATUS_OK;
}

static bool cv_state_equal_u8(const void *left, const void *right, size_t count) {
    return memcmp(left, right, count) == 0;
}

static bool cv_state_equal_u16(const void *left, const void *right, size_t count) {
    const uint16_t *a = (const uint16_t *)left;
    const uint16_t *b = (const uint16_t *)right;
    size_t index;
    for (index = 0; index < count; ++index) {
        if (a[index] != b[index]) return false;
    }
    return true;
}

static bool cv_state_equal_u64(const void *left, const void *right, size_t count) {
    const uint64_t *a = (const uint64_t *)left;
    const uint64_t *b = (const uint64_t *)right;
    size_t index;
    for (index = 0; index < count; ++index) {
        if (a[index] != b[index]) return false;
    }
    return true;
}

static bool cv_state_equal_b(const void *left, const void *right, size_t count) {
    const bool *a = (const bool *)left;
    const bool *b = (const bool *)right;
    size_t index;
    for (index = 0; index < count; ++index) {
        if (a[index] != b[index]) return false;
    }
    return true;
}

static bool cv_state_equal_mode(const void *left, const void *right, size_t count) {
    const cv_vdp_mode *a = (const cv_vdp_mode *)left;
    const cv_vdp_mode *b = (const cv_vdp_mode *)right;
    size_t index;
    for (index = 0; index < count; ++index) {
        if (a[index] != b[index]) return false;
    }
    return true;
}

int cv_state_compare(const cv_machine *left, const cv_machine *right) {
    if (left == NULL || right == NULL) return 0;
#define CV_STATE_COMPARE_ONE(type, name, count) \
    if (!cv_state_equal_##type((const CV_STATE_CTYPE_##type *)&left->vdp.name, \
                              (const CV_STATE_CTYPE_##type *)&right->vdp.name, \
                              (size_t)(count))) { \
        return 0; \
    }
    CV_VDP_STATE_FIELDS(CV_STATE_COMPARE_ONE)
#undef CV_STATE_COMPARE_ONE
    return 1;
}

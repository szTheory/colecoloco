#include "internal.h"
#include "state_support.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "state contract failure: %s\n", (message)); \
            result = 0; \
            goto cleanup; \
        } \
    } while (0)

enum {
    CV_STATE_TEST_HEADER_SIZE = CV_VDP_STATE_MAGIC_SIZE + 4 + 4 + 4 + 8
};

#define CV_STATE_TEST_CTYPE_u8 uint8_t
#define CV_STATE_TEST_CTYPE_u16 uint16_t
#define CV_STATE_TEST_CTYPE_u64 uint64_t
#define CV_STATE_TEST_CTYPE_b bool
#define CV_STATE_TEST_CTYPE_mode cv_vdp_mode

enum {
#define CV_STATE_TEST_INDEX_ONE(type, name, count) CV_STATE_TEST_INDEX_##name,
    CV_VDP_STATE_FIELDS(CV_STATE_TEST_INDEX_ONE)
#undef CV_STATE_TEST_INDEX_ONE
    CV_STATE_TEST_FIELD_COUNT
};

static int make_machine(cv_machine **out) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    *out = NULL;
    return cv_machine_create(&config, out) == CV_STATUS_OK && *out != NULL;
}

static uint32_t read_u32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0]) |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static void write_u32(uint8_t *bytes, uint32_t value) {
    bytes[0] = (uint8_t)(value & UINT32_C(0x000000FF));
    bytes[1] = (uint8_t)((value >> 8) & UINT32_C(0x000000FF));
    bytes[2] = (uint8_t)((value >> 16) & UINT32_C(0x000000FF));
    bytes[3] = (uint8_t)((value >> 24) & UINT32_C(0x000000FF));
}

static void write_u16(uint8_t *bytes, uint16_t value) {
    bytes[0] = (uint8_t)(value & UINT16_C(0x00FF));
    bytes[1] = (uint8_t)((value >> 8) & UINT16_C(0x00FF));
}

static size_t encoded_field_length_offset(const uint8_t *buffer, size_t field_index) {
    size_t cursor = CV_STATE_TEST_HEADER_SIZE;
    size_t index;
    for (index = 0; index < field_index; ++index) {
        cursor += 4 + (size_t)read_u32(buffer + cursor);
    }
    return cursor;
}

static size_t encoded_field_value_offset(const uint8_t *buffer, size_t field_index) {
    return encoded_field_length_offset(buffer, field_index) + 4;
}

static size_t encoded_field_length(const uint8_t *buffer, size_t field_index) {
    return (size_t)read_u32(buffer + encoded_field_length_offset(buffer, field_index));
}

static int export_machine(const cv_machine *machine, uint8_t **out_buffer,
                          size_t *out_length) {
    size_t required = cv_state_required_size();
    uint8_t *buffer = (uint8_t *)malloc(required);
    size_t written = 0;

    if (buffer == NULL) return 0;
    if (cv_state_export(machine, buffer, required, &written) != CV_STATUS_OK ||
        written != required) {
        free(buffer);
        return 0;
    }
    *out_buffer = buffer;
    *out_length = written;
    return 1;
}

static int round_trip(cv_machine *source, cv_machine *destination) {
    uint8_t *buffer = NULL;
    size_t length = 0;
    int ok = export_machine(source, &buffer, &length) &&
             cv_state_import(destination, buffer, length) == CV_STATUS_OK &&
             cv_state_compare(source, destination) &&
             destination->guest_ticks == source->guest_ticks;
    free(buffer);
    return ok;
}

static uint8_t sentinel_u8(size_t field, size_t element) {
    if (field == CV_STATE_TEST_INDEX_draw_index) return UINT8_C(1);
    if (field == CV_STATE_TEST_INDEX_completed_index) return UINT8_C(0);
    return (uint8_t)((field * 37u + element * 11u + UINT8_C(0x5A)) & UINT8_C(0xFF));
}

static uint16_t sentinel_u16(size_t field, size_t element) {
    /* Keep every u16 sentinel inside the importer's semantic range so the
       sentinel-filled state remains a valid round-trip fixture. */
    switch (field) {
    case CV_STATE_TEST_INDEX_address:
        return (uint16_t)((UINT16_C(0x1234) + field * UINT16_C(0x0101) +
                           element * UINT16_C(0x0011)) & UINT16_C(0x3FFF));
    case CV_STATE_TEST_INDEX_raster_dot:
        return (uint16_t)((UINT16_C(0x00A5) + field * UINT16_C(0x0007) + element) %
                          CV_VDP_DOTS_PER_LINE);
    case CV_STATE_TEST_INDEX_raster_line:
    case CV_STATE_TEST_INDEX_mode_latched_line:
    case CV_STATE_TEST_INDEX_sprite_line_number:
        return (uint16_t)((UINT16_C(0x0042) + field * UINT16_C(0x0007) + element) %
                          CV_VDP_LINES_PER_FIELD);
    default:
        return (uint16_t)(UINT16_C(0x1000) + field * UINT16_C(0x0101) +
                          element * UINT16_C(0x0011));
    }
}

static uint64_t sentinel_u64(size_t field, size_t element) {
    return UINT64_C(0x0102030405060708) +
           (uint64_t)field * UINT64_C(0x1111111111111111) + (uint64_t)element;
}

static bool sentinel_b(size_t field, size_t element) {
    (void)element;
    /* No completed field in the sentinel state: the draw/completed buffers may
       coincide only while there is nothing to publish. */
    if (field == CV_STATE_TEST_INDEX_has_completed_field) return false;
    return true;
}

static cv_vdp_mode sentinel_mode(size_t field, size_t element) {
    (void)element;
    return (cv_vdp_mode)(field % (CV_VDP_MODE_ILLEGAL + 1));
}

static uint8_t poison_u8(size_t field, size_t element) {
    (void)field;
    (void)element;
    return UINT8_C(0xA5);
}

static uint16_t poison_u16(size_t field, size_t element) {
    (void)field;
    (void)element;
    return UINT16_C(0xA5A5);
}

static uint64_t poison_u64(size_t field, size_t element) {
    (void)field;
    (void)element;
    return UINT64_C(0xA5A5A5A5A5A5A5A5);
}

static bool poison_b(size_t field, size_t element) {
    (void)field;
    (void)element;
    return true;
}

static cv_vdp_mode poison_mode(size_t field, size_t element) {
    (void)field;
    (void)element;
    return CV_VDP_MODE_ILLEGAL;
}

static void state_fill_sentinels(cv_vdp_state *state) {
#define CV_STATE_TEST_FILL_ONE(type, name, count) \
    do { \
        size_t cv_index; \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            ((CV_STATE_TEST_CTYPE_##type *)&state->name)[cv_index] = \
                sentinel_##type(CV_STATE_TEST_INDEX_##name, cv_index); \
        } \
    } while (0);
    CV_VDP_STATE_FIELDS(CV_STATE_TEST_FILL_ONE)
#undef CV_STATE_TEST_FILL_ONE
}

static void state_fill_poison(cv_vdp_state *state) {
#define CV_STATE_TEST_POISON_ONE(type, name, count) \
    do { \
        size_t cv_index; \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            ((CV_STATE_TEST_CTYPE_##type *)&state->name)[cv_index] = \
                poison_##type(CV_STATE_TEST_INDEX_##name, cv_index); \
        } \
    } while (0);
    CV_VDP_STATE_FIELDS(CV_STATE_TEST_POISON_ONE)
#undef CV_STATE_TEST_POISON_ONE
}

static int state_matches_sentinels(const cv_vdp_state *state) {
#define CV_STATE_TEST_CHECK_ONE(type, name, count) \
    do { \
        size_t cv_index; \
        for (cv_index = 0; cv_index < (size_t)(count); ++cv_index) { \
            if (((const CV_STATE_TEST_CTYPE_##type *)&state->name)[cv_index] != \
                sentinel_##type(CV_STATE_TEST_INDEX_##name, cv_index)) { \
                fprintf(stderr, \
                        "state contract failure: sentinel mismatch in %s[%zu]\n", \
                        #name, cv_index); \
                return 0; \
            } \
        } \
    } while (0);
    CV_VDP_STATE_FIELDS(CV_STATE_TEST_CHECK_ONE)
#undef CV_STATE_TEST_CHECK_ONE
    return 1;
}

static int mutate_u8(size_t field, void *value, size_t count) {
    uint8_t *bytes = (uint8_t *)value;
    (void)count;
    if (field == CV_STATE_TEST_INDEX_draw_index ||
        field == CV_STATE_TEST_INDEX_completed_index) {
        bytes[0] = (bytes[0] == 0) ? UINT8_C(1) : UINT8_C(0);
        return 1;
    }
    bytes[0] = (uint8_t)(bytes[0] ^ UINT8_C(0xFF));
    return 1;
}

static int mutate_u16(size_t field, void *value, size_t count) {
    uint16_t *number = (uint16_t *)value;
    (void)count;
    /* Mutations must stay inside the importer's semantic range. */
    switch (field) {
    case CV_STATE_TEST_INDEX_address:
        *number = (uint16_t)((*number + 1u) & UINT16_C(0x3FFF));
        return 1;
    case CV_STATE_TEST_INDEX_raster_dot:
        *number = (uint16_t)((*number + 1u) % CV_VDP_DOTS_PER_LINE);
        return 1;
    case CV_STATE_TEST_INDEX_raster_line:
    case CV_STATE_TEST_INDEX_mode_latched_line:
    case CV_STATE_TEST_INDEX_sprite_line_number:
        *number = (uint16_t)((*number + 1u) % CV_VDP_LINES_PER_FIELD);
        return 1;
    default:
        *number = (uint16_t)(*number ^ UINT16_C(0xFFFF));
        return 1;
    }
}

static int mutate_u64(size_t field, void *value, size_t count) {
    uint64_t *number = (uint64_t *)value;
    (void)field;
    (void)count;
    number[0] = number[0] ^ UINT64_MAX;
    return 1;
}

static int mutate_b(size_t field, void *value, size_t count) {
    bool *flag = (bool *)value;
    (void)field;
    (void)count;
    *flag = !*flag;
    return 1;
}

static int mutate_mode(size_t field, void *value, size_t count) {
    cv_vdp_mode *mode = (cv_vdp_mode *)value;
    (void)field;
    (void)count;
    *mode = (cv_vdp_mode)(((int)*mode + 1) % (CV_VDP_MODE_ILLEGAL + 1));
    return 1;
}

static int mutate_field(cv_vdp_state *state, size_t field_index) {
    switch (field_index) {
#define CV_STATE_TEST_MUTATE_CASE(type, name, count) \
    case CV_STATE_TEST_INDEX_##name: \
        return mutate_##type(CV_STATE_TEST_INDEX_##name, &state->name, (size_t)(count));
        CV_VDP_STATE_FIELDS(CV_STATE_TEST_MUTATE_CASE)
#undef CV_STATE_TEST_MUTATE_CASE
    default:
        return 0;
    }
}

static void seed_precision(cv_vdp_state *state, uint8_t u8_value, uint16_t u16_value,
                           uint64_t u64_value, bool bool_value, uint8_t draw_index,
                           uint8_t completed_index, cv_vdp_mode mode) {
    memset(state->vram, u8_value, sizeof(state->vram));
    memset(state->registers, u8_value, sizeof(state->registers));
    state->control_latch = u8_value;
    state->read_buffer = u8_value;
    state->status = u8_value;
    state->pixel_subphase = u8_value;
    memset(state->frames, u8_value, sizeof(state->frames));
    memset(state->sprite_color, u8_value, sizeof(state->sprite_color));
    memset(state->sprite_occ, u8_value, sizeof(state->sprite_occ));
    state->sprites_drawn_this_line = u8_value;
    state->address = (uint16_t)(u16_value & UINT16_C(0x3FFF));
    state->raster_line = (uint16_t)(u16_value % CV_VDP_LINES_PER_FIELD);
    state->raster_dot = (uint16_t)(u16_value % CV_VDP_DOTS_PER_LINE);
    state->mode_latched_line = (uint16_t)(u16_value % CV_VDP_LINES_PER_FIELD);
    state->sprite_line_number = (uint16_t)(u16_value % CV_VDP_LINES_PER_FIELD);
    state->completed_frame_number = u64_value;
    state->completed_at_tick = u64_value;
    state->control_pending = bool_value;
    state->field_supported = bool_value;
    state->has_completed_field = bool_value;
    state->completed_supported = bool_value;
    state->sprite_line_valid = bool_value;
    state->draw_index = draw_index;
    state->completed_index = completed_index;
    state->mode_latched = mode;
}

static int test_round_trip_into_fresh_machine(void) {
    int result = 1;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    uint8_t *buffer = NULL;
    uint8_t *frames;
    size_t required = cv_state_required_size();
    size_t written = 0;
    size_t index;

    REQUIRE(make_machine(&source) && make_machine(&destination),
            "could not create source and destination machines");

    for (index = 0; index < CV_VDP_VRAM_SIZE; ++index) {
        source->vdp.vram[index] = (uint8_t)((index * 13u + 7u) & UINT8_C(0xFF));
    }
    for (index = 0; index < 8; ++index) {
        source->vdp.registers[index] = (uint8_t)(UINT8_C(0x10) + index);
    }
    source->vdp.control_latch = UINT8_C(0x5A);
    source->vdp.read_buffer = UINT8_C(0xC3);
    source->vdp.status = UINT8_C(0xE0);
    source->vdp.control_pending = true;
    source->vdp.address = UINT16_C(0x1234);
    source->vdp.raster_line = UINT16_C(0x0055);
    source->vdp.raster_dot = UINT16_C(0x00A5);
    source->vdp.pixel_subphase = UINT8_C(1);
    source->vdp.draw_index = UINT8_C(1);
    source->vdp.completed_index = UINT8_C(0);
    source->vdp.field_supported = false;
    source->vdp.has_completed_field = true;
    source->vdp.completed_supported = false;
    frames = &source->vdp.frames[0][0];
    for (index = 0; index < (size_t)2 * CV_VIDEO_PIXEL_BYTES; ++index) {
        frames[index] = (uint8_t)((index * 3u + UINT8_C(0x11)) & UINT8_C(0xFF));
    }
    source->vdp.completed_frame_number = UINT64_C(0x0102030405060708);
    source->vdp.completed_at_tick = UINT64_C(0x1122334455667788);
    source->vdp.mode_latched = CV_VDP_MODE_MULTICOLOR;
    source->vdp.mode_latched_line = UINT16_C(0x0042);
    for (index = 0; index < CV_VDP_SPRITE_BUFFER_ENTRIES; ++index) {
        source->vdp.sprite_color[index] = (uint8_t)((index * 5u + UINT8_C(0x21)) & UINT8_C(0xFF));
        source->vdp.sprite_occ[index] = (uint8_t)((index * 9u + UINT8_C(0x31)) & UINT8_C(0xFF));
    }
    source->vdp.sprite_line_valid = true;
    source->vdp.sprite_line_number = UINT16_C(0x00C8);
    source->vdp.sprites_drawn_this_line = UINT8_C(7);
    source->guest_ticks = UINT64_C(0x0F1E2D3C4B5A6978);

    buffer = (uint8_t *)malloc(required);
    REQUIRE(buffer != NULL, "could not allocate the state buffer");
    REQUIRE(cv_state_export(source, buffer, required, &written) == CV_STATUS_OK,
            "export refused an exact-capacity buffer");
    REQUIRE(written == required, "export reported the wrong length");
    REQUIRE(cv_state_import(destination, buffer, written) == CV_STATUS_OK,
            "import refused a valid state buffer");
    REQUIRE(cv_state_compare(source, destination),
            "round trip changed a listed VDP field");
    REQUIRE(destination->guest_ticks == source->guest_ticks,
            "round trip changed guest ticks");

cleanup:
    free(buffer);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int expect_import_refusal(cv_machine *live, const uint8_t *buffer, size_t length,
                                 cv_status expected, const char *message) {
    uint8_t *before = NULL;
    uint8_t *after = NULL;
    size_t before_length = 0;
    size_t after_length = 0;
    cv_status status;
    int result = 0;

    if (!export_machine(live, &before, &before_length)) {
        fprintf(stderr, "state contract failure: could not export the live machine before a refusal\n");
        return 0;
    }
    status = cv_state_import(live, buffer, length);
    if (!export_machine(live, &after, &after_length)) {
        fprintf(stderr, "state contract failure: could not export the live machine after a refusal\n");
        free(before);
        return 0;
    }
    if (status != expected) {
        fprintf(stderr, "state contract failure: %s returned %d, expected %d\n",
                message, (int)status, (int)expected);
    } else if (before_length != after_length || memcmp(before, after, before_length) != 0) {
        fprintf(stderr, "state contract failure: %s mutated the live machine\n", message);
    } else {
        result = 1;
    }
    free(before);
    free(after);
    return result;
}

static int test_refusal_matrix(void) {
    int result = 1;
    cv_machine *source = NULL;
    cv_machine *live = NULL;
    uint8_t *valid = NULL;
    uint8_t *candidate = NULL;
    size_t required = cv_state_required_size();
    size_t valid_length = 0;
    uint32_t field_count;
    size_t control_pending_offset;
    size_t draw_index_offset;
    size_t completed_index_offset;
    size_t mode_offset;
    size_t raster_line_offset;
    size_t raster_dot_offset;
    size_t address_offset;
    size_t mode_latched_line_offset;
    size_t sprite_line_number_offset;
    size_t has_completed_field_offset;

    REQUIRE(make_machine(&source) && make_machine(&live),
            "could not create refusal-matrix machines");
    state_fill_sentinels(&source->vdp);
    source->guest_ticks = UINT64_C(0x0102030405060708);
    valid = (uint8_t *)malloc(required);
    REQUIRE(valid != NULL, "could not allocate the valid state buffer");
    REQUIRE(cv_state_export(source, valid, required, &valid_length) == CV_STATUS_OK &&
                valid_length == required,
            "could not export the valid state buffer");
    field_count = read_u32(valid + 12);
    control_pending_offset = encoded_field_value_offset(
        valid, CV_STATE_TEST_INDEX_control_pending);
    draw_index_offset = encoded_field_value_offset(valid, CV_STATE_TEST_INDEX_draw_index);
    completed_index_offset = encoded_field_value_offset(
        valid, CV_STATE_TEST_INDEX_completed_index);
    mode_offset = encoded_field_value_offset(valid, CV_STATE_TEST_INDEX_mode_latched);
    raster_line_offset = encoded_field_value_offset(valid, CV_STATE_TEST_INDEX_raster_line);
    raster_dot_offset = encoded_field_value_offset(valid, CV_STATE_TEST_INDEX_raster_dot);
    address_offset = encoded_field_value_offset(valid, CV_STATE_TEST_INDEX_address);
    mode_latched_line_offset = encoded_field_value_offset(
        valid, CV_STATE_TEST_INDEX_mode_latched_line);
    sprite_line_number_offset = encoded_field_value_offset(
        valid, CV_STATE_TEST_INDEX_sprite_line_number);
    has_completed_field_offset = encoded_field_value_offset(
        valid, CV_STATE_TEST_INDEX_has_completed_field);

    state_fill_sentinels(&live->vdp);
    live->vdp.vram[0] = UINT8_C(0x33);
    live->guest_ticks = UINT64_C(0x0F0E0D0C0B0A0908);

    REQUIRE(cv_state_import(NULL, valid, required) == CV_STATUS_INVALID_ARGUMENT,
            "null machine was not refused as invalid");
    REQUIRE(cv_state_import(live, NULL, required) == CV_STATUS_INVALID_ARGUMENT,
            "null buffer was not refused as invalid");
    REQUIRE(expect_import_refusal(live, valid, 0, CV_STATUS_CONTENT_INVALID,
                                  "empty buffer"),
            "empty buffer was not refused");
    REQUIRE(expect_import_refusal(live, valid, required - 1, CV_STATUS_CONTENT_INVALID,
                                  "short buffer"),
            "one-byte-short buffer was not refused");

    candidate = (uint8_t *)malloc(required + 1);
    REQUIRE(candidate != NULL, "could not allocate the candidate state buffer");

    memcpy(candidate, valid, required);
    candidate[required] = UINT8_C(0);
    REQUIRE(expect_import_refusal(live, candidate, required + 1,
                                  CV_STATUS_CONTENT_INVALID, "trailing byte"),
            "trailing byte was not refused");

    memcpy(candidate, valid, required);
    candidate[0] = (uint8_t)(candidate[0] ^ UINT8_C(0xFF));
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "bad magic"),
            "corrupted magic was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + 8, UINT32_C(0));
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "schema version zero"),
            "schema version zero was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + 8, UINT32_C(2));
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "schema version two"),
            "schema version two was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + 12, field_count - 1);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "field count below the list"),
            "field count below the list was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + 12, field_count + 1);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "field count above the list"),
            "field count above the list was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + encoded_field_length_offset(valid, 0),
              (uint32_t)(encoded_field_length(valid, 0) + 1));
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "per-field length off by one"),
            "per-field length off by one was not refused");

    memcpy(candidate, valid, required);
    candidate[control_pending_offset] = UINT8_C(2);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "boolean byte of two"),
            "boolean byte of two was not refused");

    memcpy(candidate, valid, required);
    candidate[draw_index_offset] = UINT8_C(2);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "draw_index of two"),
            "draw_index of two was not refused");

    memcpy(candidate, valid, required);
    candidate[completed_index_offset] = UINT8_C(2);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "completed_index of two"),
            "completed_index of two was not refused");

    memcpy(candidate, valid, required);
    candidate[mode_offset] = UINT8_C(5);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "mode_latched of five"),
            "mode_latched of five was not refused");

    memcpy(candidate, valid, required);
    candidate[mode_offset] = UINT8_C(0xFF);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "mode_latched of 0xFF"),
            "mode_latched of 0xFF was not refused");

    memcpy(candidate, valid, required);
    write_u16(candidate + raster_line_offset, (uint16_t)CV_VDP_LINES_PER_FIELD);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "raster_line at the field line count"),
            "raster_line at the field line count was not refused");

    memcpy(candidate, valid, required);
    write_u16(candidate + raster_dot_offset, (uint16_t)CV_VDP_DOTS_PER_LINE);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "raster_dot at the line dot count"),
            "raster_dot at the line dot count was not refused");

    memcpy(candidate, valid, required);
    write_u16(candidate + address_offset, (uint16_t)CV_VDP_VRAM_SIZE);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "address outside VRAM"),
            "address outside VRAM was not refused");

    memcpy(candidate, valid, required);
    write_u16(candidate + mode_latched_line_offset, (uint16_t)CV_VDP_LINES_PER_FIELD);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "mode_latched_line at the field line count"),
            "mode_latched_line at the field line count was not refused");

    memcpy(candidate, valid, required);
    write_u16(candidate + sprite_line_number_offset, (uint16_t)CV_VDP_LINES_PER_FIELD);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "sprite_line_number at the field line count"),
            "sprite_line_number at the field line count was not refused");

    memcpy(candidate, valid, required);
    candidate[has_completed_field_offset] = UINT8_C(1);
    candidate[completed_index_offset] = candidate[draw_index_offset];
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "equal draw and completed index with a completed field"),
            "equal draw and completed index with a completed field was not refused");

    memcpy(candidate, valid, required);
    write_u32(candidate + 16, read_u32(valid + 16) + 1);
    REQUIRE(expect_import_refusal(live, candidate, required, CV_STATUS_CONTENT_INVALID,
                                  "payload length larger than the buffer"),
            "payload length larger than the buffer was not refused");

cleanup:
    free(valid);
    free(candidate);
    cv_machine_destroy(source);
    cv_machine_destroy(live);
    return result;
}

static int test_poison_overwrite(void) {
    int result = 1;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    uint8_t *buffer = NULL;
    size_t length = 0;

    REQUIRE(make_machine(&source) && make_machine(&destination),
            "could not create poison machines");
    state_fill_sentinels(&source->vdp);
    source->guest_ticks = UINT64_C(0x0A0B0C0D0E0F1011);
    state_fill_poison(&destination->vdp);
    destination->guest_ticks = UINT64_C(0xA5A5A5A5A5A5A5A5);

    REQUIRE(export_machine(source, &buffer, &length), "could not export the poison source");
    REQUIRE(cv_state_import(destination, buffer, length) == CV_STATUS_OK,
            "import refused a valid buffer into a poisoned machine");
    REQUIRE(cv_state_compare(source, destination),
            "a successful import left a poisoned VDP field");
    REQUIRE(destination->guest_ticks == source->guest_ticks,
            "a successful import left poisoned guest ticks");

cleanup:
    free(buffer);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_coverage(void) {
    int result = 1;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    uint8_t *buffer = NULL;
    size_t length = 0;

    REQUIRE(make_machine(&source) && make_machine(&destination),
            "could not create coverage machines");
    state_fill_sentinels(&source->vdp);
    source->guest_ticks = UINT64_C(0x0101010101010101);
    memset(&destination->vdp, 0, sizeof(destination->vdp));
    destination->guest_ticks = 0;

    REQUIRE(export_machine(source, &buffer, &length), "could not export the coverage source");
    REQUIRE(read_u32(buffer + 12) == (uint32_t)CV_STATE_TEST_FIELD_COUNT,
            "the exported field count does not match the list");
    REQUIRE(cv_state_import(destination, buffer, length) == CV_STATUS_OK,
            "import refused the coverage buffer");
    REQUIRE(state_matches_sentinels(&destination->vdp),
            "coverage did not reach every listed field");
    REQUIRE(destination->guest_ticks == source->guest_ticks,
            "coverage did not restore guest ticks");

cleanup:
    free(buffer);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_reset_completeness(void) {
    int result = 1;
    cv_machine *first = NULL;
    cv_machine *second = NULL;
    uint8_t first_vram[CV_VDP_VRAM_SIZE];
    uint8_t second_vram[CV_VDP_VRAM_SIZE];
    uint8_t *first_export = NULL;
    uint8_t *second_export = NULL;
    size_t first_length = 0;
    size_t second_length = 0;
    size_t vram_offset;
    size_t vram_length;
    size_t index;

    REQUIRE(make_machine(&first) && make_machine(&second),
            "could not create reset-completeness machines");
    state_fill_sentinels(&first->vdp);
    state_fill_poison(&second->vdp);
    for (index = 0; index < CV_VDP_VRAM_SIZE; ++index) {
        first->vdp.vram[index] = (uint8_t)((index * 3u + UINT8_C(1)) & UINT8_C(0xFF));
        second->vdp.vram[index] = (uint8_t)((index * 5u + UINT8_C(2)) & UINT8_C(0xFF));
    }
    memcpy(first_vram, first->vdp.vram, sizeof(first_vram));
    memcpy(second_vram, second->vdp.vram, sizeof(second_vram));

    REQUIRE(cv_machine_reset(first) == CV_STATUS_OK &&
                cv_machine_reset(second) == CV_STATUS_OK,
            "reset was refused");
    REQUIRE(memcmp(first->vdp.vram, first_vram, sizeof(first_vram)) == 0,
            "reset changed the first machine's retained VRAM");
    REQUIRE(memcmp(second->vdp.vram, second_vram, sizeof(second_vram)) == 0,
            "reset changed the second machine's retained VRAM");

    REQUIRE(export_machine(first, &first_export, &first_length) &&
                export_machine(second, &second_export, &second_length),
            "could not export the reset machines");
    REQUIRE(first_length == second_length, "reset exports have different lengths");
    vram_offset = encoded_field_value_offset(first_export, CV_STATE_TEST_INDEX_vram);
    vram_length = encoded_field_length(first_export, CV_STATE_TEST_INDEX_vram);
    REQUIRE(memcmp(first_export, second_export, vram_offset) == 0,
            "reset left non-VRAM fields different before VRAM");
    REQUIRE(memcmp(first_export + vram_offset + vram_length,
                   second_export + vram_offset + vram_length,
                   first_length - vram_offset - vram_length) == 0,
            "reset left non-VRAM fields different after VRAM");

cleanup:
    free(first_export);
    free(second_export);
    cv_machine_destroy(first);
    cv_machine_destroy(second);
    return result;
}

static int test_precision(void) {
    int result = 1;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;

    REQUIRE(make_machine(&source) && make_machine(&destination),
            "could not create precision machines");

    seed_precision(&source->vdp, UINT8_C(0x00), UINT16_C(0x0000), UINT64_C(0),
                   false, UINT8_C(0), UINT8_C(1), CV_VDP_MODE_GRAPHICS_I);
    source->guest_ticks = UINT64_C(0);
    REQUIRE(round_trip(source, destination),
            "zero extremes did not round-trip");

    seed_precision(&source->vdp, UINT8_C(0xFF), UINT16_C(0xFFFF), UINT64_MAX,
                   true, UINT8_C(1), UINT8_C(0), CV_VDP_MODE_ILLEGAL);
    source->guest_ticks = UINT64_MAX;
    REQUIRE(round_trip(source, destination),
            "maximum extremes did not round-trip");

    seed_precision(&source->vdp, UINT8_C(0x00), UINT16_C(0x0000), UINT64_C(0),
                   false, UINT8_C(1), UINT8_C(0), CV_VDP_MODE_GRAPHICS_I);
    source->guest_ticks = UINT64_C(1);
    REQUIRE(round_trip(source, destination),
            "draw_index one did not round-trip");

    seed_precision(&source->vdp, UINT8_C(0xFF), UINT16_C(0xFFFF), UINT64_MAX,
                   true, UINT8_C(0), UINT8_C(1), CV_VDP_MODE_ILLEGAL);
    source->guest_ticks = UINT64_C(2);
    REQUIRE(round_trip(source, destination),
            "completed_index one did not round-trip");

cleanup:
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_adjacency(void) {
    int result = 1;
    cv_machine *base = NULL;
    cv_machine *mutated = NULL;
    cv_machine *imported = NULL;
    uint8_t *base_export = NULL;
    uint8_t *mutated_export = NULL;
    uint8_t *imported_export = NULL;
    size_t base_length = 0;
    size_t mutated_length = 0;
    size_t imported_length = 0;
    size_t field_index;

    REQUIRE(make_machine(&base) && make_machine(&mutated) && make_machine(&imported),
            "could not create adjacency machines");
    state_fill_sentinels(&base->vdp);
    base->guest_ticks = UINT64_C(0x2222222222222222);
    REQUIRE(export_machine(base, &base_export, &base_length),
            "could not export the adjacency base");

    for (field_index = 0; field_index < (size_t)CV_STATE_TEST_FIELD_COUNT; ++field_index) {
        size_t value_offset;
        size_t value_length;
        size_t index;
        int differs = 0;

        mutated->vdp = base->vdp;
        mutated->guest_ticks = base->guest_ticks;
        REQUIRE(mutate_field(&mutated->vdp, field_index),
                "could not mutate a listed field");
        free(mutated_export);
        mutated_export = NULL;
        REQUIRE(export_machine(mutated, &mutated_export, &mutated_length),
                "could not export the mutated state");
        REQUIRE(cv_state_import(imported, mutated_export, mutated_length) == CV_STATUS_OK,
                "import refused a mutated but valid state");
        REQUIRE(cv_state_compare(mutated, imported),
                "adjacency import changed a listed field");
        free(imported_export);
        imported_export = NULL;
        REQUIRE(export_machine(imported, &imported_export, &imported_length),
                "could not export the imported state");
        REQUIRE(mutated_length == base_length && imported_length == base_length,
                "adjacency exports have different lengths");

        value_offset = encoded_field_value_offset(base_export, field_index);
        value_length = encoded_field_length(base_export, field_index);
        REQUIRE(value_length == encoded_field_length(imported_export, field_index),
                "adjacency changed a field length");
        REQUIRE(memcmp(base_export, imported_export, value_offset) == 0,
                "adjacency changed an earlier field");
        REQUIRE(memcmp(base_export + value_offset + value_length,
                       imported_export + value_offset + value_length,
                       base_length - value_offset - value_length) == 0,
                "adjacency changed a later field");
        for (index = 0; index < value_length; ++index) {
            if (base_export[value_offset + index] !=
                imported_export[value_offset + index]) {
                differs = 1;
                break;
            }
        }
        REQUIRE(differs, "adjacency did not change its own field");
    }

cleanup:
    free(base_export);
    free(mutated_export);
    free(imported_export);
    cv_machine_destroy(base);
    cv_machine_destroy(mutated);
    cv_machine_destroy(imported);
    return result;
}

static int test_size_boundary(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *buffer = NULL;
    uint8_t *sentinel = NULL;
    size_t required = cv_state_required_size();
    size_t out_length = 12345;

    REQUIRE(make_machine(&machine), "could not create the size-boundary machine");
    buffer = (uint8_t *)malloc(required);
    sentinel = (uint8_t *)malloc(required);
    REQUIRE(buffer != NULL && sentinel != NULL,
            "could not allocate the size-boundary buffers");
    memset(buffer, UINT8_C(0xA5), required);
    memset(sentinel, UINT8_C(0xA5), required);

    REQUIRE(cv_state_export(machine, buffer, required - 1, &out_length) ==
                CV_STATUS_BUFFER_TOO_SMALL,
            "a one-byte-short export was not refused");
    REQUIRE(memcmp(buffer, sentinel, required) == 0,
            "a short export wrote the destination buffer");
    REQUIRE(out_length == 12345, "a short export wrote out_len");

    out_length = 0;
    REQUIRE(cv_state_export(machine, buffer, required, &out_length) == CV_STATUS_OK,
            "an exact-capacity export was refused");
    REQUIRE(out_length == required, "an exact export reported the wrong length");

cleanup:
    free(buffer);
    free(sentinel);
    cv_machine_destroy(machine);
    return result;
}

int main(void) {
    if (!test_round_trip_into_fresh_machine()) return EXIT_FAILURE;
    if (!test_refusal_matrix()) return EXIT_FAILURE;
    if (!test_poison_overwrite()) return EXIT_FAILURE;
    if (!test_coverage()) return EXIT_FAILURE;
    if (!test_reset_completeness()) return EXIT_FAILURE;
    if (!test_precision()) return EXIT_FAILURE;
    if (!test_adjacency()) return EXIT_FAILURE;
    if (!test_size_boundary()) return EXIT_FAILURE;
    puts("EVIDENCE state.contract:passed");
    return EXIT_SUCCESS;
}

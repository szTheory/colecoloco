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

static int read_fixture(const char *path, uint8_t **out) {
    FILE *file;
    uint8_t *bytes;
    size_t count;
    int trailing;
    int close_status;

    *out = NULL;
    file = fopen(path, "rb");
    if (file == NULL) {
        fprintf(stderr, "state contract failure: could not open av.bin fixture\n");
        return 0;
    }
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        (void)fclose(file);
        fprintf(stderr, "state contract failure: could not allocate av.bin fixture\n");
        return 0;
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        fprintf(stderr, "state contract failure: av.bin did not contain exactly 32768 bytes\n");
        return 0;
    }
    *out = bytes;
    return 1;
}

static int create_fixture_machine(const uint8_t *fixture, cv_machine **out) {
    cv_machine_config config;
    cv_controller_inputs neutral;

    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    *out = NULL;
    if (cv_machine_create(&config, out) != CV_STATUS_OK || *out == NULL) return 0;
    if (cv_machine_load_flat_cartridge(
            *out, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    memset(&neutral, 0, sizeof(neutral));
    if (cv_machine_set_controller_inputs(*out, &neutral) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    return 1;
}

static uint32_t read_u32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0]) |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64(const uint8_t *bytes) {
    uint64_t value = 0;
    unsigned int index;
    for (index = 0; index < 8; ++index) {
        value |= (uint64_t)bytes[index] << (index * 8u);
    }
    return value;
}

static void write_u64(uint8_t *bytes, uint64_t value) {
    unsigned int index;
    for (index = 0; index < 8; ++index) {
        bytes[index] = (uint8_t)((value >> (index * 8u)) & UINT64_C(0xFF));
    }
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
    {
        /* Color buffers must stay palette indices for the loader to accept them. */
        const size_t mask = field == CV_STATE_TEST_INDEX_frames ||
                                    field == CV_STATE_TEST_INDEX_sprite_color
                                ? (size_t)(CV_PALETTE_ENTRY_COUNT - 1)
                                : (size_t)UINT8_MAX;
        return (uint8_t)((field * 37u + element * 11u + UINT8_C(0x5A)) & mask);
    }
}

static uint16_t sentinel_u16(size_t field, size_t element) {
    /* Keep every u16 sentinel inside the importer's semantic range so the
       sentinel-filled state remains a valid round-trip fixture. */
    switch (field) {
    case CV_STATE_TEST_INDEX_address:
        return (uint16_t)((((UINT16_C(0x1234) + field * UINT16_C(0x0101) +
                             element * UINT16_C(0x0011)) & UINT16_C(0x3F00)) |
                           sentinel_u8(CV_STATE_TEST_INDEX_control_latch, 0)));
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
    if (state->control_pending) {
        state->address = (uint16_t)((state->address & UINT16_C(0x3F00)) |
                                    state->control_latch);
    }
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
    source->vdp.address = UINT16_C(0x125A);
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
    base->vdp.control_pending = false;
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

static int export_machine_state(const cv_machine *machine, uint8_t **out_buffer,
                                size_t *out_length) {
    size_t required = 0;
    size_t written = 0;
    uint8_t *buffer;

    if (cv_machine_get_state_size(machine, &required) != CV_STATUS_OK || required == 0) {
        return 0;
    }
    buffer = (uint8_t *)malloc(required);
    if (buffer == NULL) return 0;
    if (cv_machine_save_state(machine, buffer, required, &written) != CV_STATUS_OK ||
        written != required) {
        free(buffer);
        return 0;
    }
    *out_buffer = buffer;
    *out_length = written;
    return 1;
}

static int expect_machine_load_refusal(cv_machine *live, const uint8_t *buffer,
                                       size_t length, cv_status expected,
                                       const char *message) {
    uint8_t *before = NULL;
    uint8_t *after = NULL;
    size_t before_length = 0;
    size_t after_length = 0;
    cv_status status;
    int result = 0;

    if (!export_machine_state(live, &before, &before_length)) {
        fprintf(stderr,
                "state contract failure: could not export the live machine before a refusal\n");
        return 0;
    }
    status = cv_machine_load_state(live, buffer, length);
    if (!export_machine_state(live, &after, &after_length)) {
        fprintf(stderr,
                "state contract failure: could not export the live machine after a refusal\n");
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

/* ------------------------------------------------------------------------- */
/* Machine-envelope hostile-import matrix helpers                            */
/* ------------------------------------------------------------------------- */

enum {
    CV_MACHINE_TEST_BLOCK_CPU = 0,
    CV_MACHINE_TEST_BLOCK_RAM,
    CV_MACHINE_TEST_BLOCK_BUS,
    CV_MACHINE_TEST_BLOCK_VDP,
    CV_MACHINE_TEST_BLOCK_PSG,
    CV_MACHINE_TEST_BLOCK_INPUT
};

enum {
    CV_MACHINE_TEST_CPU_STEP_FIELD = 0,
    CV_MACHINE_TEST_CPU_HLX_IDX_FIELD = 4,
    CV_MACHINE_TEST_CPU_PREFIX_ACTIVE_FIELD = 5,
    CV_MACHINE_TEST_CPU_IM_FIELD = 22,
    CV_MACHINE_TEST_CPU_IFF1_FIELD = 23
};

enum {
    CV_MACHINE_TEST_VDP_ADDRESS_FIELD = 6,
    CV_MACHINE_TEST_VDP_RASTER_LINE_FIELD = 7,
    CV_MACHINE_TEST_VDP_RASTER_DOT_FIELD = 8,
    CV_MACHINE_TEST_VDP_DRAW_INDEX_FIELD = 10,
    CV_MACHINE_TEST_VDP_COMPLETED_INDEX_FIELD = 11,
    CV_MACHINE_TEST_VDP_HAS_COMPLETED_FIELD = 13,
    CV_MACHINE_TEST_VDP_FRAMES_FIELD = 15,
    CV_MACHINE_TEST_VDP_COMPLETED_FRAME_NUMBER_FIELD = 16,
    CV_MACHINE_TEST_VDP_MODE_LATCHED_FIELD = 18,
    CV_MACHINE_TEST_VDP_MODE_LATCHED_LINE_FIELD = 19,
    CV_MACHINE_TEST_VDP_SPRITE_COLOR_FIELD = 20,
    CV_MACHINE_TEST_VDP_SPRITE_LINE_NUMBER_FIELD = 23
};

enum {
    CV_MACHINE_TEST_PSG_SAMPLE_PHASE_FIELD = 11,
    CV_MACHINE_TEST_PSG_SAMPLE_INDEX_FIELD = 12,
    CV_MACHINE_TEST_PSG_AUDIO_SAMPLES_FIELD = 13,
    CV_MACHINE_TEST_PSG_BLOCK_SAMPLE_COUNT_FIELD = 14
};

enum {
    CV_MACHINE_TEST_INPUT_P0_DIRECTIONS_FIELD = 0,
    CV_MACHINE_TEST_INPUT_P0_FIRE_FIELD = 1,
    CV_MACHINE_TEST_INPUT_P0_KEYPAD_FIELD = 2
};

#define CV_MACHINE_TEST_COUNT_ONE(type, name, count) + 1
enum {
    CV_MACHINE_TEST_CPU_FIELD_COUNT = 0 CV_MACHINE_CPU_FIELDS(CV_MACHINE_TEST_COUNT_ONE),
    CV_MACHINE_TEST_BUS_FIELD_COUNT = 0 CV_MACHINE_BUS_FIELDS(CV_MACHINE_TEST_COUNT_ONE),
    CV_MACHINE_TEST_VDP_FIELD_COUNT = 0 CV_MACHINE_VDP_FIELDS(CV_MACHINE_TEST_COUNT_ONE),
    CV_MACHINE_TEST_PSG_FIELD_COUNT = 0 CV_MACHINE_PSG_FIELDS(CV_MACHINE_TEST_COUNT_ONE),
    CV_MACHINE_TEST_INPUT_FIELD_COUNT = 0 CV_MACHINE_INPUT_FIELDS(CV_MACHINE_TEST_COUNT_ONE)
};
#undef CV_MACHINE_TEST_COUNT_ONE

static size_t machine_skip_fields(const uint8_t *buffer, size_t cursor, size_t field_count) {
    size_t index;
    for (index = 0; index < field_count; ++index) {
        cursor += 4 + (size_t)read_u32(buffer + cursor);
    }
    return cursor;
}

static size_t machine_block_offset(const uint8_t *buffer, int block) {
    size_t cursor = (size_t)CV_MACHINE_STATE_HEADER_SIZE +
                    (size_t)CV_MACHINE_STATE_IDENTITY_SIZE;
    if (block > CV_MACHINE_TEST_BLOCK_CPU) {
        cursor = machine_skip_fields(buffer, cursor, (size_t)CV_MACHINE_TEST_CPU_FIELD_COUNT);
    }
    if (block > CV_MACHINE_TEST_BLOCK_RAM) {
        cursor = machine_skip_fields(buffer, cursor, 1);
    }
    if (block > CV_MACHINE_TEST_BLOCK_BUS) {
        cursor = machine_skip_fields(buffer, cursor, (size_t)CV_MACHINE_TEST_BUS_FIELD_COUNT);
    }
    if (block > CV_MACHINE_TEST_BLOCK_VDP) {
        cursor = machine_skip_fields(buffer, cursor, (size_t)CV_MACHINE_TEST_VDP_FIELD_COUNT);
    }
    if (block > CV_MACHINE_TEST_BLOCK_PSG) {
        cursor = machine_skip_fields(buffer, cursor, (size_t)CV_MACHINE_TEST_PSG_FIELD_COUNT);
    }
    return cursor;
}

static size_t machine_field_length_offset(const uint8_t *buffer, int block,
                                          size_t field_index) {
    size_t cursor = machine_block_offset(buffer, block);
    size_t index;
    for (index = 0; index < field_index; ++index) {
        cursor += 4 + (size_t)read_u32(buffer + cursor);
    }
    return cursor;
}

static size_t machine_field_value_offset(const uint8_t *buffer, int block,
                                         size_t field_index) {
    return machine_field_length_offset(buffer, block, field_index) + 4;
}

static uint32_t envelope_crc32_update(uint32_t crc, const uint8_t *data, size_t size) {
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

/* Recompute the envelope CRC exactly as src/state.c does, so a payload
   mutation can be presented as a semantically invalid but checksum-valid
   state. This is what makes the range checks, not the CRC, the named cause. */
static void recompute_envelope_crc(uint8_t *buffer, size_t length) {
    uint32_t crc = UINT32_C(0xFFFFFFFF);
    crc = envelope_crc32_update(crc, buffer, (size_t)CV_MACHINE_STATE_CRC_OFFSET);
    crc = envelope_crc32_update(crc, buffer + CV_MACHINE_STATE_HEADER_SIZE,
                                length - (size_t)CV_MACHINE_STATE_HEADER_SIZE);
    write_u32(buffer + CV_MACHINE_STATE_CRC_OFFSET, crc ^ UINT32_C(0xFFFFFFFF));
}

static int expect_mutation_refusal(cv_machine *live, const uint8_t *valid, size_t required,
                                   uint8_t *candidate, size_t value_offset, uint64_t value,
                                   int width, cv_status expected, int recompute,
                                   const char *message) {
    memcpy(candidate, valid, required);
    if (width == 1) {
        candidate[value_offset] = (uint8_t)value;
    } else if (width == 2) {
        write_u16(candidate + value_offset, (uint16_t)value);
    } else if (width == 4) {
        write_u32(candidate + value_offset, (uint32_t)value);
    } else {
        write_u64(candidate + value_offset, value);
    }
    if (recompute) recompute_envelope_crc(candidate, required);
    return expect_machine_load_refusal(live, candidate, required, expected, message);
}

static int expect_byte_flip_refusal(cv_machine *live, const uint8_t *valid, size_t required,
                                    uint8_t *candidate, size_t offset, cv_status expected,
                                    int recompute, const char *message) {
    memcpy(candidate, valid, required);
    candidate[offset] = (uint8_t)(candidate[offset] ^ UINT8_C(0xFF));
    if (recompute) recompute_envelope_crc(candidate, required);
    return expect_machine_load_refusal(live, candidate, required, expected, message);
}

static int expect_accepted_flip(cv_machine *destination, const uint8_t *valid, size_t required,
                                uint8_t *candidate, size_t offset, size_t region_offset,
                                size_t region_length, const char *message) {
    uint8_t *reloaded = NULL;
    size_t reloaded_length = 0;
    int ok;

    memcpy(candidate, valid, required);
    candidate[offset] = (uint8_t)(candidate[offset] ^ UINT8_C(0xFF));
    recompute_envelope_crc(candidate, required);
    if (cv_machine_load_state(destination, candidate, required) != CV_STATUS_OK) {
        fprintf(stderr, "state contract failure: %s was refused\n", message);
        return 0;
    }
    if (!export_machine_state(destination, &reloaded, &reloaded_length) ||
        reloaded_length != required) {
        fprintf(stderr, "state contract failure: %s did not re-export\n", message);
        free(reloaded);
        return 0;
    }
    ok = memcmp(reloaded + region_offset, candidate + region_offset, region_length) == 0 &&
         memcmp(candidate + offset, valid + offset, 1) != 0;
    if (!ok) {
        fprintf(stderr, "state contract failure: %s did not round-trip the flip\n", message);
    }
    free(reloaded);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Machine-envelope inventory, coverage, poison, reset, precision, adjacency */
/* ------------------------------------------------------------------------- */

#define CV_MACHINE_TEST_CTYPE_u8 uint8_t
#define CV_MACHINE_TEST_CTYPE_u16 uint16_t
#define CV_MACHINE_TEST_CTYPE_u32 uint32_t
#define CV_MACHINE_TEST_CTYPE_u64 uint64_t
#define CV_MACHINE_TEST_CTYPE_b bool
#define CV_MACHINE_TEST_CTYPE_mode cv_vdp_mode
#define CV_MACHINE_TEST_CTYPE_samples int16_t

enum {
    CV_MACHINE_TEST_KIND_u8 = 0,
    CV_MACHINE_TEST_KIND_u16,
    CV_MACHINE_TEST_KIND_u32,
    CV_MACHINE_TEST_KIND_u64,
    CV_MACHINE_TEST_KIND_b,
    CV_MACHINE_TEST_KIND_mode,
    CV_MACHINE_TEST_KIND_samples
};

typedef struct cv_machine_field_desc {
    size_t offset;
    int kind;
    const char *name;
} cv_machine_field_desc;

#define CV_MACHINE_CPU_DESC(type, name, count) \
    { offsetof(z80_t, name), CV_MACHINE_TEST_KIND_##type, #name },
static const cv_machine_field_desc cpu_field_descs[] = {
    CV_MACHINE_CPU_FIELDS(CV_MACHINE_CPU_DESC)
};
#undef CV_MACHINE_CPU_DESC

#define CV_MACHINE_BUS_DESC(type, name, count) \
    { offsetof(cv_machine, name), CV_MACHINE_TEST_KIND_##type, #name },
static const cv_machine_field_desc bus_field_descs[] = {
    CV_MACHINE_BUS_FIELDS(CV_MACHINE_BUS_DESC)
};
#undef CV_MACHINE_BUS_DESC

#define CV_MACHINE_VDP_DESC(type, name, count) \
    { offsetof(cv_vdp_state, name), CV_MACHINE_TEST_KIND_##type, #name },
static const cv_machine_field_desc vdp_field_descs[] = {
    CV_MACHINE_VDP_FIELDS(CV_MACHINE_VDP_DESC)
};
#undef CV_MACHINE_VDP_DESC

#define CV_MACHINE_PSG_DESC(type, name, count) \
    { offsetof(cv_psg_state, name), CV_MACHINE_TEST_KIND_##type, #name },
static const cv_machine_field_desc psg_field_descs[] = {
    CV_MACHINE_PSG_FIELDS(CV_MACHINE_PSG_DESC)
    CV_MACHINE_SAMPLE_SUM_FIELDS(CV_MACHINE_PSG_DESC)
};
#undef CV_MACHINE_PSG_DESC

#define CV_MACHINE_INPUT_DESC(type, name, count) \
    { offsetof(cv_machine, name), CV_MACHINE_TEST_KIND_##type, #name },
static const cv_machine_field_desc input_field_descs[] = {
    CV_MACHINE_INPUT_FIELDS(CV_MACHINE_INPUT_DESC)
};
#undef CV_MACHINE_INPUT_DESC

static void machine_fill_sentinels(cv_machine *machine) {
    state_fill_sentinels(&machine->vdp);
    /* CV_Z80_MAX_DECODER_STEP is the decoder's maximum reachable step; any
       value above it is rejected by the loader, so the sentinel must stay in
       range. */
    machine->cpu.step = (uint16_t)CV_Z80_MAX_DECODER_STEP;
    machine->cpu.addr = UINT16_C(0x2345);
    machine->cpu.dlatch = UINT8_C(0x5A);
    machine->cpu.opcode = UINT8_C(0xA5);
    machine->cpu.hlx_idx = UINT8_C(1);
    machine->cpu.prefix_active = true;
    machine->cpu.pins = UINT64_C(0x0102030405060708);
    machine->cpu.int_bits = UINT64_C(0x1112131415161718);
    machine->cpu.pc = UINT16_C(0x3456);
    machine->cpu.af = UINT16_C(0x4567);
    machine->cpu.bc = UINT16_C(0x5678);
    machine->cpu.de = UINT16_C(0x6789);
    machine->cpu.hl = UINT16_C(0x789A);
    machine->cpu.ix = UINT16_C(0x89AB);
    machine->cpu.iy = UINT16_C(0x9ABC);
    machine->cpu.wz = UINT16_C(0xABCD);
    machine->cpu.sp = UINT16_C(0xBCDE);
    machine->cpu.ir = UINT16_C(0xCDEF);
    machine->cpu.af2 = UINT16_C(0xDEF0);
    machine->cpu.bc2 = UINT16_C(0xEF01);
    machine->cpu.de2 = UINT16_C(0xF012);
    machine->cpu.hl2 = UINT16_C(0x0123);
    machine->cpu.im = UINT8_C(1);
    machine->cpu.iff1 = true;
    machine->cpu.iff2 = false;

    machine->pins = UINT64_C(0x2122232425262728);
    machine->non_psg_wait = true;
    machine->m1_wait_issued = false;
    machine->bus_cycle_active = true;
    machine->write_serviced = false;
    machine->read_serviced = true;
    machine->read_latch = UINT8_C(0x7E);
    machine->bus_signature = UINT64_C(0x3132333435363738);

    memset(&machine->psg, 0, sizeof(machine->psg));
    machine->psg.tone_period[0] = UINT16_C(0x0111);
    machine->psg.tone_period[1] = UINT16_C(0x0222);
    machine->psg.tone_period[2] = UINT16_C(0x0333);
    machine->psg.tone_elapsed[0] = UINT16_C(1);
    machine->psg.tone_elapsed[1] = UINT16_C(2);
    machine->psg.tone_elapsed[2] = UINT16_C(3);
    machine->psg.attenuation[0] = UINT8_C(1);
    machine->psg.attenuation[1] = UINT8_C(2);
    machine->psg.attenuation[2] = UINT8_C(3);
    machine->psg.attenuation[3] = UINT8_C(4);
    machine->psg.latched_register = UINT8_C(3);
    machine->psg.noise_control = UINT8_C(2);
    machine->psg.noise_lfsr = UINT16_C(0x1234);
    machine->psg.noise_elapsed = UINT16_C(7);
    machine->psg.tone_output[0] = UINT8_C(1);
    machine->psg.tone_output[1] = UINT8_C(0);
    machine->psg.tone_output[2] = UINT8_C(1);
    machine->psg.noise_output = UINT8_C(1);
    machine->psg.divider_phase = UINT8_C(5);
    machine->psg.ready_busy_edges = UINT8_C(9);
    /* 20 ticks into an interval, so a nonzero partial sum is in range. */
    machine->psg.sample_phase = UINT32_C(972345);
    machine->psg.sample_sum = INT32_C(-12345);
    machine->psg.sample_index = UINT64_C(0x1122334455667788);
    machine->psg.audio_samples[0] = INT16_C(111);
    machine->psg.audio_samples[1] = INT16_C(-222);
    machine->psg.audio_samples[2] = INT16_C(333);
    machine->psg.audio_samples[3] = INT16_C(-444);
    machine->psg.block_sample_count = UINT32_C(4);
    machine->psg.block_first_sample_index = UINT64_C(0x0102030405060708);
    machine->psg.block_guest_tick_begin = UINT64_C(0x1112131415161718);
    machine->psg.block_guest_tick_end = UINT64_C(0x2122232425262728);
    machine->psg.block_available = true;

    machine->controller_ports[0].directions =
        (uint8_t)(CV_DIRECTION_NORTH | CV_DIRECTION_EAST);
    machine->controller_ports[0].fire_buttons = (uint8_t)CV_FIRE_LEFT;
    machine->controller_ports[0].keypad_keys = (uint16_t)CV_KEYPAD_5;
    machine->controller_ports[1].directions =
        (uint8_t)(CV_DIRECTION_SOUTH | CV_DIRECTION_WEST);
    machine->controller_ports[1].fire_buttons = (uint8_t)CV_FIRE_RIGHT;
    machine->controller_ports[1].keypad_keys = (uint16_t)CV_KEYPAD_HASH;
    machine->controller_keypad_selected = true;

    memset(machine->ram, UINT8_C(0x3C), sizeof(machine->ram));
    machine->guest_ticks = UINT64_C(0x1122334455667788);
}

static void machine_fill_poison(cv_machine *machine) {
    memset(&machine->cpu, 0xA5, sizeof(machine->cpu));
    memset(machine->ram, 0xA5, sizeof(machine->ram));
    machine->pins = UINT64_C(0xA5A5A5A5A5A5A5A5);
    machine->non_psg_wait = true;
    machine->m1_wait_issued = true;
    machine->bus_cycle_active = true;
    machine->write_serviced = true;
    machine->read_serviced = true;
    machine->read_latch = UINT8_C(0xA5);
    machine->bus_signature = UINT64_C(0xA5A5A5A5A5A5A5A5);
    memset(&machine->vdp, 0xA5, sizeof(machine->vdp));
    memset(&machine->psg, 0xA5, sizeof(machine->psg));
    memset(&machine->controller_ports[0], 0xA5, sizeof(machine->controller_ports[0]));
    memset(&machine->controller_ports[1], 0xA5, sizeof(machine->controller_ports[1]));
    machine->controller_keypad_selected = true;
    machine->guest_ticks = UINT64_C(0xA5A5A5A5A5A5A5A5);
}

#define CV_MACHINE_COMPARE_ONE(type, name, count) \
    do { \
        if (!(skip_output_flags && \
              (strcmp(#name, "has_completed_field") == 0 || \
               strcmp(#name, "block_available") == 0)) && \
            !(skip_vram && strcmp(#name, "vram") == 0)) { \
            size_t cv_i; \
            for (cv_i = 0; cv_i < (size_t)(count); ++cv_i) { \
                if (((const CV_MACHINE_TEST_CTYPE_##type *)&left->name)[cv_i] != \
                    ((const CV_MACHINE_TEST_CTYPE_##type *)&right->name)[cv_i]) { \
                    return 0; \
                } \
            } \
        } \
    } while (0);

static int compare_cpu_fields(const z80_t *left, const z80_t *right,
                              int skip_output_flags, int skip_vram) {
    CV_MACHINE_CPU_FIELDS(CV_MACHINE_COMPARE_ONE)
    return 1;
}

static int compare_bus_fields(const cv_machine *left, const cv_machine *right,
                              int skip_output_flags, int skip_vram) {
    CV_MACHINE_BUS_FIELDS(CV_MACHINE_COMPARE_ONE)
    return 1;
}

static int compare_vdp_fields(const cv_vdp_state *left, const cv_vdp_state *right,
                              int skip_output_flags, int skip_vram) {
    CV_MACHINE_VDP_FIELDS(CV_MACHINE_COMPARE_ONE)
    return 1;
}

static int compare_psg_fields(const cv_psg_state *left, const cv_psg_state *right,
                              int skip_output_flags, int skip_vram) {
    CV_MACHINE_PSG_FIELDS(CV_MACHINE_COMPARE_ONE)
    CV_MACHINE_SAMPLE_SUM_FIELDS(CV_MACHINE_COMPARE_ONE)
    if (memcmp(left->audio_samples, right->audio_samples,
               sizeof(left->audio_samples)) != 0) {
        return 0;
    }
    return 1;
}

static int compare_input_fields(const cv_machine *left, const cv_machine *right,
                                int skip_output_flags, int skip_vram) {
    CV_MACHINE_INPUT_FIELDS(CV_MACHINE_COMPARE_ONE)
    return 1;
}

#undef CV_MACHINE_COMPARE_ONE

static int compare_serialized(const cv_machine *left, const cv_machine *right,
                              int skip_output_flags, int skip_vram) {
    if (!compare_cpu_fields(&left->cpu, &right->cpu, skip_output_flags, skip_vram)) {
        return 0;
    }
    if (memcmp(left->ram, right->ram, (size_t)CV_RAM_SIZE_BYTES) != 0) return 0;
    if (!compare_bus_fields(left, right, skip_output_flags, skip_vram)) return 0;
    if (!compare_vdp_fields(&left->vdp, &right->vdp, skip_output_flags, skip_vram)) {
        return 0;
    }
    if (!compare_psg_fields(&left->psg, &right->psg, skip_output_flags, skip_vram)) {
        return 0;
    }
    if (!compare_input_fields(left, right, skip_output_flags, skip_vram)) return 0;
    return left->guest_ticks == right->guest_ticks;
}

static void mutate_machine_field(void *field, int kind, const char *name) {
    if (kind == CV_MACHINE_TEST_KIND_samples) {
        int16_t *samples = (int16_t *)field;
        samples[0] = (int16_t)(samples[0] ^ INT16_C(0x5A5A));
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_b) {
        bool *flag = (bool *)field;
        *flag = !*flag;
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_mode) {
        cv_vdp_mode *mode = (cv_vdp_mode *)field;
        *mode = (cv_vdp_mode)(((int)*mode + 1) % (CV_VDP_MODE_ILLEGAL + 1));
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_u8) {
        uint8_t *value = (uint8_t *)field;
        if (strcmp(name, "hlx_idx") == 0 || strcmp(name, "im") == 0) {
            *value = (uint8_t)((*value + 1) % 3);
        } else if (strcmp(name, "draw_index") == 0 ||
                   strcmp(name, "completed_index") == 0) {
            *value = (uint8_t)(*value ^ UINT8_C(1));
        } else if (strcmp(name, "attenuation") == 0) {
            *value = (uint8_t)((*value + 1) % 16);
        } else if (strcmp(name, "noise_control") == 0 ||
                   strcmp(name, "latched_register") == 0) {
            *value = (uint8_t)((*value + 1) % 8);
        } else if (strcmp(name, "divider_phase") == 0) {
            *value = (uint8_t)((*value + 1) % 16);
        } else if (strcmp(name, "ready_busy_edges") == 0) {
            *value = (uint8_t)((*value + 1) % 33);
        } else if (strcmp(name, "tone_output") == 0 ||
                   strcmp(name, "noise_output") == 0) {
            *value = (uint8_t)(*value ^ UINT8_C(1));
        } else if (strcmp(name, "directions") == 0) {
            *value = (*value == (uint8_t)(CV_DIRECTION_NORTH | CV_DIRECTION_EAST))
                         ? (uint8_t)(CV_DIRECTION_NORTH | CV_DIRECTION_WEST)
                         : (uint8_t)(CV_DIRECTION_NORTH | CV_DIRECTION_EAST);
        } else if (strcmp(name, "fire_buttons") == 0) {
            *value = (uint8_t)(*value ^ (CV_FIRE_LEFT | CV_FIRE_RIGHT));
        } else {
            *value = (uint8_t)(*value ^ UINT8_C(0xFF));
        }
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_u16) {
        uint16_t *value = (uint16_t *)field;
        if (strcmp(name, "raster_line") == 0 ||
            strcmp(name, "sprite_line_number") == 0) {
            *value = (uint16_t)((*value + 1) % CV_VDP_LINES_PER_FIELD);
        } else if (strcmp(name, "raster_dot") == 0) {
            *value = (uint16_t)((*value + 1) % CV_VDP_DOTS_PER_LINE);
        } else if (strcmp(name, "address") == 0) {
            *value = (uint16_t)((*value + 1) % CV_VDP_VRAM_SIZE);
        } else if (strcmp(name, "mode_latched_line") == 0) {
            *value = (*value == UINT16_MAX)
                         ? UINT16_C(0)
                         : (uint16_t)((*value + 1) % CV_VDP_LINES_PER_FIELD);
        } else if (strcmp(name, "tone_period") == 0) {
            *value = (uint16_t)((*value + 1) % UINT16_C(0x400));
        } else if (strcmp(name, "tone_elapsed") == 0) {
            *value = (uint16_t)((*value + 1) % UINT16_C(1025));
        } else if (strcmp(name, "noise_lfsr") == 0) {
            *value = (uint16_t)((*value + 1) % UINT16_C(0x8000));
        } else if (strcmp(name, "noise_elapsed") == 0) {
            *value = (uint16_t)((*value + 1) % UINT16_C(2049));
        } else if (strcmp(name, "keypad_keys") == 0) {
            *value = (*value == (uint16_t)CV_KEYPAD_5)
                         ? (uint16_t)CV_KEYPAD_0
                         : (uint16_t)CV_KEYPAD_1;
        } else {
            *value = (uint16_t)(*value ^ UINT16_C(0xFFFF));
        }
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_u32) {
        uint32_t *value = (uint32_t *)field;
        if (strcmp(name, "sample_phase") == 0) {
            *value = (*value + 1u) % UINT32_C(3579545);
        } else if (strcmp(name, "block_sample_count") == 0 ||
                   strcmp(name, "sample_sum") == 0) {
            *value = *value + 1u;
        } else {
            *value = *value ^ UINT32_MAX;
        }
        return;
    }
    if (kind == CV_MACHINE_TEST_KIND_u64) {
        uint64_t *value = (uint64_t *)field;
        *value = *value ^ UINT64_MAX;
        return;
    }
}

static int cover_field_list(cv_machine *machine, const cv_machine_field_desc *descs,
                            size_t count, void *base, const uint8_t *base_export,
                            size_t base_length, uint8_t *mutated_export,
                            const char *label) {
    size_t index;

    for (index = 0; index < count; ++index) {
        size_t written = 0;
        machine_fill_sentinels(machine);
        mutate_machine_field((uint8_t *)base + descs[index].offset, descs[index].kind,
                             descs[index].name);
        if (cv_machine_save_state(machine, mutated_export, base_length, &written) !=
                CV_STATUS_OK ||
            written != base_length) {
            fprintf(stderr, "state contract failure: could not export %s field %s\n",
                    label, descs[index].name);
            return 0;
        }
        if (memcmp(base_export, mutated_export, base_length) == 0) {
            fprintf(stderr,
                    "state contract failure: %s field %s is not covered by the envelope\n",
                    label, descs[index].name);
            return 0;
        }
    }
    return 1;
}

static int test_machine_state_inventory(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *buffer = NULL;
    size_t length = 0;
    size_t size = 0;

    REQUIRE(make_machine(&machine), "could not create the inventory machine");
    REQUIRE(cv_machine_get_state_size(machine, &size) == CV_STATUS_OK,
            "the state size query was refused");
    REQUIRE(size == (size_t)143790, "the frozen machine-envelope size changed");
    REQUIRE(export_machine_state(machine, &buffer, &length) &&
                length == (size_t)143790,
            "the exported length did not match the frozen size");
    REQUIRE(read_u32(buffer + 12) == (uint32_t)CV_MACHINE_STATE_BLOCK_COUNT,
            "the header block count is not six");
    REQUIRE(read_u32(buffer + 12) == UINT32_C(6), "the block count literal is not six");

cleanup:
    free(buffer);
    cv_machine_destroy(machine);
    return result;
}

static int test_machine_state_coverage(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *machine = NULL;
    uint8_t *base_export = NULL;
    uint8_t *mutated_export = NULL;
    size_t base_length = 0;
    size_t written = 0;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the coverage fixture");
    REQUIRE(create_fixture_machine(fixture, &machine),
            "could not create the coverage machine");
    machine_fill_sentinels(machine);
    REQUIRE(export_machine_state(machine, &base_export, &base_length),
            "could not export the coverage base");
    mutated_export = (uint8_t *)malloc(base_length);
    REQUIRE(mutated_export != NULL, "could not allocate the coverage buffer");

    REQUIRE(cover_field_list(machine, cpu_field_descs,
                             sizeof(cpu_field_descs) / sizeof(cpu_field_descs[0]),
                             &machine->cpu, base_export, base_length, mutated_export,
                             "CPU"),
            "a CPU field is not covered");
    REQUIRE(cover_field_list(machine, bus_field_descs,
                             sizeof(bus_field_descs) / sizeof(bus_field_descs[0]),
                             machine, base_export, base_length, mutated_export, "bus"),
            "a bus field is not covered");
    REQUIRE(cover_field_list(machine, vdp_field_descs,
                             sizeof(vdp_field_descs) / sizeof(vdp_field_descs[0]),
                             &machine->vdp, base_export, base_length, mutated_export,
                             "VDP"),
            "a VDP field is not covered");
    REQUIRE(cover_field_list(machine, psg_field_descs,
                             sizeof(psg_field_descs) / sizeof(psg_field_descs[0]),
                             &machine->psg, base_export, base_length, mutated_export,
                             "PSG"),
            "a PSG field is not covered");
    REQUIRE(cover_field_list(machine, input_field_descs,
                             sizeof(input_field_descs) / sizeof(input_field_descs[0]),
                             machine, base_export, base_length, mutated_export, "input"),
            "an input field is not covered");

    machine_fill_sentinels(machine);
    machine->ram[0] = (uint8_t)(machine->ram[0] ^ UINT8_C(0xFF));
    REQUIRE(cv_machine_save_state(machine, mutated_export, base_length, &written) ==
                CV_STATUS_OK &&
                written == base_length &&
                memcmp(base_export, mutated_export, base_length) != 0,
            "RAM is not covered by the envelope");

    machine_fill_sentinels(machine);
    machine->guest_ticks = machine->guest_ticks ^ UINT64_MAX;
    REQUIRE(cv_machine_save_state(machine, mutated_export, base_length, &written) ==
                CV_STATUS_OK &&
                written == base_length &&
                memcmp(base_export, mutated_export, base_length) != 0,
            "guest ticks are not covered by the envelope");

cleanup:
    free(fixture);
    free(base_export);
    free(mutated_export);
    cv_machine_destroy(machine);
    return result;
}

static int test_machine_state_poison(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    uint8_t *buffer = NULL;
    size_t length = 0;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the poison fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &destination),
            "could not create the poison machines");
    machine_fill_sentinels(source);
    machine_fill_poison(destination);
    REQUIRE(export_machine_state(source, &buffer, &length),
            "could not export the poison source");
    REQUIRE(cv_machine_load_state(destination, buffer, length) == CV_STATUS_OK,
            "load refused a valid state into a poisoned machine");
    REQUIRE(!destination->vdp.has_completed_field,
            "a successful load left has_completed_field set");
    REQUIRE(!destination->psg.block_available,
            "a successful load left psg.block_available set");
    REQUIRE(compare_serialized(source, destination, 1, 0),
            "a successful load left a poisoned serialized field");
    REQUIRE(destination->guest_ticks == source->guest_ticks,
            "a successful load left poisoned guest ticks");

cleanup:
    free(fixture);
    free(buffer);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_machine_state_reset_completeness(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *loaded = NULL;
    cv_machine *fresh = NULL;
    uint8_t *pre_reset = NULL;
    size_t pre_reset_length = 0;

    REQUIRE(read_fixture(fixture_path, &fixture),
            "could not read the reset-completeness fixture");
    REQUIRE(create_fixture_machine(fixture, &loaded) &&
                create_fixture_machine(fixture, &fresh),
            "could not create the reset-completeness machines");
    machine_fill_sentinels(loaded);
    REQUIRE(export_machine_state(loaded, &pre_reset, &pre_reset_length),
            "could not export the pre-reset state");
    REQUIRE(cv_machine_load_state(loaded, pre_reset, pre_reset_length) == CV_STATUS_OK,
            "could not load the sentinel state");

    memset(loaded->ram, UINT8_C(0x5A), sizeof(loaded->ram));
    memset(fresh->ram, UINT8_C(0x5A), sizeof(fresh->ram));
    memset(loaded->vdp.vram, UINT8_C(0x3C), sizeof(loaded->vdp.vram));
    memset(fresh->vdp.vram, UINT8_C(0x3C), sizeof(fresh->vdp.vram));
    REQUIRE(cv_machine_reset(loaded) == CV_STATUS_OK &&
                cv_machine_reset(fresh) == CV_STATUS_OK,
            "reset was refused");
    REQUIRE(compare_serialized(loaded, fresh, 0, 0),
            "reset did not restore the same machine state as a fresh reset machine");

    REQUIRE(cv_machine_load_state(loaded, pre_reset, pre_reset_length) == CV_STATUS_OK,
            "a pre-reset state did not load after reset");

cleanup:
    free(fixture);
    free(pre_reset);
    cv_machine_destroy(loaded);
    cv_machine_destroy(fresh);
    return result;
}

static int round_trip_machine(cv_machine *source, cv_machine *destination) {
    uint8_t *buffer = NULL;
    size_t length = 0;
    int ok;

    if (!export_machine_state(source, &buffer, &length)) return 0;
    ok = cv_machine_load_state(destination, buffer, length) == CV_STATUS_OK &&
         compare_serialized(source, destination, 1, 0) &&
         source->guest_ticks == destination->guest_ticks;
    free(buffer);
    return ok;
}

static int test_machine_state_precision(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    cv_machine *zero_source = NULL;
    cv_machine *zero_destination = NULL;
    size_t index;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the precision fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &destination),
            "could not create the precision machines");

    machine_fill_sentinels(source);
    source->guest_ticks = UINT64_MAX;
    REQUIRE(round_trip_machine(source, destination),
            "maximum guest ticks and nonzero digests did not round-trip");

    machine_fill_sentinels(source);
    source->vdp.mode_latched_line = UINT16_MAX;
    REQUIRE(round_trip_machine(source, destination),
            "the UINT16_MAX mode-line reset sentinel did not round-trip");

    machine_fill_sentinels(source);
    memset(source->psg.audio_samples, 0, sizeof(source->psg.audio_samples));
    source->psg.block_sample_count = 0;
    REQUIRE(round_trip_machine(source, destination),
            "the empty canonical sample block did not round-trip");

    machine_fill_sentinels(source);
    for (index = 0; index < (size_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE; ++index) {
        source->psg.audio_samples[index] = (int16_t)((index % 512u) - 256);
    }
    source->psg.block_sample_count = (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE;
    REQUIRE(round_trip_machine(source, destination),
            "the full canonical sample block did not round-trip");

    REQUIRE(make_machine(&zero_source) && make_machine(&zero_destination),
            "could not create the no-cartridge precision machines");
    machine_fill_sentinels(zero_source);
    zero_source->cartridge_digest = 0;
    REQUIRE(zero_source->cartridge_kind == CV_CARTRIDGE_NONE &&
                zero_source->cartridge_size == 0,
            "the no-cartridge machine did not start with zero identity");
    REQUIRE(round_trip_machine(zero_source, zero_destination),
            "a zero cartridge digest did not round-trip");

cleanup:
    free(fixture);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    cv_machine_destroy(zero_source);
    cv_machine_destroy(zero_destination);
    return result;
}

static cv_status save_and_load_machine(cv_machine *source, cv_machine *destination) {
    uint8_t *buffer = NULL;
    size_t length = 0;
    cv_status status;

    if (!export_machine_state(source, &buffer, &length)) return (cv_status)255;
    status = cv_machine_load_state(destination, buffer, length);
    free(buffer);
    return status;
}

static int test_machine_state_adjacency(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the adjacency fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &destination),
            "could not create the adjacency machines");

    machine_fill_sentinels(source);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "the sentinel adjacency base was refused");

    /* The decoder's valid step set is exactly 0..CV_Z80_MAX_DECODER_STEP; one
       past the maximum must be refused rather than reaching
       __builtin_unreachable(). */
    source->cpu.step = (uint16_t)CV_Z80_MAX_DECODER_STEP;
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "the maximum decoder step was refused");
    source->cpu.step = (uint16_t)(CV_Z80_MAX_DECODER_STEP + 1);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "a decoder step one past the maximum was not refused");
    source->cpu.step = (uint16_t)CV_Z80_MAX_DECODER_STEP;

    source->vdp.raster_line = UINT16_C(261);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "raster_line 261 was refused");
    source->vdp.raster_line = UINT16_C(262);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "raster_line 262 was not refused");

    source->vdp.raster_line = UINT16_C(0);
    source->vdp.raster_dot = UINT16_C(341);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "raster_dot 341 was refused");
    source->vdp.raster_dot = UINT16_C(342);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "raster_dot 342 was not refused");

    source->vdp.raster_dot = UINT16_C(0);
    source->vdp.address = UINT16_C(16383);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "address 16383 was refused");
    source->vdp.address = UINT16_C(16384);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "address 16384 was not refused");

    source->vdp.address = UINT16_C(0);
    source->vdp.mode_latched_line = UINT16_C(261);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "mode_latched_line 261 was refused");
    source->vdp.mode_latched_line = UINT16_C(262);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "mode_latched_line 262 was not refused");
    source->vdp.mode_latched_line = UINT16_MAX;
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "the UINT16_MAX mode-line reset sentinel was refused");

    source->vdp.mode_latched_line = UINT16_C(0);
    source->vdp.sprite_line_number = UINT16_C(261);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "sprite_line_number 261 was refused");
    source->vdp.sprite_line_number = UINT16_C(262);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "sprite_line_number 262 was not refused");

    source->vdp.sprite_line_number = UINT16_C(0);
    source->vdp.has_completed_field = false;
    source->vdp.draw_index = UINT8_C(0);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "draw_index zero was refused");
    source->vdp.draw_index = UINT8_C(1);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "draw_index one was refused");
    source->vdp.draw_index = UINT8_C(2);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "draw_index two was not refused");

    source->vdp.draw_index = UINT8_C(0);
    source->vdp.completed_index = UINT8_C(0);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "completed_index zero was refused");
    source->vdp.completed_index = UINT8_C(1);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "completed_index one was refused");
    source->vdp.completed_index = UINT8_C(2);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "completed_index two was not refused");

    source->vdp.completed_index = UINT8_C(0);
    source->vdp.draw_index = UINT8_C(1);
    source->vdp.has_completed_field = true;
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "a completed field with distinct buffers was refused");
    source->vdp.draw_index = UINT8_C(0);
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "a completed field with equal buffers was not refused");

    machine_fill_sentinels(source);
    source->psg.block_sample_count = 0;
    memset(source->psg.audio_samples, 0, sizeof(source->psg.audio_samples));
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "block_sample_count zero was refused");
    source->psg.block_sample_count = (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE;
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_OK,
            "block_sample_count at the maximum was refused");
    source->psg.block_sample_count =
        (uint32_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE + 1u;
    REQUIRE(save_and_load_machine(source, destination) == CV_STATUS_STATE_INVALID,
            "block_sample_count one over the maximum was not refused");

cleanup:
    free(fixture);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_machine_state_diagnostic_boundary(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *source = NULL;
    cv_machine *destination = NULL;
    uint8_t *buffer = NULL;
    size_t length = 0;
    cv_advance_result advanced;
    cv_video_status_info status;

    REQUIRE(read_fixture(fixture_path, &fixture),
            "could not read the diagnostic-boundary fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &destination),
            "could not create the diagnostic-boundary machines");

    /* An unsupported mid-field configuration: Text mode with external video.
       Supported content never sets field_refused, so the unsupported mid-field
       diagnostic attribution is outside the supported-content oracle. */
    source->vdp.registers[1] = UINT8_C(0x10);
    source->vdp.registers[0] = UINT8_C(0x01);
    REQUIRE(cv_machine_advance(source, 1000, &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == 1000,
            "could not advance into the unsupported field");
    REQUIRE(source->vdp.field_refused,
            "the unsupported field did not record a refusal");
    REQUIRE(export_machine_state(source, &buffer, &length),
            "could not export the unsupported mid-field state");
    REQUIRE(cv_machine_load_state(destination, buffer, length) == CV_STATUS_OK,
            "load refused a supported-content state with excluded diagnostics");
    REQUIRE(cv_machine_get_video_status(destination, &status) ==
                CV_STATUS_VIDEO_NOT_READY,
            "a loaded machine published a stale completed field");
    REQUIRE(!destination->vdp.field_refused,
            "a load did not reset field_refused to its default");
    REQUIRE(destination->vdp.field_refused_mode == CV_VDP_MODE_GRAPHICS_I,
            "a load did not reset field_refused_mode to its default");
    REQUIRE(destination->vdp.field_refused_reason == CV_VIDEO_REFUSAL_NONE,
            "a load did not reset field_refused_reason to its default");

cleanup:
    free(fixture);
    free(buffer);
    cv_machine_destroy(source);
    cv_machine_destroy(destination);
    return result;
}

static int test_machine_state_identity_and_refusal(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *source = NULL;
    cv_machine *live = NULL;
    uint8_t *valid = NULL;
    uint8_t *candidate = NULL;
    uint8_t *sentinel = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    int16_t pcm[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_advance_result advanced;
    cv_video_frame_info video;
    cv_audio_block_info audio;
    size_t required = 0;
    size_t valid_length = 0;
    size_t size_before = 0;
    size_t size_after = 0;
    size_t out_length = 12345;
    const size_t identity = (size_t)CV_MACHINE_STATE_HEADER_SIZE;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the identity fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &live),
            "could not create the identity machines");
    REQUIRE(cv_machine_advance(source, 60000, &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == 60000,
            "could not advance the identity source");
    REQUIRE(export_machine_state(source, &valid, &valid_length),
            "could not export a valid machine state");
    required = valid_length;
    candidate = (uint8_t *)malloc(required);
    sentinel = (uint8_t *)malloc(required);
    REQUIRE(candidate != NULL && sentinel != NULL,
            "could not allocate the identity buffers");

    memcpy(candidate, valid, required);
    write_u32(candidate + identity + 0, UINT32_C(0));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong profile"),
            "a wrong profile was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u32(candidate + identity + 4, UINT32_C(0));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong boot route"),
            "a wrong boot route was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u32(candidate + identity + 8, UINT32_C(2));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong cartridge kind"),
            "a wrong cartridge kind was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u32(candidate + identity + 12, UINT32_C(1));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong admitted size"),
            "a wrong admitted cartridge size was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u64(candidate + identity + 16,
              read_u64(valid + identity + 16) ^ UINT64_C(1));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong firmware digest"),
            "a wrong firmware digest was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u64(candidate + identity + 24,
              read_u64(valid + identity + 24) ^ UINT64_C(1));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "wrong cartridge digest"),
            "a wrong cartridge digest was not refused as a mismatch");

    memcpy(candidate, valid, required);
    write_u32(candidate + 8, UINT32_C(0));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "schema version zero"),
            "schema version zero was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u32(candidate + 8, UINT32_C(2));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "schema version two"),
            "schema version two was not refused as a mismatch");
    memcpy(candidate, valid, required);
    write_u32(candidate + 8, UINT32_C(0xFFFFFFFF));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_MISMATCH, "schema version all ones"),
            "an all-ones schema version was not refused as a mismatch");

    memcpy(candidate, valid, required);
    candidate[0] = (uint8_t)(candidate[0] ^ UINT8_C(0xFF));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_INVALID, "bad magic"),
            "a corrupted magic was not refused as invalid");
    memcpy(candidate, valid, required);
    write_u32(candidate + 12, UINT32_C(5));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_INVALID, "wrong block count"),
            "a wrong block count was not refused as invalid");
    memcpy(candidate, valid, required);
    write_u32(candidate + 16, read_u32(valid + 16) + UINT32_C(1));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_INVALID, "wrong payload length"),
            "a wrong payload length was not refused as invalid");
    memcpy(candidate, valid, required);
    write_u32(candidate + 20, UINT32_C(1));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_INVALID, "nonzero flags"),
            "nonzero flags were not refused as invalid");
    memcpy(candidate, valid, required);
    candidate[CV_MACHINE_STATE_CRC_OFFSET] =
        (uint8_t)(candidate[CV_MACHINE_STATE_CRC_OFFSET] ^ UINT8_C(0xFF));
    REQUIRE(expect_machine_load_refusal(live, candidate, required,
                                        CV_STATUS_STATE_INVALID, "bad CRC"),
            "a corrupted CRC was not refused as invalid");
    REQUIRE(expect_machine_load_refusal(live, valid, required - 1,
                                        CV_STATUS_STATE_INVALID, "truncated envelope"),
            "a truncated envelope was not refused as invalid");

    REQUIRE(cv_machine_save_state(live, (uint8_t *)live, required, &out_length) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a save buffer aliasing the machine was not refused");
    REQUIRE(cv_machine_load_state(live, (const uint8_t *)live, required) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a load buffer aliasing the machine was not refused");
    REQUIRE(cv_machine_load_state(live, live->cartridge, required) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a load buffer aliasing the cartridge was not refused");

    memset(candidate, UINT8_C(0xA5), required);
    memcpy(sentinel, candidate, required);
    out_length = 12345;
    REQUIRE(cv_machine_save_state(live, candidate, required - 1, &out_length) ==
                CV_STATUS_BUFFER_TOO_SMALL,
            "a one-byte-short save buffer was not refused");
    REQUIRE(memcmp(candidate, sentinel, required) == 0,
            "a short save wrote the destination buffer");
    REQUIRE(out_length == 12345, "a short save wrote out_len");

    REQUIRE(cv_machine_get_state_size(source, &size_before) == CV_STATUS_OK &&
                size_before == required,
            "the state size did not match the saved length");
    REQUIRE(cv_machine_copy_video_frame(source, pixels, CV_VIDEO_PIXEL_BYTES, &video) ==
                CV_STATUS_OK &&
                cv_machine_copy_audio_block(source, pcm, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                            &audio) == CV_STATUS_OK,
            "the source machine did not publish its saved output");
    REQUIRE(cv_machine_get_state_size(source, &size_after) == CV_STATUS_OK &&
                size_after == required,
            "the state size changed after output copies");
    REQUIRE(cv_machine_advance(source, 1, &advanced) == CV_STATUS_OK,
            "could not advance the source by one tick");
    REQUIRE(cv_machine_get_state_size(source, &size_after) == CV_STATUS_OK &&
                size_after == required,
            "the state size changed after an advance");
    REQUIRE(cv_machine_reset(source) == CV_STATUS_OK,
            "could not reset the source machine");
    REQUIRE(cv_machine_get_state_size(source, &size_after) == CV_STATUS_OK &&
                size_after == required,
            "the state size changed after reset");

    REQUIRE(cv_machine_load_state(live, valid, valid_length) == CV_STATUS_OK,
            "load refused a valid state with matching identity");
    REQUIRE(cv_machine_get_state_size(live, &size_after) == CV_STATUS_OK &&
                size_after == required,
            "the state size changed after a save/load cycle");
    REQUIRE(cv_machine_copy_video_frame(live, pixels, CV_VIDEO_PIXEL_BYTES, &video) ==
                CV_STATUS_VIDEO_NOT_READY,
            "a loaded machine published a stale pre-save frame");
    REQUIRE(cv_machine_copy_audio_block(live, pcm, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &audio) == CV_STATUS_AUDIO_NOT_READY,
            "a loaded machine published stale pre-save PCM");

cleanup:
    free(fixture);
    free(valid);
    free(candidate);
    free(sentinel);
    cv_machine_destroy(source);
    cv_machine_destroy(live);
    return result;
}

static int test_machine_state_hostile_matrix(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    uint8_t *firmware = NULL;
    uint8_t *replacement = NULL;
    cv_machine *source = NULL;
    cv_machine *live = NULL;
    cv_machine *destination = NULL;
    cv_machine *normal = NULL;
    uint8_t *valid = NULL;
    uint8_t *candidate = NULL;
    uint8_t *oversized = NULL;
    uint8_t *sentinel = NULL;
    size_t required = 0;
    size_t valid_length = 0;
    size_t out_length = 12345;
    size_t cpu_step_off;
    size_t cpu_hlx_off;
    size_t cpu_prefix_off;
    size_t cpu_im_off;
    size_t cpu_first_length_off;
    size_t vdp_vram_off;
    size_t vdp_address_off;
    size_t vdp_raster_line_off;
    size_t vdp_raster_dot_off;
    size_t vdp_draw_off;
    size_t vdp_completed_off;
    size_t vdp_has_completed_off;
    size_t vdp_frames_off;
    size_t vdp_mode_off;
    size_t vdp_mode_line_off;
    size_t vdp_sprite_line_off;
    size_t vdp_sprite_color_off;
    size_t psg_sample_phase_off;
    size_t psg_samples_off;
    size_t psg_count_off;
    size_t input_dir_off;
    size_t input_fire_off;
    size_t input_keypad_off;
    size_t ram_off;
    const size_t identity = (size_t)CV_MACHINE_STATE_IDENTITY_OFFSET;
    cv_advance_result advanced;

    REQUIRE(read_fixture(fixture_path, &fixture),
            "could not read the hostile-matrix fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &live) &&
                create_fixture_machine(fixture, &destination),
            "could not create the hostile-matrix machines");
    REQUIRE(cv_machine_advance(source, 60000, &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == 60000,
            "could not advance the hostile-matrix source");
    REQUIRE(export_machine_state(source, &valid, &valid_length),
            "could not export the hostile-matrix base state");
    required = valid_length;
    candidate = (uint8_t *)malloc(required);
    oversized = (uint8_t *)malloc(required + 1);
    sentinel = (uint8_t *)malloc(required);
    firmware = (uint8_t *)calloc(CV_FIRMWARE_SIZE_BYTES, 1);
    replacement = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    REQUIRE(candidate != NULL && oversized != NULL && sentinel != NULL &&
                firmware != NULL && replacement != NULL,
            "could not allocate the hostile-matrix buffers");
    memcpy(replacement, fixture, CV_CARTRIDGE_SIZE_BYTES);
    replacement[100] = (uint8_t)(replacement[100] ^ UINT8_C(0xFF));

    cpu_step_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_CPU,
                                              CV_MACHINE_TEST_CPU_STEP_FIELD);
    cpu_hlx_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_CPU,
                                             CV_MACHINE_TEST_CPU_HLX_IDX_FIELD);
    cpu_prefix_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_CPU,
                                                CV_MACHINE_TEST_CPU_PREFIX_ACTIVE_FIELD);
    cpu_im_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_CPU,
                                            CV_MACHINE_TEST_CPU_IM_FIELD);
    cpu_first_length_off = machine_field_length_offset(valid, CV_MACHINE_TEST_BLOCK_CPU, 0);
    ram_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_RAM, 0);
    vdp_vram_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP, 0);
    vdp_address_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP,
                                                 CV_MACHINE_TEST_VDP_ADDRESS_FIELD);
    vdp_raster_line_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_RASTER_LINE_FIELD);
    vdp_raster_dot_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_RASTER_DOT_FIELD);
    vdp_draw_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP,
                                              CV_MACHINE_TEST_VDP_DRAW_INDEX_FIELD);
    vdp_completed_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_COMPLETED_INDEX_FIELD);
    vdp_has_completed_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_HAS_COMPLETED_FIELD);
    vdp_frames_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP,
                                                CV_MACHINE_TEST_VDP_FRAMES_FIELD);
    vdp_mode_off = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP,
                                              CV_MACHINE_TEST_VDP_MODE_LATCHED_FIELD);
    vdp_mode_line_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_MODE_LATCHED_LINE_FIELD);
    vdp_sprite_line_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_SPRITE_LINE_NUMBER_FIELD);
    vdp_sprite_color_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_VDP, CV_MACHINE_TEST_VDP_SPRITE_COLOR_FIELD);
    psg_sample_phase_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_PSG, CV_MACHINE_TEST_PSG_SAMPLE_PHASE_FIELD);
    psg_samples_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_PSG, CV_MACHINE_TEST_PSG_AUDIO_SAMPLES_FIELD);
    psg_count_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_PSG, CV_MACHINE_TEST_PSG_BLOCK_SAMPLE_COUNT_FIELD);
    input_dir_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_INPUT, CV_MACHINE_TEST_INPUT_P0_DIRECTIONS_FIELD);
    input_fire_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_INPUT, CV_MACHINE_TEST_INPUT_P0_FIRE_FIELD);
    input_keypad_off = machine_field_value_offset(
        valid, CV_MACHINE_TEST_BLOCK_INPUT, CV_MACHINE_TEST_INPUT_P0_KEYPAD_FIELD);

    /* Length, magic, header and aliasing refusals. */
    REQUIRE(expect_machine_load_refusal(live, valid, 0, CV_STATUS_STATE_INVALID,
                                        "empty envelope"),
            "an empty envelope was not refused");
    REQUIRE(expect_machine_load_refusal(live, valid, required - 1,
                                        CV_STATUS_STATE_INVALID, "truncated envelope"),
            "a truncated envelope was not refused");
    memcpy(oversized, valid, required);
    oversized[required] = UINT8_C(0);
    REQUIRE(expect_machine_load_refusal(live, oversized, required + 1,
                                        CV_STATUS_STATE_INVALID, "oversized envelope"),
            "an oversized envelope was not refused");
    REQUIRE(expect_byte_flip_refusal(live, valid, required, candidate, 0,
                                     CV_STATUS_STATE_INVALID, 0, "bad magic"),
            "a corrupted magic was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, 12, UINT32_C(5), 4,
                                    CV_STATUS_STATE_INVALID, 1, "wrong block count"),
            "a wrong block count was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, 16,
                                    (uint64_t)read_u32(valid + 16) + 1u, 4,
                                    CV_STATUS_STATE_INVALID, 1, "wrong payload length"),
            "a wrong payload length was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, cpu_first_length_off,
                                    (uint64_t)read_u32(valid + cpu_first_length_off) + 1u, 4,
                                    CV_STATUS_STATE_INVALID, 1, "wrong per-field length"),
            "a wrong per-field length was not refused");
    REQUIRE(expect_byte_flip_refusal(live, valid, required, candidate,
                                     (size_t)CV_MACHINE_STATE_CRC_OFFSET,
                                     CV_STATUS_STATE_INVALID, 0, "wrong CRC"),
            "a wrong CRC was not refused");
    REQUIRE(cv_machine_load_state(NULL, valid, required) == CV_STATUS_INVALID_ARGUMENT,
            "a null machine was not refused");
    REQUIRE(cv_machine_load_state(live, NULL, required) == CV_STATUS_INVALID_ARGUMENT,
            "a null buffer was not refused");
    REQUIRE(cv_machine_load_state(live, (const uint8_t *)live, required) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a buffer aliasing the machine was not refused");
    REQUIRE(cv_machine_load_state(live, live->cartridge, required) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a buffer aliasing the cartridge was not refused");

    /* Semantic field range refusals, each with a corrected CRC so the named
       range check is the cause rather than the checksum. */
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, cpu_prefix_off, 2, 1,
                                    CV_STATUS_STATE_INVALID, 1, "boolean byte of two"),
            "a boolean byte of two was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_draw_off, 2, 1,
                                    CV_STATUS_STATE_INVALID, 1, "draw_index of two"),
            "a draw_index of two was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_completed_off, 2, 1,
                                    CV_STATUS_STATE_INVALID, 1, "completed_index of two"),
            "a completed_index of two was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_mode_off, 5, 1,
                                    CV_STATUS_STATE_INVALID, 1, "mode_latched of five"),
            "a mode_latched of five was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_mode_off, 0xFF, 1,
                                    CV_STATUS_STATE_INVALID, 1, "mode_latched of 0xFF"),
            "a mode_latched of 0xFF was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_raster_line_off,
                                    CV_VDP_LINES_PER_FIELD, 2, CV_STATUS_STATE_INVALID, 1,
                                    "raster_line at the field line count"),
            "raster_line 262 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_raster_dot_off,
                                    CV_VDP_DOTS_PER_LINE, 2, CV_STATUS_STATE_INVALID, 1,
                                    "raster_dot at the line dot count"),
            "raster_dot 342 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_address_off,
                                    CV_VDP_VRAM_SIZE, 2, CV_STATUS_STATE_INVALID, 1,
                                    "address outside VRAM"),
            "address 16384 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_mode_line_off,
                                    CV_VDP_LINES_PER_FIELD, 2, CV_STATUS_STATE_INVALID, 1,
                                    "mode_latched_line at the field line count"),
            "mode_latched_line 262 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_sprite_line_off,
                                    CV_VDP_LINES_PER_FIELD, 2, CV_STATUS_STATE_INVALID, 1,
                                    "sprite_line_number at the field line count"),
            "sprite_line_number 262 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate,
                                    vdp_frames_off + CV_VIDEO_PIXEL_BYTES,
                                    CV_PALETTE_ENTRY_COUNT, 1, CV_STATUS_STATE_INVALID, 1,
                                    "frame color outside the palette"),
            "a frame color of 16 was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, vdp_sprite_color_off,
                                    CV_PALETTE_ENTRY_COUNT, 1, CV_STATUS_STATE_INVALID, 1,
                                    "sprite color outside the palette"),
            "a sprite color of 16 was not refused");
    memcpy(candidate, valid, required);
    candidate[vdp_has_completed_off] = UINT8_C(1);
    candidate[vdp_completed_off] = candidate[vdp_draw_off];
    recompute_envelope_crc(candidate, required);
    REQUIRE(expect_machine_load_refusal(
                live, candidate, required, CV_STATUS_STATE_INVALID,
                "completed field with equal draw and completed indices"),
            "a completed field with equal indices was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, cpu_hlx_off, 3, 1,
                                    CV_STATUS_STATE_INVALID, 1, "CPU hlx_idx of three"),
            "a CPU hlx_idx of three was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, cpu_im_off, 3, 1,
                                    CV_STATUS_STATE_INVALID, 1, "CPU im of three"),
            "a CPU im of three was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, cpu_step_off,
                                    UINT16_C(0xFFFF), 2, CV_STATUS_STATE_INVALID, 1,
                                    "CPU step outside the decoder range"),
            "a CPU step outside the decoder range was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, psg_count_off,
                                    (uint64_t)CV_AUDIO_MAX_SAMPLES_PER_ADVANCE + 1u, 4,
                                    CV_STATUS_STATE_INVALID, 1,
                                    "PSG block_sample_count one over the maximum"),
            "a PSG block_sample_count one over the maximum was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, psg_sample_phase_off,
                                    UINT32_C(3579545), 4, CV_STATUS_STATE_INVALID, 1,
                                    "PSG sample_phase at the clock rate"),
            "a PSG sample_phase at the clock rate was not refused");
    memcpy(candidate, valid, required);
    write_u32(candidate + psg_count_off, UINT32_C(0));
    write_u16(candidate + psg_samples_off, UINT16_C(1));
    recompute_envelope_crc(candidate, required);
    REQUIRE(expect_machine_load_refusal(live, candidate, required, CV_STATUS_STATE_INVALID,
                                        "nonzero PSG sample tail beyond the count"),
            "a nonzero PSG sample tail was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, input_dir_off,
                                    UINT8_C(0x80), 1, CV_STATUS_STATE_INVALID, 1,
                                    "unknown direction bit"),
            "an unknown direction bit was not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, input_dir_off,
                                    (uint64_t)(CV_DIRECTION_NORTH | CV_DIRECTION_SOUTH), 1,
                                    CV_STATUS_STATE_INVALID, 1, "opposite directions"),
            "opposite directions were not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, input_keypad_off,
                                    (uint64_t)(CV_KEYPAD_0 | CV_KEYPAD_1), 2,
                                    CV_STATUS_STATE_INVALID, 1, "multiple keypad keys"),
            "multiple keypad keys were not refused");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, input_fire_off,
                                    UINT8_C(0x80), 1, CV_STATUS_STATE_INVALID, 1,
                                    "unknown fire bit"),
            "an unknown fire bit was not refused");

    /* Schema and identity mismatches. */
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, 8, UINT32_C(0), 4,
                                    CV_STATUS_STATE_MISMATCH, 1, "schema version zero"),
            "schema version zero was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, 8, UINT32_C(2), 4,
                                    CV_STATUS_STATE_MISMATCH, 1, "schema version two"),
            "schema version two was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, 8,
                                    UINT32_C(0xFFFFFFFF), 4, CV_STATUS_STATE_MISMATCH, 1,
                                    "schema version all ones"),
            "an all-ones schema version was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 0,
                                    UINT32_C(0), 4, CV_STATUS_STATE_MISMATCH, 1,
                                    "wrong profile"),
            "a wrong profile was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 4,
                                    UINT32_C(0), 4, CV_STATUS_STATE_MISMATCH, 1,
                                    "wrong boot route"),
            "a wrong boot route was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 8,
                                    UINT32_C(2), 4, CV_STATUS_STATE_MISMATCH, 1,
                                    "wrong cartridge kind"),
            "a wrong cartridge kind was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 12,
                                    UINT32_C(1), 4, CV_STATUS_STATE_MISMATCH, 1,
                                    "wrong admitted cartridge size"),
            "a wrong admitted size was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 16,
                                    read_u64(valid + identity + 16) ^ UINT64_C(1), 8,
                                    CV_STATUS_STATE_MISMATCH, 1, "wrong firmware digest"),
            "a wrong firmware digest was not refused as a mismatch");
    REQUIRE(expect_mutation_refusal(live, valid, required, candidate, identity + 24,
                                    read_u64(valid + identity + 24) ^ UINT64_C(1), 8,
                                    CV_STATUS_STATE_MISMATCH, 1, "wrong cartridge digest"),
            "a wrong cartridge digest was not refused as a mismatch");

    /* Save-boundary controls. */
    memset(candidate, UINT8_C(0xA5), required);
    memcpy(sentinel, candidate, required);
    out_length = 12345;
    REQUIRE(cv_machine_save_state(live, candidate, required - 1, &out_length) ==
                CV_STATUS_BUFFER_TOO_SMALL,
            "a one-byte-short save was not refused");
    REQUIRE(memcmp(candidate, sentinel, required) == 0,
            "a short save wrote the destination buffer");
    REQUIRE(out_length == 12345, "a short save wrote out_len");
    out_length = 0;
    REQUIRE(cv_machine_save_state(live, candidate, required, &out_length) == CV_STATUS_OK &&
                out_length == required,
            "an exact save did not report the required size");

    /* Positive controls: integrity is not authentication, so a recomputed-CRC
       bit flip in guest data is a different valid state by design. */
    REQUIRE(expect_accepted_flip(destination, valid, required, candidate, ram_off + 10,
                                 ram_off, (size_t)CV_RAM_SIZE_BYTES, "RAM bit flip"),
            "a CRC-corrected RAM bit flip was not accepted");
    REQUIRE(expect_accepted_flip(destination, valid, required, candidate, vdp_vram_off + 100,
                                 vdp_vram_off, (size_t)CV_VDP_VRAM_SIZE, "VRAM bit flip"),
            "a CRC-corrected VRAM bit flip was not accepted");
    /* Frame bytes are range-checked color indices, not free guest data. */
    REQUIRE(expect_byte_flip_refusal(live, valid, required, candidate, vdp_frames_off + 100,
                                     CV_STATUS_STATE_INVALID, 1, "frame-pixel bit flip"),
            "a CRC-corrected frame-pixel bit flip was not refused");

    /* A pre-reset state loads after reset; a synthetic-route state is refused
       by a normal-firmware machine; a pre-replacement state is refused after
       the cartridge content changes. */
    REQUIRE(cv_machine_reset(source) == CV_STATUS_OK, "could not reset the source machine");
    REQUIRE(cv_machine_load_state(source, valid, required) == CV_STATUS_OK,
            "a pre-reset state did not load after reset");
    {
        cv_machine_config config;
        config.profile = CV_PROFILE_BASE_NTSC;
        config.boot_route = CV_BOOT_NORMAL_FIRMWARE;
        config.firmware = (cv_byte_span){firmware, CV_FIRMWARE_SIZE_BYTES};
        REQUIRE(cv_machine_create(&config, &normal) == CV_STATUS_OK && normal != NULL,
                "could not create a normal-firmware machine");
        REQUIRE(expect_machine_load_refusal(
                    normal, valid, required, CV_STATUS_STATE_MISMATCH,
                    "synthetic-route state into a normal-firmware machine"),
                "a synthetic-route state was not refused by a normal-firmware machine");
    }
    REQUIRE(cv_machine_load_flat_cartridge(
                source, (cv_byte_span){replacement, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not replace the source cartridge");
    REQUIRE(expect_machine_load_refusal(
                source, valid, required, CV_STATUS_STATE_MISMATCH,
                "pre-replacement state after cartridge replacement"),
            "a pre-replacement state was not refused after replacement");

cleanup:
    free(fixture);
    free(firmware);
    free(replacement);
    free(valid);
    free(candidate);
    free(oversized);
    free(sentinel);
    cv_machine_destroy(source);
    cv_machine_destroy(live);
    cv_machine_destroy(destination);
    cv_machine_destroy(normal);
    return result;
}

/* A state of this shape is what a build before behavior revision 3 could have saved: a
   pending control byte, a stale FS and a scene whose last visited entry is 3. No older
   binary is run. Schema 1 is unchanged; the stored status byte is rewritten by the next
   scanned line, and the pending register write completes from the stored latch.
   The cartridge is zero-filled so the guest cannot disturb the seeded VDP scene. */
static int check_pre_revision_vdp_state_loads(void) {
    int result = 1;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *source = NULL;
    cv_machine *loaded = NULL;
    cv_advance_result advanced;
    unsigned int entry;

    REQUIRE(blank != NULL, "could not allocate the old-state cartridge");
    REQUIRE(create_fixture_machine(blank, &source) && create_fixture_machine(blank, &loaded),
            "could not create the old-state machines");
    source->vdp.registers[0] = 0;
    source->vdp.registers[1] = UINT8_C(0x40);
    source->vdp.registers[2] = UINT8_C(0x16);
    source->vdp.registers[3] = UINT8_C(0xFF);
    source->vdp.registers[4] = UINT8_C(0x08);
    source->vdp.registers[5] = UINT8_C(0xB6); /* SAT base $1B00 */
    source->vdp.registers[6] = UINT8_C(0x02);
    source->vdp.registers[7] = UINT8_C(0x04);
    for (entry = 0; entry < 32; ++entry) {
        source->vdp.vram[UINT16_C(0x1B00) + entry * 4u] =
            entry == 3 ? UINT8_C(0xD0) : UINT8_C(0xC0);
    }
    source->vdp.control_pending = true;
    source->vdp.control_latch = UINT8_C(0x34);
    source->vdp.address = UINT16_C(0x1299);
    source->vdp.status = UINT8_C(0x05); /* stale FS, no flags */

    REQUIRE(save_and_load_machine(source, loaded) == CV_STATUS_OK,
            "old state did not load under schema 1");
    REQUIRE((loaded->vdp.status & UINT8_C(0x1F)) == UINT8_C(0x05) &&
                loaded->vdp.control_pending && loaded->vdp.control_latch == UINT8_C(0x34),
            "old state lost its stored FS on load");
    cv_vdp_write_port(loaded, UINT16_C(0x00A1), UINT8_C(0x87));
    REQUIRE(loaded->vdp.address == UINT16_C(0x0734) &&
                loaded->vdp.registers[7] == UINT8_C(0x34) && !loaded->vdp.control_pending,
            "old state pending register write did not complete from the stored latch");
    REQUIRE(cv_machine_advance(loaded, UINT64_C(229), &advanced) == CV_STATUS_OK &&
                advanced.ticks_advanced == UINT64_C(229) &&
                (loaded->vdp.status & UINT8_C(0x1F)) == UINT8_C(0x03),
            "old state FS was not rewritten by the next scanned line");

cleanup:
    free(blank);
    cv_machine_destroy(source);
    cv_machine_destroy(loaded);
    return result;
}

static int check_extra_fire_state(void) {
    int result = 1;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_machine *source = NULL;
    cv_machine *loaded = NULL;
    cv_controller_inputs inputs;

    REQUIRE(blank != NULL, "could not allocate the extra-button cartridge");
    REQUIRE(create_fixture_machine(blank, &source) && create_fixture_machine(blank, &loaded),
            "could not create the extra-button machines");
    memset(&inputs, 0, sizeof(inputs));
    inputs.ports[0].fire_buttons = CV_FIRE_PURPLE | CV_FIRE_RIGHT;
    inputs.ports[1].fire_buttons = CV_FIRE_BLUE;
    inputs.ports[1].keypad_keys = CV_KEYPAD_0;
    REQUIRE(cv_machine_set_controller_inputs(source, &inputs) == CV_STATUS_OK,
            "extra fire button inputs were refused");
    source->controller_keypad_selected = true;

    REQUIRE(save_and_load_machine(source, loaded) == CV_STATUS_OK,
            "a state holding the extra fire buttons did not load");
    REQUIRE(loaded->controller_ports[0].fire_buttons == (CV_FIRE_PURPLE | CV_FIRE_RIGHT) &&
                loaded->controller_ports[0].keypad_keys == 0 &&
                loaded->controller_ports[1].fire_buttons == CV_FIRE_BLUE &&
                loaded->controller_ports[1].keypad_keys == CV_KEYPAD_0 &&
                loaded->controller_keypad_selected &&
                cv_input_read_port(loaded, UINT16_C(0x00E0)) == UINT8_C(0x38) &&
                cv_input_read_port(loaded, UINT16_C(0x00E2)) == UINT8_C(0x70),
            "restored extra fire buttons read back different bytes");

    source->controller_ports[0].fire_buttons = UINT8_C(0x10);
    REQUIRE(save_and_load_machine(source, loaded) == CV_STATUS_STATE_INVALID,
            "a state holding an undefined fire bit was not refused");
    source->controller_ports[0].fire_buttons = UINT8_C(0x80);
    REQUIRE(save_and_load_machine(source, loaded) == CV_STATUS_STATE_INVALID,
            "a state holding an undefined fire bit was not refused");

cleanup:
    free(blank);
    cv_machine_destroy(source);
    cv_machine_destroy(loaded);
    return result;
}

static int state_guest_emit(uint8_t *cartridge, size_t *position, uint8_t value) {
    if (*position >= CV_CARTRIDGE_SIZE_BYTES) return 0;
    cartridge[(*position)++] = value;
    return 1;
}

static int make_pending_vdp_read_guest(uint8_t **out_cartridge) {
    uint8_t *cartridge = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;

    *out_cartridge = NULL;
    if (cartridge == NULL) return 0;
    /* The saved CPU resumes at $8000 and consumes two data-port reads. */
    if (!state_guest_emit(cartridge, &position, UINT8_C(0xDB)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0xA0)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x32)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x01)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x61)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0xDB)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0xA0)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x32)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x02)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x61)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x3E)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0xD5)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x32)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x1F)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x61)) ||
        !state_guest_emit(cartridge, &position, UINT8_C(0x76))) {
        free(cartridge);
        return 0;
    }
    *out_cartridge = cartridge;
    return 1;
}

static int prepare_pending_vdp_read_guest(const uint8_t *cartridge, cv_machine **out) {
    if (!create_fixture_machine(cartridge, out)) return 0;
    (*out)->vdp.vram[UINT16_C(0x2AC3)] = UINT8_C(0xD7);
    (*out)->vdp.vram[UINT16_C(0x2A11)] = UINT8_C(0x39);
    (*out)->vdp.address = UINT16_C(0x2AC3);
    (*out)->vdp.control_latch = UINT8_C(0xC3);
    (*out)->vdp.control_pending = true;
    (*out)->vdp.read_buffer = UINT8_C(0xA6);
    return 1;
}

static int run_pending_vdp_read_guest(cv_machine *machine, uint8_t results[3]) {
    cv_advance_result advanced;
    if (cv_machine_advance(machine, UINT64_C(10000), &advanced) != CV_STATUS_OK ||
        advanced.ticks_advanced != UINT64_C(10000) ||
        advanced.stop_reason != CV_ADVANCE_BUDGET_EXHAUSTED ||
        cv_machine_peek_ram(machine, UINT16_C(0x6101), &results[0]) != CV_STATUS_OK ||
        cv_machine_peek_ram(machine, UINT16_C(0x6102), &results[1]) != CV_STATUS_OK ||
        cv_machine_peek_ram(machine, UINT16_C(0x611F), &results[2]) != CV_STATUS_OK) {
        return 0;
    }
    return 1;
}

static int check_pending_vdp_state_reconciliation(void) {
    int result = 1;
    uint8_t *cartridge = NULL;
    uint8_t *valid = NULL;
    uint8_t *prior_shape = NULL;
    uint8_t *hostile = NULL;
    size_t valid_length = 0;
    size_t address_offset;
    cv_machine *snapshot = NULL;
    cv_machine *accepted = NULL;
    cv_machine *accepted_control = NULL;
    cv_machine *live = NULL;
    cv_machine *refusal_control = NULL;
    uint8_t accepted_results[3];
    uint8_t accepted_control_results[3];
    uint8_t live_results[3];
    uint8_t refusal_control_results[3];

    REQUIRE(make_pending_vdp_read_guest(&cartridge),
            "could not assemble the bounded pending-address guest");
    REQUIRE(prepare_pending_vdp_read_guest(cartridge, &snapshot) &&
                prepare_pending_vdp_read_guest(cartridge, &accepted) &&
                prepare_pending_vdp_read_guest(cartridge, &accepted_control) &&
                prepare_pending_vdp_read_guest(cartridge, &live) &&
                prepare_pending_vdp_read_guest(cartridge, &refusal_control),
            "could not create matching pending-address guest machines");
    REQUIRE(export_machine_state(snapshot, &valid, &valid_length) && valid_length > 0,
            "could not save the corrected schema 1 pending-address state");
    address_offset = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_VDP,
                                                CV_MACHINE_TEST_VDP_ADDRESS_FIELD);
    prior_shape = (uint8_t *)malloc(valid_length);
    hostile = (uint8_t *)malloc(valid_length);
    REQUIRE(prior_shape != NULL && hostile != NULL,
            "could not allocate the pending-address state variants");

    memcpy(prior_shape, valid, valid_length);
    write_u16(prior_shape + address_offset, UINT16_C(0x2A11));
    recompute_envelope_crc(prior_shape, valid_length);
    REQUIRE(cv_machine_load_state(accepted, prior_shape, valid_length) == CV_STATUS_OK,
            "the checksum-valid previous pending-address shape was refused");
    REQUIRE(prior_shape[address_offset] == UINT8_C(0x11) &&
                prior_shape[address_offset + 1] == UINT8_C(0x2A),
            "the previous representation did not retain address $2A11");

    memcpy(hostile, valid, valid_length);
    write_u16(hostile + address_offset, UINT16_C(0x6AC3));
    recompute_envelope_crc(hostile, valid_length);
    REQUIRE(expect_machine_load_refusal(live, hostile, valid_length, CV_STATUS_STATE_INVALID,
                                        "out-of-range pending VDP address"),
            "out-of-range pending VDP address was not transactionally refused");

    REQUIRE(run_pending_vdp_read_guest(accepted, accepted_results) &&
                run_pending_vdp_read_guest(accepted_control, accepted_control_results),
            "accepted pending-address guest did not complete within 10000 T-states");
    REQUIRE(run_pending_vdp_read_guest(live, live_results) &&
                run_pending_vdp_read_guest(refusal_control, refusal_control_results),
            "refused-load continuation guest did not complete within 10000 T-states");
    REQUIRE(accepted_results[0] == UINT8_C(0xA6) &&
                accepted_results[2] == UINT8_C(0xD5),
            "previous schema 1 guest did not return the old buffer and completion marker");
    if (accepted_results[1] != UINT8_C(0xD7)) {
        fprintf(stderr,
                "state contract failure: previous schema 1 address expected $D7 got $%02X after guest completion\n",
                (unsigned int)accepted_results[1]);
        result = 0;
        goto cleanup;
    }
    REQUIRE(memcmp(accepted_results, accepted_control_results,
                   sizeof(accepted_results)) == 0,
            "previous schema 1 pending shape did not resume the $A6/$D7 guest observations");
    REQUIRE(memcmp(live_results, refusal_control_results, sizeof(live_results)) == 0 &&
                live_results[0] == UINT8_C(0xA6) &&
                live_results[1] == UINT8_C(0xD7) &&
                live_results[2] == UINT8_C(0xD5),
            "a refused malformed state changed the pending guest continuation");

cleanup:
    free(cartridge);
    free(valid);
    free(prior_shape);
    free(hostile);
    cv_machine_destroy(snapshot);
    cv_machine_destroy(accepted);
    cv_machine_destroy(accepted_control);
    cv_machine_destroy(live);
    cv_machine_destroy(refusal_control);
    return result;
}

enum {
    CV_STATE_TRACER_SAVE_TICK = 60000,
    CV_STATE_TRACER_NEXT_TICK = 59472
};

static int test_machine_state_tracer(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    cv_machine *a = NULL;
    cv_machine *b = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    size_t written = 0;
    size_t after_size = 0;
    uint8_t pixels_a[CV_VIDEO_PIXEL_BYTES];
    uint8_t pixels_b[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info_a;
    cv_video_frame_info info_b;
    int16_t pcm_a[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    int16_t pcm_b[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info audio_a;
    cv_audio_block_info audio_b;
    cv_advance_result advanced_a;
    cv_advance_result advanced_b;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the tracer fixture");
    REQUIRE(create_fixture_machine(fixture, &a) && create_fixture_machine(fixture, &b),
            "could not create the tracer machines");
    REQUIRE(cv_machine_advance(a, CV_STATE_TRACER_SAVE_TICK, &advanced_a) == CV_STATUS_OK &&
                advanced_a.ticks_advanced == CV_STATE_TRACER_SAVE_TICK,
            "could not advance the source machine to the named tick");
    REQUIRE(cv_machine_get_state_size(a, &state_size) == CV_STATUS_OK && state_size > 0,
            "the state size was not reported");
    state = (uint8_t *)malloc(state_size);
    REQUIRE(state != NULL, "could not allocate the state buffer");
    REQUIRE(cv_machine_save_state(a, state, state_size, &written) == CV_STATUS_OK &&
                written == state_size,
            "save did not write exactly the reported size");
    REQUIRE(cv_machine_load_state(b, state, written) == CV_STATUS_OK,
            "load refused a state saved from an identical machine");
    memset(pixels_b, UINT8_C(0xA5), sizeof(pixels_b));
    REQUIRE(cv_machine_copy_video_frame(b, pixels_b, CV_VIDEO_PIXEL_BYTES, &info_b) ==
                CV_STATUS_VIDEO_NOT_READY,
            "a loaded machine published a stale pre-save frame");
    REQUIRE(cv_machine_copy_audio_block(b, pcm_b, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &audio_b) == CV_STATUS_AUDIO_NOT_READY,
            "a loaded machine published stale pre-save PCM");
    REQUIRE(cv_machine_get_state_size(a, &after_size) == CV_STATUS_OK &&
                after_size == state_size,
            "the state size changed after an advance and a save");

    REQUIRE(cv_machine_advance(a, CV_STATE_TRACER_NEXT_TICK, &advanced_a) == CV_STATUS_OK &&
                advanced_a.ticks_advanced == CV_STATE_TRACER_NEXT_TICK &&
                cv_machine_advance(b, CV_STATE_TRACER_NEXT_TICK, &advanced_b) == CV_STATUS_OK &&
                advanced_b.ticks_advanced == CV_STATE_TRACER_NEXT_TICK,
            "could not advance both machines to the next field");
    REQUIRE(cv_machine_copy_video_frame(a, pixels_a, CV_VIDEO_PIXEL_BYTES, &info_a) ==
                CV_STATUS_OK &&
                cv_machine_copy_video_frame(b, pixels_b, CV_VIDEO_PIXEL_BYTES, &info_b) ==
                    CV_STATUS_OK,
            "both machines did not publish a next frame");
    REQUIRE(info_a.frame_number == info_b.frame_number &&
                info_a.completed_at_tick == info_b.completed_at_tick &&
                memcmp(pixels_a, pixels_b, CV_VIDEO_PIXEL_BYTES) == 0,
            "the loaded machine's next frame differed from the uninterrupted run");
    REQUIRE(cv_machine_copy_audio_block(a, pcm_a, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                        &audio_a) == CV_STATUS_OK &&
                cv_machine_copy_audio_block(b, pcm_b, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                            &audio_b) == CV_STATUS_OK,
            "both machines did not publish a next PCM block");
    REQUIRE(audio_a.sample_count == audio_b.sample_count &&
                audio_a.first_sample_index == audio_b.first_sample_index &&
                audio_a.guest_tick_begin == audio_b.guest_tick_begin &&
                audio_a.guest_tick_end == audio_b.guest_tick_end &&
                (audio_a.sample_count == 0 ||
                 memcmp(pcm_a, pcm_b,
                        (size_t)audio_a.sample_count * sizeof(int16_t)) == 0),
            "the loaded machine's next PCM block differed from the uninterrupted run");
    REQUIRE(memcmp(a->ram, b->ram, (size_t)CV_RAM_SIZE_BYTES) == 0,
            "the loaded machine's RAM differed from the uninterrupted run");
    REQUIRE(a->guest_ticks == b->guest_ticks,
            "the loaded machine's guest ticks differed from the uninterrupted run");
    REQUIRE(a->vdp.completed_frame_number == b->vdp.completed_frame_number,
            "the loaded machine's frame number differed from the uninterrupted run");

cleanup:
    free(fixture);
    free(state);
    cv_machine_destroy(a);
    cv_machine_destroy(b);
    return result;
}

enum { CV_FLAT_SAVE_PREFIX_BYTES = 68 };

typedef struct flat_save_record {
    size_t cartridge_size;
    size_t state_size;
    uint64_t digest;
    uint8_t prefix[CV_FLAT_SAVE_PREFIX_BYTES];
} flat_save_record;

/* Whole flat-cartridge saves recorded from the core before MegaCart support.
   A mismatch is a core defect: do not re-record these. */
/* FLAT-SAVE-RECORDS-BEGIN */
static const flat_save_record flat_save_records[] = {
    {8192u, 143782u, UINT64_C(0x5be6998b0e27778d),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x01, 0x00, 0x00, 0x00,
      0x06, 0x00, 0x00, 0x00, 0x82, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x60, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xB6, 0xDC, 0x7C, 0x64,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x20, 0x00, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0xE9, 0xAD, 0xAF, 0x9C, 0x24, 0x53, 0x64, 0xD9}},
    {16384u, 143782u, UINT64_C(0x1baeedbc568e3b19),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x01, 0x00, 0x00, 0x00,
      0x06, 0x00, 0x00, 0x00, 0x82, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x60, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xEC, 0xF9, 0x58, 0x66,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x40, 0x00, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0xE9, 0x6C, 0x70, 0x50, 0xD5, 0x26, 0xFF, 0xDB}},
    {24576u, 143782u, UINT64_C(0xbe0bba98b2159586),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x01, 0x00, 0x00, 0x00,
      0x06, 0x00, 0x00, 0x00, 0x82, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x60, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x5A, 0xA4, 0x9C, 0x60,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x60, 0x00, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0x89, 0x6A, 0x83, 0xC5, 0xAA, 0x23, 0x2C, 0xFC}},
    {32768u, 143782u, UINT64_C(0x467b206534daff06),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x01, 0x00, 0x00, 0x00,
      0x06, 0x00, 0x00, 0x00, 0x82, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x60, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x88, 0x49, 0xFB, 0x2C,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x80, 0x00, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0x4F, 0x1F, 0x86, 0x3E, 0x9D, 0x25, 0x45, 0x03}}
};
/* FLAT-SAVE-RECORDS-END */

/* Whole saves in the schema 1 and 2 layout, recorded from the core before PCM
   averaging: a 64 KiB MegaCart guest after CV_STATE_TRACER_SAVE_TICK, and
   av.bin after one advance of 840 ticks. Do not re-record these. */
/* OLD-STATE-RECORDS-BEGIN */
static const flat_save_record old_state_records[] = {
    {65536u, 143787u, UINT64_C(0x6e7c9a73242940b9),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x02, 0x00, 0x00, 0x00,
      0x07, 0x00, 0x00, 0x00, 0x87, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x60, 0xEA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xDD, 0xFD, 0xD4, 0xAD,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x01, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0x85, 0xCC, 0xB8, 0xC2, 0x99, 0x5E, 0x07, 0x0F}},
    {32768u, 143782u, UINT64_C(0x6c5e036788a8df3c),
     {
      0x43, 0x56, 0x4D, 0x53, 0x54, 0x41, 0x30, 0x31, 0x01, 0x00, 0x00, 0x00,
      0x06, 0x00, 0x00, 0x00, 0x82, 0x31, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x48, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x26, 0x06, 0x32, 0xF9,
      0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x80, 0x00, 0x00, 0xBD, 0x86, 0xD9, 0x81, 0xEF, 0xB1, 0x00, 0x1C,
      0x4F, 0x1F, 0x86, 0x3E, 0x9D, 0x25, 0x45, 0x03}}
};
/* OLD-STATE-RECORDS-END */

static uint64_t flat_save_fnv1a64(const uint8_t *data, size_t size) {
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t index;
    for (index = 0; index < size; ++index) {
        hash ^= (uint64_t)data[index];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

/* DI, LD SP,$7FFF, LD A,$5A, LD ($6100),A, HALT over a size-dependent fill. */
static uint8_t *make_flat_save_image(size_t size) {
    static const uint8_t program[] = {0xF3, 0x31, 0xFF, 0x7F, 0x3E, 0x5A,
                                      0x32, 0x00, 0x61, 0x76};
    uint8_t *image = (uint8_t *)malloc(size);
    size_t index;
    if (image == NULL) return NULL;
    for (index = 0; index < size; ++index) {
        image[index] = (uint8_t)((index * 29u + (size >> 10)) & 0xFFu);
    }
    memcpy(image, program, sizeof(program));
    return image;
}

static int create_flat_save_machine(const uint8_t *image, size_t size, cv_machine **out) {
    cv_controller_inputs neutral;
    memset(&neutral, 0, sizeof(neutral));
    return make_machine(out) &&
           cv_machine_load_flat_cartridge(*out, (cv_byte_span){image, size}) == CV_STATUS_OK &&
           cv_machine_set_controller_inputs(*out, &neutral) == CV_STATUS_OK;
}

static void print_flat_save_record(size_t cartridge_size, const uint8_t *state,
                                   size_t state_size) {
    size_t index;
    fprintf(stderr, "observed {%zuu, %zuu, UINT64_C(0x%016llx), {", cartridge_size,
            state_size, (unsigned long long)flat_save_fnv1a64(state, state_size));
    for (index = 0; index < CV_FLAT_SAVE_PREFIX_BYTES; ++index) {
        fprintf(stderr, "%s0x%02X", index == 0 ? "" : ", ", (unsigned int)state[index]);
    }
    fprintf(stderr, "}}\n");
}

/* The partial sum appended to the schema 1 and 2 layout: u32 length, u32. */
enum { CV_STATE_SAMPLE_SUM_BYTES = 8 };

/* Gives the current envelope bytes in buffer another schema and length. */
static void reseal_state(uint8_t *buffer, uint32_t schema, size_t length) {
    write_u32(buffer + 8, schema);
    write_u32(buffer + 16, (uint32_t)(length - (size_t)CV_MACHINE_STATE_HEADER_SIZE));
    recompute_envelope_crc(buffer, length);
}

/* Rewrites a current save as the schema 1 or 2 bytes of the same session. */
static int make_legacy_state(uint8_t *state, size_t *length) {
    const uint32_t schema = read_u32(state + 8);
    if ((schema != 3u && schema != 4u) ||
        read_u32(state + *length - CV_STATE_SAMPLE_SUM_BYTES) != 4u) {
        return 0;
    }
    *length -= CV_STATE_SAMPLE_SUM_BYTES;
    reseal_state(state, schema - 2u, *length);
    return 1;
}

/* Rewrites the saved audio block of an av.bin save as the point-sampling core
   wrote it: one value at each boundary, volume open from tick 193 and the tone
   toggling every 832 ticks. */
static void write_av_point_samples(uint8_t *state) {
    const size_t samples = machine_field_value_offset(
        state, CV_MACHINE_TEST_BLOCK_PSG, CV_MACHINE_TEST_PSG_AUDIO_SAMPLES_FIELD);
    const uint32_t count = read_u32(state + machine_field_value_offset(
        state, CV_MACHINE_TEST_BLOCK_PSG, CV_MACHINE_TEST_PSG_BLOCK_SAMPLE_COUNT_FIELD));
    uint32_t index;
    for (index = 0; index < count; ++index) {
        const uint64_t tick =
            (((uint64_t)index + 1u) * UINT64_C(3579545) + UINT64_C(47999)) /
            UINT64_C(48000);
        int16_t value = 0;
        if (tick >= UINT64_C(193)) {
            value = (tick / UINT64_C(832)) % 2u != 0 ? 4096 : -4096;
        }
        write_u16(state + samples + (size_t)index * 2u, (uint16_t)value);
    }
}

/* The saves must equal the recorded pre-MegaCart bytes, and those bytes (proven
   equal to old saves) must load and continue like the machine that wrote them. */
static int check_flat_save_bytes_unchanged(const char *fixture_path) {
    int result = 1;
    int mismatched = 0;
    uint8_t *fixture = NULL;
    uint8_t *built = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    cv_machine *source = NULL;
    cv_machine *restored = NULL;
    static uint8_t pixels_a[CV_VIDEO_PIXEL_BYTES];
    static uint8_t pixels_b[CV_VIDEO_PIXEL_BYTES];
    static int16_t pcm_a[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    static int16_t pcm_b[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_video_frame_info info_a;
    cv_video_frame_info info_b;
    cv_audio_block_info audio_a;
    cv_audio_block_info audio_b;
    cv_advance_result advanced;
    size_t index;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the flat save fixture");
    for (index = 0; index < sizeof(flat_save_records) / sizeof(flat_save_records[0]);
         ++index) {
        const flat_save_record *record = &flat_save_records[index];
        const uint8_t *image = fixture;

        if (record->cartridge_size != CV_CARTRIDGE_SIZE_BYTES) {
            built = make_flat_save_image(record->cartridge_size);
            REQUIRE(built != NULL, "could not allocate a flat save image");
            image = built;
        }
        REQUIRE(create_flat_save_machine(image, record->cartridge_size, &source) &&
                    create_flat_save_machine(image, record->cartridge_size, &restored),
                "could not create the flat save machines");
        REQUIRE(cv_machine_advance(source, CV_STATE_TRACER_SAVE_TICK, &advanced) ==
                    CV_STATUS_OK,
                "could not advance a flat save machine");
        REQUIRE(export_machine_state(source, &state, &state_size) &&
                    state_size == record->state_size + CV_STATE_SAMPLE_SUM_BYTES,
                "could not save a flat session");
        /* Only av.bin makes sound; the other three blocks are silent. */
        if (record->cartridge_size == CV_CARTRIDGE_SIZE_BYTES) write_av_point_samples(state);
        REQUIRE(make_legacy_state(state, &state_size), "a flat save was not schema 3");
        if (state_size != record->state_size ||
            flat_save_fnv1a64(state, state_size) != record->digest ||
            memcmp(state, record->prefix, CV_FLAT_SAVE_PREFIX_BYTES) != 0) {
            print_flat_save_record(record->cartridge_size, state, state_size);
            mismatched = 1;
        } else {
            REQUIRE(cv_machine_load_state(restored, state, state_size) == CV_STATUS_OK,
                    "recorded flat save bytes did not load");
            REQUIRE(cv_machine_advance(source, CV_STATE_TRACER_NEXT_TICK, &advanced) ==
                            CV_STATUS_OK &&
                        cv_machine_advance(restored, CV_STATE_TRACER_NEXT_TICK, &advanced) ==
                            CV_STATUS_OK,
                    "could not continue the flat save machines");
            REQUIRE(memcmp(source->ram, restored->ram, sizeof(source->ram)) == 0,
                    "restored flat RAM differed");
            REQUIRE(cv_machine_copy_video_frame(source, pixels_a, sizeof(pixels_a),
                                                &info_a) == CV_STATUS_OK &&
                        cv_machine_copy_video_frame(restored, pixels_b, sizeof(pixels_b),
                                                    &info_b) == CV_STATUS_OK &&
                        memcmp(pixels_a, pixels_b, sizeof(pixels_a)) == 0,
                    "restored flat frame differed");
            REQUIRE(cv_machine_copy_audio_block(source, pcm_a,
                                                CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                                &audio_a) == CV_STATUS_OK &&
                        cv_machine_copy_audio_block(restored, pcm_b,
                                                    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                                    &audio_b) == CV_STATUS_OK &&
                        audio_a.sample_count == audio_b.sample_count &&
                        memcmp(pcm_a, pcm_b,
                               (size_t)audio_a.sample_count * sizeof(int16_t)) == 0,
                    "restored flat PCM differed");
        }
        free(built);
        free(state);
        built = NULL;
        state = NULL;
        cv_machine_destroy(source);
        cv_machine_destroy(restored);
        source = NULL;
        restored = NULL;
    }
    REQUIRE(!mismatched, "flat cartridge save bytes differ from the recorded core");

cleanup:
    free(fixture);
    free(built);
    free(state);
    cv_machine_destroy(source);
    cv_machine_destroy(restored);
    return result;
}

static uint8_t *make_megacart_state_image(size_t size);
static int create_megacart_machine(const uint8_t *image, size_t size, cv_machine **out);

enum { CV_STATE_OLD_MID_INTERVAL_TICK = 840 };

/* Continues an uninterrupted av.bin machine and one restored at tick 840. The
   first block sample covers ticks 822..895 across the tone toggle at 832:
   10 low and 64 high of 74 ticks is 2988. A legacy state holds no partial sum,
   so its first sample is the level at the save, 4096; later samples match. */
static int check_mid_interval_continuation(cv_machine *source, cv_machine *restored,
                                           int16_t first_restored) {
    static int16_t pcm_a[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    static int16_t pcm_b[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    cv_audio_block_info audio_a;
    cv_audio_block_info audio_b;
    cv_advance_result advanced;

    return cv_machine_advance(source, CV_STATE_TRACER_NEXT_TICK, &advanced) == CV_STATUS_OK &&
           cv_machine_advance(restored, CV_STATE_TRACER_NEXT_TICK, &advanced) == CV_STATUS_OK &&
           cv_machine_copy_audio_block(source, pcm_a, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                       &audio_a) == CV_STATUS_OK &&
           cv_machine_copy_audio_block(restored, pcm_b, CV_AUDIO_MAX_SAMPLES_PER_ADVANCE,
                                       &audio_b) == CV_STATUS_OK &&
           audio_a.first_sample_index == 11 && audio_b.first_sample_index == 11 &&
           audio_a.sample_count == audio_b.sample_count && audio_a.sample_count > 1 &&
           pcm_a[0] == 2988 && pcm_b[0] == first_restored &&
           memcmp(pcm_a + 1, pcm_b + 1,
                  (size_t)(audio_a.sample_count - 1u) * sizeof(int16_t)) == 0;
}

static int check_old_state_bytes_unchanged(const char *fixture_path) {
    int result = 1;
    int mismatched = 0;
    uint8_t *fixture = NULL;
    uint8_t *image = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    cv_machine *source = NULL;
    cv_machine *restored = NULL;
    cv_advance_result advanced;
    size_t index;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the old-state fixture");
    image = make_megacart_state_image(CV_MEGACART_SIZE_64K_BYTES);
    REQUIRE(image != NULL, "could not allocate the old-state MegaCart image");
    for (index = 0; index < 2u; ++index) {
        const flat_save_record *record = &old_state_records[index];
        if (index == 0u) {
            REQUIRE(create_megacart_machine(image, record->cartridge_size, &source) &&
                        create_megacart_machine(image, record->cartridge_size, &restored) &&
                        cv_machine_advance(source, CV_STATE_TRACER_SAVE_TICK, &advanced) ==
                            CV_STATUS_OK,
                    "could not run the old-state MegaCart guest");
        } else {
            REQUIRE(create_fixture_machine(fixture, &source) &&
                        create_fixture_machine(fixture, &restored) &&
                        cv_machine_advance(source, CV_STATE_OLD_MID_INTERVAL_TICK,
                                           &advanced) == CV_STATUS_OK,
                    "could not run the old-state av.bin guest");
        }
        REQUIRE(export_machine_state(source, &state, &state_size) &&
                    state_size == record->state_size + CV_STATE_SAMPLE_SUM_BYTES,
                "could not save an old-state session");
        if (index == 1u) write_av_point_samples(state);
        REQUIRE(make_legacy_state(state, &state_size), "a save was not a current schema");
        if (flat_save_fnv1a64(state, state_size) != record->digest ||
            memcmp(state, record->prefix, CV_FLAT_SAVE_PREFIX_BYTES) != 0) {
            print_flat_save_record(record->cartridge_size, state, state_size);
            mismatched = 1;
        } else {
            REQUIRE(cv_machine_load_state(restored, state, state_size) == CV_STATUS_OK,
                    "recorded old-schema bytes did not load");
            if (index == 0u) {
                REQUIRE(cv_machine_advance(source, CV_STATE_TRACER_NEXT_TICK, &advanced) ==
                                CV_STATUS_OK &&
                            cv_machine_advance(restored, CV_STATE_TRACER_NEXT_TICK,
                                               &advanced) == CV_STATUS_OK &&
                            memcmp(source->ram, restored->ram, sizeof(source->ram)) == 0 &&
                            source->cartridge_bank == restored->cartridge_bank &&
                            memcmp(source->psg.audio_samples, restored->psg.audio_samples,
                                   sizeof(source->psg.audio_samples)) == 0,
                        "an old MegaCart state did not continue like its writer");
            } else {
                REQUIRE(check_mid_interval_continuation(source, restored, 4096),
                        "an old mid-interval state did not follow the legacy rule");
                /* The current schema carries the sum and restores exactly. */
                free(state);
                state = NULL;
                cv_machine_destroy(source);
                source = NULL;
                REQUIRE(create_fixture_machine(fixture, &source) &&
                            cv_machine_advance(source, CV_STATE_OLD_MID_INTERVAL_TICK,
                                               &advanced) == CV_STATUS_OK &&
                            export_machine_state(source, &state, &state_size) &&
                            cv_machine_load_state(restored, state, state_size) ==
                                CV_STATUS_OK &&
                            check_mid_interval_continuation(source, restored, 2988),
                        "a mid-interval save did not continue sample for sample");
            }
        }
        free(state);
        state = NULL;
        cv_machine_destroy(source);
        cv_machine_destroy(restored);
        source = NULL;
        restored = NULL;
    }
    REQUIRE(!mismatched, "old-schema save bytes differ from the recorded core");

cleanup:
    free(fixture);
    free(image);
    free(state);
    cv_machine_destroy(source);
    cv_machine_destroy(restored);
    return result;
}

/* Every accepted (schema, length) pair of a flat session, and the partial sum's
   bound of 16384 per tick of the unfinished interval. */
static int check_state_schemas_and_partial_sum(const char *fixture_path) {
    int result = 1;
    uint8_t *fixture = NULL;
    uint8_t *valid = NULL;
    uint8_t *candidate = NULL;
    size_t length = 0;
    size_t phase_offset;
    cv_machine *source = NULL;
    cv_machine *live = NULL;
    cv_machine *destination = NULL;
    cv_advance_result advanced;
    size_t index;

    REQUIRE(read_fixture(fixture_path, &fixture), "could not read the schema fixture");
    REQUIRE(create_fixture_machine(fixture, &source) &&
                create_fixture_machine(fixture, &live) &&
                create_fixture_machine(fixture, &destination) &&
                cv_machine_advance(source, CV_STATE_OLD_MID_INTERVAL_TICK, &advanced) ==
                    CV_STATUS_OK &&
                export_machine_state(source, &valid, &length) && read_u32(valid + 8) == 3u,
            "could not prepare a schema 3 state");
    candidate = (uint8_t *)malloc(length);
    REQUIRE(candidate != NULL, "could not allocate the schema candidate");

    {
        const struct {
            uint32_t schema;
            size_t dropped;
            cv_status expected;
        } pairs[] = {
            {3u, 0, CV_STATUS_OK},
            {1u, CV_STATE_SAMPLE_SUM_BYTES, CV_STATUS_OK},
            {1u, 0, CV_STATUS_STATE_INVALID},
            {3u, CV_STATE_SAMPLE_SUM_BYTES, CV_STATUS_STATE_INVALID},
            {2u, 0, CV_STATUS_STATE_MISMATCH},
            {2u, CV_STATE_SAMPLE_SUM_BYTES, CV_STATUS_STATE_MISMATCH},
            {4u, 0, CV_STATUS_STATE_MISMATCH},
            {4u, CV_STATE_SAMPLE_SUM_BYTES, CV_STATUS_STATE_MISMATCH},
            {0u, 0, CV_STATUS_STATE_MISMATCH},
            {5u, 0, CV_STATUS_STATE_MISMATCH},
            {UINT32_MAX, 0, CV_STATUS_STATE_MISMATCH},
        };
        for (index = 0; index < sizeof(pairs) / sizeof(pairs[0]); ++index) {
            memcpy(candidate, valid, length);
            reseal_state(candidate, pairs[index].schema, length - pairs[index].dropped);
            if (pairs[index].expected == CV_STATUS_OK) {
                REQUIRE(cv_machine_load_state(destination, candidate,
                                              length - pairs[index].dropped) == CV_STATUS_OK,
                        "an accepted schema and length pair was refused");
            } else {
                REQUIRE(expect_machine_load_refusal(live, candidate,
                                                    length - pairs[index].dropped,
                                                    pairs[index].expected,
                                                    "a wrong schema and length pair"),
                        "a wrong schema and length pair was not refused");
            }
        }
    }

    phase_offset = machine_field_value_offset(valid, CV_MACHINE_TEST_BLOCK_PSG,
                                              CV_MACHINE_TEST_PSG_SAMPLE_PHASE_FIELD);
    {
        /* 960000 is 20 ticks into an interval: the bound is 327680. */
        const struct {
            uint32_t phase;
            int32_t sum;
            cv_status expected;
        } sums[] = {
            {960000u, 327680, CV_STATUS_OK},
            {960000u, -327680, CV_STATUS_OK},
            {960000u, 327681, CV_STATUS_STATE_INVALID},
            {960000u, -327681, CV_STATUS_STATE_INVALID},
            {960000u, INT32_MAX, CV_STATUS_STATE_INVALID},
            {960000u, INT32_MIN, CV_STATUS_STATE_INVALID},
            {47999u, 0, CV_STATUS_OK},
            {47999u, 1, CV_STATUS_STATE_INVALID},
            {47999u, -1, CV_STATUS_STATE_INVALID},
        };
        for (index = 0; index < sizeof(sums) / sizeof(sums[0]); ++index) {
            memcpy(candidate, valid, length);
            write_u32(candidate + phase_offset, sums[index].phase);
            write_u32(candidate + length - 4u, (uint32_t)sums[index].sum);
            recompute_envelope_crc(candidate, length);
            if (sums[index].expected == CV_STATUS_OK) {
                REQUIRE(cv_machine_load_state(destination, candidate, length) ==
                                CV_STATUS_OK &&
                            destination->psg.sample_sum == sums[index].sum,
                        "a partial sum inside its bound was refused");
            } else {
                REQUIRE(expect_machine_load_refusal(live, candidate, length,
                                                    sums[index].expected,
                                                    "a partial sum outside its bound"),
                        "a partial sum outside its bound was not refused");
            }
        }
    }
    memcpy(candidate, valid, length);
    write_u32(candidate + length - CV_STATE_SAMPLE_SUM_BYTES, 5u);
    recompute_envelope_crc(candidate, length);
    REQUIRE(expect_machine_load_refusal(live, candidate, length, CV_STATUS_STATE_INVALID,
                                        "a partial-sum field length of 5"),
            "a wrong partial-sum field length was not refused");

cleanup:
    free(fixture);
    free(valid);
    free(candidate);
    cv_machine_destroy(source);
    cv_machine_destroy(live);
    cv_machine_destroy(destination);
    return result;
}

/* A MegaCart guest in the last bank: select bank 2, store 1 at $6100, delay,
   then read $F000 from the selected window into $6101. Offset $3000 of every
   bank holds a byte unique to that bank. */
static uint8_t megacart_state_byte(size_t bank) {
    return (uint8_t)(0x40u + bank);
}

static uint8_t *make_megacart_state_image(size_t size) {
    static const uint8_t program[] = {
        0xF3, 0x31, 0xFF, 0x7F,             /* DI; LD SP,$7FFF */
        0x3A, 0xC2, 0xFF,                   /* LD A,($FFC2): select bank 2 */
        0x3E, 0x01, 0x32, 0x00, 0x61,       /* LD A,1; LD ($6100),A */
        0x06, 0x00, 0x10, 0xFE,             /* LD B,0; DJNZ $ */
        0x3A, 0x00, 0xF0, 0x32, 0x01, 0x61, /* LD A,($F000); LD ($6101),A */
        0x3E, 0xD5, 0x32, 0x1F, 0x61, 0x76  /* LD A,$D5; LD ($611F),A; HALT */
    };
    const size_t banks = size / CV_MEGACART_BANK_SIZE_BYTES;
    uint8_t *image = (uint8_t *)calloc(size, 1);
    size_t bank;
    if (image == NULL) return NULL;
    for (bank = 0; bank < banks; ++bank) {
        image[bank * CV_MEGACART_BANK_SIZE_BYTES + 0x3000u] = megacart_state_byte(bank);
    }
    memcpy(image + (banks - 1u) * CV_MEGACART_BANK_SIZE_BYTES, program, sizeof(program));
    return image;
}

static int create_megacart_machine(const uint8_t *image, size_t size, cv_machine **out) {
    cv_controller_inputs neutral;
    memset(&neutral, 0, sizeof(neutral));
    return make_machine(out) &&
           cv_machine_load_megacart(*out, (cv_byte_span){image, size}) == CV_STATUS_OK &&
           cv_machine_set_controller_inputs(*out, &neutral) == CV_STATUS_OK;
}

static int advance_to_ram_value(cv_machine *machine, uint16_t address, uint8_t value) {
    cv_advance_result advanced;
    uint8_t seen = 0;
    unsigned int step;
    for (step = 0; step < 2000u; ++step) {
        if (cv_machine_peek_ram(machine, address, &seen) != CV_STATUS_OK) return 0;
        if (seen == value) return 1;
        if (cv_machine_advance(machine, 100u, &advanced) != CV_STATUS_OK) return 0;
    }
    return 0;
}

static int check_megacart_state_tracer(void) {
    int result = 1;
    uint8_t *image = NULL;
    uint8_t *state = NULL;
    size_t state_size = 0;
    cv_machine *source = NULL;
    cv_machine *restored = NULL;
    uint8_t source_byte = 0;
    uint8_t restored_byte = 0;

    image = make_megacart_state_image(CV_MEGACART_SIZE_64K_BYTES);
    REQUIRE(image != NULL, "could not allocate the MegaCart state image");
    REQUIRE(create_megacart_machine(image, CV_MEGACART_SIZE_64K_BYTES, &source) &&
                create_megacart_machine(image, CV_MEGACART_SIZE_64K_BYTES, &restored),
            "could not create the MegaCart state machines");
    REQUIRE(advance_to_ram_value(source, UINT16_C(0x6100), UINT8_C(1)),
            "the MegaCart guest did not select its bank");
    REQUIRE(export_machine_state(source, &state, &state_size) &&
                state_size ==
                    flat_save_records[0].state_size + CV_STATE_SAMPLE_SUM_BYTES + 5u,
            "a MegaCart save was not 5 bytes longer than a flat save");
    REQUIRE(cv_machine_load_state(restored, state, state_size) == CV_STATUS_OK,
            "a MegaCart save did not load into a fresh matching machine");
    REQUIRE(advance_to_ram_value(source, UINT16_C(0x611F), UINT8_C(0xD5)) &&
                advance_to_ram_value(restored, UINT16_C(0x611F), UINT8_C(0xD5)),
            "a MegaCart guest did not complete");
    REQUIRE(cv_machine_peek_ram(source, UINT16_C(0x6101), &source_byte) == CV_STATUS_OK &&
                source_byte == megacart_state_byte(2),
            "the uninterrupted MegaCart guest did not read bank 2");
    REQUIRE(cv_machine_peek_ram(restored, UINT16_C(0x6101), &restored_byte) == CV_STATUS_OK &&
                restored_byte == megacart_state_byte(2),
            "megacart restore did not resume in the saved bank");

cleanup:
    free(image);
    free(state);
    cv_machine_destroy(source);
    cv_machine_destroy(restored);
    return result;
}

/* Restore and refusal checks for one MegaCart size. The bank byte precedes the
   8-byte partial-sum field; its u32 length precedes it. */
static int check_megacart_state_size(size_t size, size_t other_size) {
    int result = 1;
    const size_t banks = size / CV_MEGACART_BANK_SIZE_BYTES;
    uint8_t *image = NULL;
    uint8_t *changed_image = NULL;
    uint8_t *other_image = NULL;
    uint8_t *flat_image = NULL;
    uint8_t *valid = NULL;
    uint8_t *again = NULL;
    uint8_t *foreign = NULL;
    uint8_t *flat = NULL;
    uint8_t *candidate = NULL;
    size_t length = 0;
    size_t again_length = 0;
    size_t foreign_length = 0;
    size_t flat_length = 0;
    size_t reported = 0;
    size_t initial = 0;
    cv_machine *source = NULL;
    cv_machine *live = NULL;
    cv_machine *changed = NULL;
    cv_machine *other = NULL;
    cv_machine *flat_live = NULL;
    cv_machine *empty = NULL;

    image = make_megacart_state_image(size);
    changed_image = make_megacart_state_image(size);
    other_image = make_megacart_state_image(other_size);
    flat_image = make_flat_save_image(CV_CARTRIDGE_SIZE_8K_BYTES);
    REQUIRE(image != NULL && changed_image != NULL && other_image != NULL &&
                flat_image != NULL,
            "could not allocate the MegaCart refusal images");
    REQUIRE(create_megacart_machine(image, size, &source) &&
                create_megacart_machine(image, size, &live) &&
                create_megacart_machine(other_image, other_size, &other) &&
                create_flat_save_machine(flat_image, CV_CARTRIDGE_SIZE_8K_BYTES,
                                         &flat_live) &&
                make_machine(&empty),
            "could not create the MegaCart refusal machines");

    REQUIRE(cv_machine_get_state_size(source, &initial) == CV_STATUS_OK,
            "the MegaCart state size was not reported");

    /* A host that sized its buffer before loading the MegaCart is 5 bytes
       short. The buffer is exactly that size so a sanitizer sees an overrun. */
    REQUIRE(cv_machine_get_state_size(empty, &reported) == CV_STATUS_OK &&
                reported == initial - 5u,
            "a session without a MegaCart was not 5 bytes smaller");
    candidate = (uint8_t *)malloc(reported);
    REQUIRE(candidate != NULL, "could not allocate a short save buffer");
    memset(candidate, 0xA5, initial - 5u);
    reported = 12345;
    REQUIRE(cv_machine_save_state(source, candidate, initial - 5u, &reported) ==
                    CV_STATUS_BUFFER_TOO_SMALL &&
                reported == 12345 && candidate[0] == 0xA5 &&
                candidate[initial - 6u] == 0xA5,
            "a flat-sized buffer was not refused for a MegaCart save");
    free(candidate);
    candidate = NULL;

    /* Buffers inside the last bank alias the image too. */
    reported = 12345;
    if (size >= initial) {
        REQUIRE(cv_machine_save_state(live, live->cartridge + size - initial, initial,
                                      &reported) == CV_STATUS_INVALID_ARGUMENT &&
                    reported == 12345,
                "a save buffer filling the end of the image was not refused");
        REQUIRE(expect_machine_load_refusal(live, live->cartridge + size - initial, initial,
                                            CV_STATUS_INVALID_ARGUMENT,
                                            "a load buffer filling the end of the image"),
                "a load buffer filling the end of the image was not refused");
    }
    REQUIRE(cv_machine_save_state(live, live->cartridge + size - 1u, 1u, &reported) ==
                    CV_STATUS_INVALID_ARGUMENT &&
                reported == 12345,
            "a save buffer at the last image byte was not refused");
    REQUIRE(expect_machine_load_refusal(live, live->cartridge + size - 1u, 1u,
                                        CV_STATUS_INVALID_ARGUMENT,
                                        "a load buffer at the last image byte"),
            "a load buffer at the last image byte was not refused");
    REQUIRE(memcmp(live->cartridge, image, size) == 0,
            "an aliasing refusal changed the image");

    REQUIRE(advance_to_ram_value(source, UINT16_C(0x6100), UINT8_C(1)) &&
                source->cartridge_bank == 2,
            "the refusal source did not select bank 2");
    REQUIRE(cv_machine_get_state_size(source, &reported) == CV_STATUS_OK &&
                reported == initial,
            "a bank switch changed the MegaCart state size");
    REQUIRE(export_machine_state(source, &valid, &length) && length == initial &&
                valid[length - 9u] == 2,
            "the MegaCart save did not end in the selected bank");
    REQUIRE(cv_machine_reset(source) == CV_STATUS_OK &&
                cv_machine_get_state_size(source, &reported) == CV_STATUS_OK &&
                reported == initial,
            "a reset changed the MegaCart state size");

    /* Restore into a machine parked elsewhere, then the highest bank. */
    live->cartridge_bank = (uint8_t)(banks - 1u);
    REQUIRE(cv_machine_load_state(live, valid, length) == CV_STATUS_OK &&
                live->cartridge_bank == 2,
            "a restore did not replace the parked bank");
    REQUIRE(export_machine_state(live, &again, &again_length) && again_length == length &&
                again[length - 9u] == 2,
            "the re-save did not carry the restored bank");
    free(again);
    again = NULL;
    source->cartridge_bank = (uint8_t)(banks - 1u);
    REQUIRE(export_machine_state(source, &again, &again_length) &&
                cv_machine_load_state(live, again, again_length) == CV_STATUS_OK &&
                live->cartridge_bank == (uint8_t)(banks - 1u),
            "the highest bank did not restore");

    live->cartridge_bank = 1;
    REQUIRE(export_machine_state(flat_live, &flat, &flat_length),
            "could not save the flat session");
    REQUIRE(expect_machine_load_refusal(live, flat, flat_length, CV_STATUS_STATE_MISMATCH,
                                        "a flat state into a MegaCart session") &&
                expect_machine_load_refusal(flat_live, valid, length,
                                            CV_STATUS_STATE_MISMATCH,
                                            "a MegaCart state into a flat session") &&
                expect_machine_load_refusal(empty, valid, length, CV_STATUS_STATE_MISMATCH,
                                            "a MegaCart state into an empty session"),
            "a cross-kind state was not refused");
    /* Every part of the image is identity: first, middle and last byte. */
    {
        const size_t changed_offsets[] = {0u, size / 2u, size - 1u};
        size_t index;
        for (index = 0; index < 3u; ++index) {
            changed_image[changed_offsets[index]] ^= UINT8_C(1);
            REQUIRE(create_megacart_machine(changed_image, size, &changed) &&
                        export_machine_state(changed, &foreign, &foreign_length) &&
                        expect_machine_load_refusal(live, foreign, foreign_length,
                                                    CV_STATUS_STATE_MISMATCH,
                                                    "a state from a one-byte-different image"),
                    "a foreign image state was not refused");
            changed_image[changed_offsets[index]] ^= UINT8_C(1);
            cv_machine_destroy(changed);
            changed = NULL;
            free(foreign);
            foreign = NULL;
        }
    }
    REQUIRE(export_machine_state(other, &foreign, &foreign_length) &&
                expect_machine_load_refusal(live, foreign, foreign_length,
                                            CV_STATUS_STATE_MISMATCH,
                                            "a state from another MegaCart size"),
            "another size's state was not refused");

    candidate = (uint8_t *)calloc(length + 1u, 1);
    REQUIRE(candidate != NULL, "could not allocate a hostile MegaCart state");
#define MEGACART_REFUSE(offset, value, reseal, bytes, expected, message)          \
    do {                                                                          \
        memcpy(candidate, valid, length);                                         \
        candidate[(offset)] = (uint8_t)(value);                                   \
        if (reseal) recompute_envelope_crc(candidate, length);                    \
        REQUIRE(expect_machine_load_refusal(live, candidate, (bytes), (expected), \
                                            (message)),                           \
                (message));                                                       \
    } while (0)
    MEGACART_REFUSE(8, 1, 0, length, CV_STATUS_STATE_MISMATCH,
                    "a MegaCart state relabeled schema 1");
    MEGACART_REFUSE(8, 3, 0, length, CV_STATUS_STATE_MISMATCH,
                    "a MegaCart state relabeled schema 3");
    MEGACART_REFUSE(8, 2, 1, length, CV_STATUS_STATE_INVALID,
                    "a schema 2 state with the partial sum");
    MEGACART_REFUSE(length - 9u, banks, 1, length, CV_STATUS_STATE_INVALID,
                    "a bank equal to the bank count");
    MEGACART_REFUSE(length - 9u, 255, 1, length, CV_STATUS_STATE_INVALID, "bank 255");
    MEGACART_REFUSE(length - 13u, 2, 1, length, CV_STATUS_STATE_INVALID,
                    "a bank field length of 2");
    MEGACART_REFUSE(12, 6, 1, length, CV_STATUS_STATE_INVALID, "a block count of 6");
    MEGACART_REFUSE(length - 9u, 3, 0, length, CV_STATUS_STATE_INVALID,
                    "a flipped bank byte without a new CRC");
    MEGACART_REFUSE(length, 0, 0, length - 1u, CV_STATUS_STATE_INVALID,
                    "a state truncated by 1 byte");
    MEGACART_REFUSE(length, 0, 0, length - 5u, CV_STATUS_STATE_INVALID,
                    "a state truncated by 5 bytes");
    MEGACART_REFUSE(length, 0, 0, length + 1u, CV_STATUS_STATE_INVALID,
                    "a state with one extra byte");
#undef MEGACART_REFUSE
    memcpy(candidate, valid, length);
    reseal_state(candidate, 4u, length - CV_STATE_SAMPLE_SUM_BYTES);
    REQUIRE(expect_machine_load_refusal(live, candidate, length - CV_STATE_SAMPLE_SUM_BYTES,
                                        CV_STATUS_STATE_INVALID,
                                        "a schema 4 state without the partial sum"),
            "a truncated schema 4 state was not refused");
    reseal_state(candidate, 2u, length - CV_STATE_SAMPLE_SUM_BYTES);
    REQUIRE(cv_machine_load_state(live, candidate, length - CV_STATE_SAMPLE_SUM_BYTES) ==
                    CV_STATUS_OK &&
                live->cartridge_bank == 2,
            "a schema 2 MegaCart state did not load");

cleanup:
    free(image);
    free(changed_image);
    free(other_image);
    free(flat_image);
    free(valid);
    free(again);
    free(foreign);
    free(flat);
    free(candidate);
    cv_machine_destroy(source);
    cv_machine_destroy(live);
    cv_machine_destroy(changed);
    cv_machine_destroy(other);
    cv_machine_destroy(flat_live);
    cv_machine_destroy(empty);
    return result;
}

static int check_megacart_state_refusals(void) {
    return check_megacart_state_size(CV_MEGACART_SIZE_64K_BYTES,
                                     CV_MEGACART_SIZE_1024K_BYTES) &&
           check_megacart_state_size(CV_MEGACART_SIZE_1024K_BYTES,
                                     CV_MEGACART_SIZE_64K_BYTES);
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr,
                "state contract failure: expected the coordinated av.bin fixture path\n");
        return EXIT_FAILURE;
    }
    if (!check_pending_vdp_state_reconciliation()) return EXIT_FAILURE;
    if (!check_pre_revision_vdp_state_loads()) return EXIT_FAILURE;
    if (!check_extra_fire_state()) return EXIT_FAILURE;
    if (!test_machine_state_tracer(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_identity_and_refusal(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_hostile_matrix(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_inventory()) return EXIT_FAILURE;
    if (!test_machine_state_coverage(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_poison(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_reset_completeness(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_precision(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_adjacency(argv[1])) return EXIT_FAILURE;
    if (!test_machine_state_diagnostic_boundary(argv[1])) return EXIT_FAILURE;
    if (!test_round_trip_into_fresh_machine()) return EXIT_FAILURE;
    if (!test_refusal_matrix()) return EXIT_FAILURE;
    if (!test_poison_overwrite()) return EXIT_FAILURE;
    if (!test_coverage()) return EXIT_FAILURE;
    if (!test_reset_completeness()) return EXIT_FAILURE;
    if (!test_precision()) return EXIT_FAILURE;
    if (!test_adjacency()) return EXIT_FAILURE;
    if (!test_size_boundary()) return EXIT_FAILURE;
    if (!check_flat_save_bytes_unchanged(argv[1])) return EXIT_FAILURE;
    if (!check_megacart_state_tracer()) return EXIT_FAILURE;
    if (!check_megacart_state_refusals()) return EXIT_FAILURE;
    if (!check_old_state_bytes_unchanged(argv[1])) return EXIT_FAILURE;
    if (!check_state_schemas_and_partial_sum(argv[1])) return EXIT_FAILURE;
    puts("EVIDENCE state.contract:passed");
    return EXIT_SUCCESS;
}

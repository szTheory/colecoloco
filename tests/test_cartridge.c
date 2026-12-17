#include "internal.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(const char *message) {
    fprintf(stderr, "cartridge contract failure: %s\n", message);
    return 0;
}

#define REQUIRE(condition, message) do { if (!(condition)) return fail(message); } while (0)

static cv_machine_config synthetic_config(void) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware.data = NULL;
    config.firmware.size = 0;
    return config;
}

static uint8_t image_byte(size_t index, size_t image_size) {
    return (uint8_t)((index * 37u + (image_size >> 8) + UINT8_C(0x5A)) & UINT8_C(0xFF));
}

static void fill_image(uint8_t *image, size_t image_size) {
    size_t index;
    for (index = 0; index < image_size; ++index) {
        image[index] = image_byte(index, image_size);
    }
}

static size_t emit_ld_a_from(uint8_t *image, size_t offset, uint16_t address) {
    image[offset++] = UINT8_C(0x3A);
    image[offset++] = (uint8_t)(address & UINT16_C(0x00FF));
    image[offset++] = (uint8_t)(address >> 8);
    return offset;
}

static size_t emit_store_a(uint8_t *image, size_t offset, uint16_t address) {
    image[offset++] = UINT8_C(0x32);
    image[offset++] = (uint8_t)(address & UINT16_C(0x00FF));
    image[offset++] = (uint8_t)(address >> 8);
    return offset;
}

/* JP $8010; at $8010: DI, LD SP,$7FFF, read each marker address into
   $6080+index, write $A5 to $60FF and HALT. */
static void emit_probe_guest(uint8_t *image, const uint16_t *markers, size_t marker_count) {
    size_t offset = 0;
    size_t index;
    image[offset++] = UINT8_C(0xC3);
    image[offset++] = UINT8_C(0x10);
    image[offset++] = UINT8_C(0x80);
    while (offset < UINT16_C(0x10)) image[offset++] = 0;
    image[offset++] = UINT8_C(0xF3);
    image[offset++] = UINT8_C(0x31);
    image[offset++] = UINT8_C(0xFF);
    image[offset++] = UINT8_C(0x7F);
    for (index = 0; index < marker_count; ++index) {
        offset = emit_ld_a_from(image, offset, markers[index]);
        offset = emit_store_a(image, offset, (uint16_t)(UINT16_C(0x6080) + index));
    }
    image[offset++] = UINT8_C(0x3E);
    image[offset++] = UINT8_C(0xA5);
    offset = emit_store_a(image, offset, UINT16_C(0x60FF));
    image[offset++] = UINT8_C(0x76);
}

static uint8_t *make_image(size_t image_size, const uint16_t *markers, size_t marker_count) {
    uint8_t *image = (uint8_t *)malloc(image_size);
    if (image == NULL) return NULL;
    fill_image(image, image_size);
    emit_probe_guest(image, markers, marker_count);
    return image;
}

static int read_fixture(const char *path, uint8_t **out) {
    FILE *file = fopen(path, "rb");
    uint8_t *bytes;
    size_t count;
    if (file == NULL) return fail("could not open the generated cartridge fixture");
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        fclose(file);
        return fail("could not allocate the fixture buffer");
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || fgetc(file) != EOF || fclose(file) != 0) {
        free(bytes);
        return fail("generated cartridge fixture has the wrong extent");
    }
    *out = bytes;
    return 1;
}

static int ram_byte(const cv_machine *machine, uint16_t address, uint8_t expected,
                    const char *label) {
    uint8_t actual = 0;
    if (cv_machine_peek_ram(machine, address, &actual) != CV_STATUS_OK || actual != expected) {
        fprintf(stderr, "%s: RAM $%04X expected $%02X, got $%02X\n", label, address,
                (unsigned int)expected, (unsigned int)actual);
        return 0;
    }
    return 1;
}

static int same_ram(const cv_machine *left, const cv_machine *right) {
    unsigned int offset;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t a = 0;
        uint8_t b = 0;
        const uint16_t address = (uint16_t)(UINT16_C(0x6000) + offset);
        if (cv_machine_peek_ram(left, address, &a) != CV_STATUS_OK ||
            cv_machine_peek_ram(right, address, &b) != CV_STATUS_OK || a != b) {
            fprintf(stderr, "machines differ at RAM offset $%03X\n", offset);
            return 0;
        }
    }
    return 1;
}

static int run_ticks(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    return cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK &&
           result.ticks_advanced == ticks && result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED;
}

static int test_admission(const char *fixture) {
    static const size_t sizes[] = {
        CV_CARTRIDGE_SIZE_8K_BYTES, CV_CARTRIDGE_SIZE_16K_BYTES,
        CV_CARTRIDGE_SIZE_24K_BYTES, CV_CARTRIDGE_SIZE_BYTES,
        8448, 12288, 17408, 20480, 32767
    };
    cv_machine_config config = synthetic_config();
    uint8_t *fixture_bytes = NULL;
    size_t index;

    for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); ++index) {
        cv_machine *machine = NULL;
        cv_profile_info profile;
        uint8_t *image = make_image(sizes[index], NULL, 0);
        REQUIRE(image != NULL, "could not allocate an admitted cartridge image");
        REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
                "could not create an admission machine");
        REQUIRE(cv_machine_load_flat_cartridge(machine, (cv_byte_span){image, sizes[index]}) ==
                    CV_STATUS_OK,
                "an admitted cartridge size was refused");
        REQUIRE(machine->cartridge_size == (uint32_t)sizes[index],
                "the machine did not store the admitted extent");
        REQUIRE(cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                    profile.cartridge_size_bytes == (uint32_t)sizes[index],
                "the profile query did not report the admitted extent");
        free(image);
        cv_machine_destroy(machine);
    }

    {
        const uint8_t halt = UINT8_C(0x76);
        cv_machine *machine = NULL;
        cv_profile_info profile;
        cv_advance_result result;
        REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
                "could not create the one-byte machine");
        REQUIRE(cv_machine_load_flat_cartridge(machine, (cv_byte_span){&halt, 1}) == CV_STATUS_OK,
                "a one-byte cartridge was refused");
        REQUIRE(cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                    profile.cartridge_size_bytes == 1,
                "the profile query did not report the one-byte extent");
        REQUIRE(cv_machine_advance(machine, 1024, &result) == CV_STATUS_OK &&
                    result.cpu_state == CV_CPU_HALTED,
                "the one-byte cartridge did not halt the CPU");
        cv_machine_destroy(machine);
    }

    REQUIRE(read_fixture(fixture, &fixture_bytes), "could not read the 32 KiB oracle fixture");
    {
        cv_machine *machine = NULL;
        cv_profile_info profile;
        REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
                "could not create the 32 KiB oracle machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){fixture_bytes, CV_CARTRIDGE_SIZE_BYTES}) ==
                    CV_STATUS_OK,
                "the existing 32 KiB cartridge.bin oracle no longer loads");
        REQUIRE(machine->cartridge_size == CV_CARTRIDGE_SIZE_BYTES &&
                    cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                    profile.cartridge_size_bytes == CV_CARTRIDGE_SIZE_BYTES,
                "the 32 KiB oracle did not report its stored extent");
        cv_machine_destroy(machine);
    }
    free(fixture_bytes);
    return 1;
}

static int test_extent(void) {
    static const struct {
        size_t size;
        uint16_t markers[3];
        size_t marker_count;
    } cases[] = {
        {CV_CARTRIDGE_SIZE_8K_BYTES, {UINT16_C(0x9FFF), UINT16_C(0xA000), 0}, 2},
        {CV_CARTRIDGE_SIZE_16K_BYTES, {UINT16_C(0xBFFF), UINT16_C(0xC000), 0}, 2},
        {CV_CARTRIDGE_SIZE_24K_BYTES,
         {UINT16_C(0xDFFF), UINT16_C(0xE000), UINT16_C(0xFFFF)}, 3},
        {CV_CARTRIDGE_SIZE_BYTES, {UINT16_C(0xFFFF), 0, 0}, 1},
        {8448, {UINT16_C(0xA0FF), UINT16_C(0xA100), UINT16_C(0xFFFF)}, 3},
        {12288, {UINT16_C(0xAFFF), UINT16_C(0xB000), UINT16_C(0xFFFF)}, 3},
        {17408, {UINT16_C(0xC3FF), UINT16_C(0xC400), UINT16_C(0xFFFF)}, 3},
        {20480, {UINT16_C(0xCFFF), UINT16_C(0xD000), UINT16_C(0xFFFF)}, 3},
        {32767, {UINT16_C(0xFFFE), UINT16_C(0xFFFF), 0}, 2}
    };
    cv_machine_config config = synthetic_config();
    size_t index;
    size_t marker;

    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        cv_machine *machine = NULL;
        cv_advance_result result;
        uint8_t *image = make_image(cases[index].size, cases[index].markers,
                                    cases[index].marker_count);
        REQUIRE(image != NULL, "could not allocate an extent probe image");
        REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
                "could not create an extent machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){image, cases[index].size}) == CV_STATUS_OK,
                "an extent probe image did not load");
        REQUIRE(cv_machine_advance(machine, 1024, &result) == CV_STATUS_OK &&
                    result.ticks_advanced == 1024,
                "an extent probe guest did not consume its bounded budget");
        for (marker = 0; marker < cases[index].marker_count; ++marker) {
            const uint8_t expected = marker == 0
                                         ? image_byte(cases[index].size - 1, cases[index].size)
                                         : UINT8_C(0xFF);
            if (!ram_byte(machine, (uint16_t)(UINT16_C(0x6080) + marker), expected,
                          marker == 0 ? "last valid byte" : "above extent")) {
                free(image);
                cv_machine_destroy(machine);
                return 0;
            }
        }
        REQUIRE(ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5), "completion marker"),
                "an extent probe guest did not complete");
        free(image);
        cv_machine_destroy(machine);
    }
    return 1;
}

typedef struct session_snapshot {
    uint8_t ram[CV_RAM_SIZE_BYTES];
    uint8_t *cartridge;
    uint32_t cartridge_size;
    uint64_t guest_ticks;
    uint8_t vdp_status;
    bool has_completed_field;
    uint64_t completed_frame_number;
    bool psg_block_available;
    uint32_t psg_block_sample_count;
    cv_controller_state controllers[2];
    cv_profile_info profile;
} session_snapshot;

static int capture_session(const cv_machine *machine, session_snapshot *snapshot) {
    unsigned int offset;
    memset(snapshot, 0, sizeof(*snapshot));
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        if (cv_machine_peek_ram(machine, (uint16_t)(UINT16_C(0x6000) + offset),
                                &snapshot->ram[offset]) != CV_STATUS_OK) {
            return 0;
        }
    }
    snapshot->cartridge_size = machine->cartridge_size;
    snapshot->cartridge = (uint8_t *)malloc(machine->cartridge_size);
    if (snapshot->cartridge == NULL) return 0;
    memcpy(snapshot->cartridge, machine->cartridge, machine->cartridge_size);
    snapshot->guest_ticks = machine->guest_ticks;
    snapshot->vdp_status = machine->vdp.status;
    snapshot->has_completed_field = machine->vdp.has_completed_field;
    snapshot->completed_frame_number = machine->vdp.completed_frame_number;
    snapshot->psg_block_available = machine->psg.block_available;
    snapshot->psg_block_sample_count = machine->psg.block_sample_count;
    memcpy(snapshot->controllers, machine->controller_ports, sizeof(snapshot->controllers));
    return cv_machine_get_profile_info(machine, &snapshot->profile) == CV_STATUS_OK;
}

static int session_unchanged(const cv_machine *machine, const session_snapshot *snapshot) {
    unsigned int offset;
    cv_profile_info profile;
    for (offset = 0; offset < CV_RAM_SIZE_BYTES; ++offset) {
        uint8_t value = 0;
        if (cv_machine_peek_ram(machine, (uint16_t)(UINT16_C(0x6000) + offset), &value) !=
                CV_STATUS_OK || value != snapshot->ram[offset]) {
            return 0;
        }
    }
    if (machine->cartridge_size != snapshot->cartridge_size || machine->cartridge == NULL ||
        memcmp(machine->cartridge, snapshot->cartridge, snapshot->cartridge_size) != 0 ||
        machine->guest_ticks != snapshot->guest_ticks ||
        machine->vdp.status != snapshot->vdp_status ||
        machine->vdp.has_completed_field != snapshot->has_completed_field ||
        machine->vdp.completed_frame_number != snapshot->completed_frame_number ||
        machine->psg.block_available != snapshot->psg_block_available ||
        machine->psg.block_sample_count != snapshot->psg_block_sample_count ||
        memcmp(machine->controller_ports, snapshot->controllers,
               sizeof(snapshot->controllers)) != 0) {
        return 0;
    }
    return cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
           memcmp(&profile, &snapshot->profile, sizeof(profile)) == 0;
}

static int test_refusal(void) {
    static const size_t refused[] = {
        0, 32769, 40960, 65535, 65536, SIZE_MAX
    };
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *control = NULL;
    session_snapshot snapshot;
    cv_controller_inputs inputs = {0};
    uint8_t tiny[2] = {UINT8_C(0xA1), UINT8_C(0xB2)};
    uint8_t *image = make_image(CV_CARTRIDGE_SIZE_16K_BYTES, NULL, 0);
    size_t index;

    REQUIRE(image != NULL, "could not allocate the refusal probe image");
    REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK &&
                cv_machine_create(&config, &control) == CV_STATUS_OK,
            "could not create paired refusal machines");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){image, CV_CARTRIDGE_SIZE_16K_BYTES}) == CV_STATUS_OK &&
                cv_machine_load_flat_cartridge(
                    control, (cv_byte_span){image, CV_CARTRIDGE_SIZE_16K_BYTES}) == CV_STATUS_OK,
            "could not prepare equal live sessions for refusal checks");
    inputs.ports[0].directions = CV_DIRECTION_NORTH;
    inputs.ports[0].fire_buttons = CV_FIRE_LEFT;
    inputs.ports[0].keypad_keys = CV_KEYPAD_1;
    inputs.ports[1].directions = CV_DIRECTION_WEST;
    inputs.ports[1].fire_buttons = CV_FIRE_RIGHT;
    inputs.ports[1].keypad_keys = CV_KEYPAD_HASH;
    REQUIRE(cv_machine_set_controller_inputs(machine, &inputs) == CV_STATUS_OK &&
                run_ticks(machine, 37) && run_ticks(control, 37),
            "could not establish controller and time state for refusal checks");
    REQUIRE(capture_session(machine, &snapshot), "could not snapshot the live session");

    for (index = 0; index < sizeof(refused) / sizeof(refused[0]); ++index) {
        const cv_byte_span span = {tiny, refused[index]};
        const cv_status expected = refused[index] > CV_CARTRIDGE_SIZE_BYTES
                                       ? CV_STATUS_CONTENT_TOO_LARGE
                                       : CV_STATUS_CONTENT_INVALID;
        const cv_status actual = cv_machine_load_flat_cartridge(machine, span);
        if (actual != expected || !session_unchanged(machine, &snapshot)) {
            fprintf(stderr, "refused extent %zu returned %d (expected %d) or changed the session\n",
                    refused[index], (int)actual, (int)expected);
            free(snapshot.cartridge);
            free(image);
            cv_machine_destroy(machine);
            cv_machine_destroy(control);
            return 0;
        }
    }

    {
        const struct {
            cv_byte_span span;
            cv_status expected;
        } cases[] = {
            {{NULL, 0}, CV_STATUS_CONTENT_INVALID},
            {{tiny, 0}, CV_STATUS_CONTENT_INVALID},
            {{NULL, 1}, CV_STATUS_INVALID_ARGUMENT},
            {{NULL, CV_CARTRIDGE_SIZE_BYTES}, CV_STATUS_INVALID_ARGUMENT}
        };
        for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
            REQUIRE(cv_machine_load_flat_cartridge(machine, cases[index].span) ==
                        cases[index].expected,
                    "NULL or inconsistent span returned the wrong documented status");
            REQUIRE(session_unchanged(machine, &snapshot),
                    "a NULL or inconsistent span refusal changed the live session");
        }
    }
    REQUIRE(cv_machine_load_flat_cartridge(NULL, (cv_byte_span){tiny, 16384u}) ==
                CV_STATUS_INVALID_ARGUMENT,
            "a NULL machine load was not refused as an invalid argument");

    REQUIRE(run_ticks(machine, 1) && run_ticks(control, 1) &&
                machine->guest_ticks == control->guest_ticks && same_ram(machine, control),
            "the paired sessions diverged after refused loads");

    free(snapshot.cartridge);
    free(image);
    cv_machine_destroy(machine);
    cv_machine_destroy(control);
    return 1;
}

static int test_capability(void) {
    const cv_capability_mask base =
        CV_CAP_FLAT_CARTRIDGE | CV_CAP_RAM_PEEK | CV_CAP_VIDEO_INDEXED_FRAME |
        CV_CAP_STANDARD_CONTROLLER_INPUT | CV_CAP_AUDIO_PCM_S16_MONO;
    const cv_capability_mask added =
        CV_CAP_VIDEO_SPRITES | CV_CAP_VIDEO_COLLISION_STATUS | CV_CAP_VIDEO_GRAPHICS_II |
        CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE;
    cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_profile_info info;
    cv_capability_mask capabilities = 0;
    uint8_t *image = NULL;

    REQUIRE(offsetof(cv_profile_info, cartridge_size_bytes) >
                offsetof(cv_profile_info, hardware_devices),
            "the cartridge size field must trail the existing profile fields");
    REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK && machine != NULL,
            "could not create the capability machine");
    memset(&info, UINT8_C(0xA5), sizeof(info));
    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.cartridge_size_bytes == 0,
            "the profile extent must be zero before a cartridge load");
    REQUIRE(cv_machine_get_capabilities(machine, &capabilities) == CV_STATUS_OK,
            "capability query failed");
    REQUIRE((capabilities & base) == base,
            "existing capability bits 0-4 must remain set and unchanged");
    REQUIRE((capabilities & added) == added,
            "appended capability bits 5-8 must be set");

    image = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_16K_BYTES, 1);
    REQUIRE(image != NULL, "could not allocate the capability probe image");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){image, CV_CARTRIDGE_SIZE_16K_BYTES}) == CV_STATUS_OK,
            "the capability probe cartridge did not load");
    REQUIRE(cv_machine_get_profile_info(machine, &info) == CV_STATUS_OK &&
                info.cartridge_size_bytes == CV_CARTRIDGE_SIZE_16K_BYTES,
            "the profile query did not report the loaded extent");

    free(image);
    cv_machine_destroy(machine);
    return 1;
}

static const size_t megacart_sizes[] = {
    CV_MEGACART_SIZE_64K_BYTES, CV_MEGACART_SIZE_128K_BYTES, CV_MEGACART_SIZE_256K_BYTES,
    CV_MEGACART_SIZE_512K_BYTES, CV_MEGACART_SIZE_1024K_BYTES
};

/* Differs between offsets and, at one offset, between all 64 possible banks. */
static uint8_t bank_byte(size_t bank, size_t offset) {
    return (uint8_t)((offset * 37u + (offset >> 8) * 11u + bank * 5u + 0x11u) & 0xFFu);
}

/* A patterned image with `program` at the start of the fixed (last) bank. */
static uint8_t *make_megacart_image(size_t size, const uint8_t *program, size_t length) {
    uint8_t *image = (uint8_t *)malloc(size);
    size_t index;
    if (image == NULL) return NULL;
    for (index = 0; index < size; ++index) {
        image[index] = bank_byte(index / CV_MEGACART_BANK_SIZE_BYTES,
                                 index % CV_MEGACART_BANK_SIZE_BYTES);
    }
    if (length != 0) memcpy(image + size - CV_MEGACART_BANK_SIZE_BYTES, program, length);
    return image;
}

static size_t emit_prologue(uint8_t *program) {
    program[0] = UINT8_C(0xF3); /* DI */
    program[1] = UINT8_C(0x31); /* LD SP,$7FFF */
    program[2] = UINT8_C(0xFF);
    program[3] = UINT8_C(0x7F);
    return 4;
}

static size_t emit_copy(uint8_t *program, size_t offset, uint16_t from, uint16_t to) {
    offset = emit_ld_a_from(program, offset, from);
    return emit_store_a(program, offset, to);
}

/* LD A,$A5; LD ($60FF),A; HALT. */
static size_t emit_done(uint8_t *program, size_t offset) {
    program[offset++] = UINT8_C(0x3E);
    program[offset++] = UINT8_C(0xA5);
    offset = emit_store_a(program, offset, UINT16_C(0x60FF));
    program[offset++] = UINT8_C(0x76);
    return offset;
}

static uint8_t peek(const cv_machine *machine, uint16_t address) {
    uint8_t value = 0;
    (void)cv_machine_peek_ram(machine, address, &value);
    return value;
}

static int load_megacart_machine(const uint8_t *image, size_t size, cv_machine **out) {
    const cv_machine_config config = synthetic_config();
    *out = NULL;
    return cv_machine_create(&config, out) == CV_STATUS_OK &&
           cv_machine_load_megacart(*out, (cv_byte_span){image, size}) == CV_STATUS_OK;
}

static int test_megacart_admission(void) {
    size_t index;

    REQUIRE(CV_CAP_MEGACART == (UINT64_C(1) << 13), "the MegaCart capability must be bit 13");
    for (index = 0; index < sizeof(megacart_sizes) / sizeof(megacart_sizes[0]); ++index) {
        const size_t size = megacart_sizes[index];
        cv_machine *machine = NULL;
        cv_profile_info profile;
        cv_capability_mask capabilities = 0;
        uint8_t *image = make_megacart_image(size, NULL, 0);
        REQUIRE(image != NULL, "could not allocate an admitted MegaCart image");
        REQUIRE(load_megacart_machine(image, size, &machine),
                "an admitted MegaCart size was refused");
        REQUIRE(cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                    profile.cartridge == CV_CARTRIDGE_MEGACART &&
                    profile.cartridge_size_bytes == (uint32_t)size,
                "the profile did not report the MegaCart kind and size");
        REQUIRE(cv_machine_get_capabilities(machine, &capabilities) == CV_STATUS_OK &&
                    (capabilities & CV_CAP_MEGACART) != 0,
                "the MegaCart capability bit is not set");
        free(image);
        cv_machine_destroy(machine);
    }
    return 1;
}

static int test_megacart_banking_size(size_t size) {
    static uint8_t program[1024];
    const size_t banks = size / CV_MEGACART_BANK_SIZE_BYTES;
    cv_machine *machine = NULL;
    uint8_t *image;
    size_t length;
    size_t index;

    length = emit_prologue(program);
    length = emit_copy(program, length, UINT16_C(0x8000), UINT16_C(0x6200));
    length = emit_copy(program, length, UINT16_C(0xF000), UINT16_C(0x6201));
    for (index = 0; index < 64u; ++index) {
        length = emit_copy(program, length, (uint16_t)(0xFFC0u + index),
                           (uint16_t)(0x6100u + 2u * index));
        length = emit_copy(program, length, UINT16_C(0xF000),
                           (uint16_t)(0x6101u + 2u * index));
    }
    /* Park in bank 2 and pin the window edges and the last non-selector byte. */
    length = emit_ld_a_from(program, length, UINT16_C(0xFFC2));
    length = emit_copy(program, length, UINT16_C(0xBFFF), UINT16_C(0x6202));
    length = emit_copy(program, length, UINT16_C(0xC000), UINT16_C(0x6203));
    length = emit_copy(program, length, UINT16_C(0xFFBF), UINT16_C(0x6204));
    length = emit_copy(program, length, UINT16_C(0xF000), UINT16_C(0x6205));
    /* A write to a selector address (A is not the bank's byte there). */
    length = emit_store_a(program, length, UINT16_C(0xFFC1));
    length = emit_copy(program, length, UINT16_C(0xF000), UINT16_C(0x6206));
    length = emit_done(program, length);

    image = make_megacart_image(size, program, length);
    REQUIRE(image != NULL, "could not allocate a banking image");
    REQUIRE(load_megacart_machine(image, size, &machine), "a banking image did not load");
    REQUIRE(run_ticks(machine, 20000), "a banking guest did not consume its budget");
    REQUIRE(peek(machine, UINT16_C(0x60FF)) == UINT8_C(0xA5),
            "a banking guest did not complete");
    REQUIRE(peek(machine, UINT16_C(0x6200)) == program[0],
            "$8000 did not show the last bank after load");
    REQUIRE(peek(machine, UINT16_C(0x6201)) == bank_byte(0, 0x3000u),
            "$F000 did not show bank 0 after load");
    for (index = 0; index < 64u; ++index) {
        const size_t bank = (0xFFC0u + index) & (banks - 1u);
        REQUIRE(peek(machine, (uint16_t)(0x6100u + 2u * index)) ==
                        bank_byte(bank, 0x3FC0u + index) &&
                    peek(machine, (uint16_t)(0x6101u + 2u * index)) ==
                        bank_byte(bank, 0x3000u),
                "megacart selector read did not switch banks");
    }
    REQUIRE(peek(machine, UINT16_C(0x6202)) == bank_byte(banks - 1u, 0x3FFFu),
            "$BFFF did not stay on the last bank");
    REQUIRE(peek(machine, UINT16_C(0x6203)) == bank_byte(2, 0) &&
                peek(machine, UINT16_C(0x6204)) == bank_byte(2, 0x3FBFu) &&
                peek(machine, UINT16_C(0x6205)) == bank_byte(2, 0x3000u),
            "megacart selector read did not switch banks");
    REQUIRE(peek(machine, UINT16_C(0x6206)) == bank_byte(2, 0x3000u),
            "a write to a selector address changed the bank");
    REQUIRE(memcmp(machine->cartridge, image, size) == 0, "a guest write changed the image");
    free(image);
    cv_machine_destroy(machine);
    return 1;
}

/* An opcode fetch of $FFC1 must select bank 1, whose JP (HL) returns to the
   fixed bank; bank 0 holds HALT at the same place. */
static int test_megacart_opcode_fetch(void) {
    const size_t size = CV_MEGACART_SIZE_64K_BYTES;
    uint8_t program[64];
    cv_machine *machine = NULL;
    uint8_t *image;
    size_t length = emit_prologue(program);
    const size_t target = length + 6u;

    program[length++] = UINT8_C(0x21); /* LD HL,target */
    program[length++] = (uint8_t)target;
    program[length++] = UINT8_C(0x80);
    program[length++] = UINT8_C(0xC3); /* JP $FFC1 */
    program[length++] = UINT8_C(0xC1);
    program[length++] = UINT8_C(0xFF);
    length = emit_copy(program, length, UINT16_C(0xF000), UINT16_C(0x6100));
    length = emit_done(program, length);
    image = make_megacart_image(size, program, length);
    REQUIRE(image != NULL, "could not allocate the opcode fetch image");
    image[0x3FC1u] = UINT8_C(0x76);
    image[CV_MEGACART_BANK_SIZE_BYTES + 0x3FC1u] = UINT8_C(0xE9);
    REQUIRE(load_megacart_machine(image, size, &machine), "the opcode fetch image did not load");
    REQUIRE(run_ticks(machine, 1000), "the opcode fetch guest did not consume its budget");
    REQUIRE(peek(machine, UINT16_C(0x60FF)) == UINT8_C(0xA5) &&
                peek(machine, UINT16_C(0x6100)) == bank_byte(1, 0x3000u),
            "megacart selector read did not switch banks");
    free(image);
    cv_machine_destroy(machine);
    return 1;
}

static int test_megacart_banking(void) {
    size_t index;
    for (index = 0; index < sizeof(megacart_sizes) / sizeof(megacart_sizes[0]); ++index) {
        if (!test_megacart_banking_size(megacart_sizes[index])) return 0;
    }
    return test_megacart_opcode_fetch();
}

/* Records $F000, then selects bank 2 and halts. */
static uint8_t *make_parking_image(size_t size) {
    uint8_t program[32];
    size_t length = emit_prologue(program);
    length = emit_copy(program, length, UINT16_C(0xF000), UINT16_C(0x6100));
    length = emit_ld_a_from(program, length, UINT16_C(0xFFC2));
    length = emit_done(program, length);
    return make_megacart_image(size, program, length);
}

static int runs_from_bank_zero(cv_machine *machine) {
    cv_mutable_byte_span ram;
    if (cv_machine_get_memory_span(machine, CV_MEMORY_SYSTEM_RAM, &ram) != CV_STATUS_OK) {
        return 0;
    }
    ram.data[0x100] = 0;
    ram.data[0x0FF] = 0;
    return run_ticks(machine, 1000) && peek(machine, UINT16_C(0x60FF)) == UINT8_C(0xA5) &&
           peek(machine, UINT16_C(0x6100)) == bank_byte(0, 0x3000u) &&
           machine->cartridge_bank == 2;
}

static uint8_t *save_session(const cv_machine *machine, size_t *out_size) {
    uint8_t *state;
    size_t written = 0;
    if (cv_machine_get_state_size(machine, out_size) != CV_STATUS_OK) return NULL;
    state = (uint8_t *)malloc(*out_size);
    if (state == NULL) return NULL;
    if (cv_machine_save_state(machine, state, *out_size, &written) != CV_STATUS_OK ||
        written != *out_size) {
        free(state);
        return NULL;
    }
    return state;
}

static int same_session(const cv_machine *left, const cv_machine *right) {
    size_t left_size = 0;
    size_t right_size = 0;
    uint8_t *a = save_session(left, &left_size);
    uint8_t *b = save_session(right, &right_size);
    const int same = a != NULL && b != NULL && left_size == right_size &&
                     memcmp(a, b, left_size) == 0;
    free(a);
    free(b);
    return same;
}

/* Every refused load leaves `live` equal to its untouched twin. */
static int refuses_without_change(cv_machine *live, cv_machine *twin) {
    static const size_t invalid[] = {
        0, 1, 8192, 16384, 32768, 49152, 65535, 65537, 98304, 196608, 786432, 1048575
    };
    static const size_t too_large[] = {1048577, 2097152, SIZE_MAX};
    const uint8_t tiny[2] = {UINT8_C(0xA1), UINT8_C(0xB2)};
    size_t index;

    for (index = 0; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
        REQUIRE(cv_machine_load_megacart(live, (cv_byte_span){tiny, invalid[index]}) ==
                        CV_STATUS_CONTENT_INVALID && same_session(live, twin),
                "a non-admitted MegaCart size was not refused unchanged");
    }
    for (index = 0; index < sizeof(too_large) / sizeof(too_large[0]); ++index) {
        REQUIRE(cv_machine_load_megacart(live, (cv_byte_span){tiny, too_large[index]}) ==
                        CV_STATUS_CONTENT_TOO_LARGE && same_session(live, twin),
                "an oversized MegaCart image was not refused unchanged");
    }
    REQUIRE(cv_machine_load_megacart(live, (cv_byte_span){NULL, 65536}) ==
                    CV_STATUS_INVALID_ARGUMENT &&
                cv_machine_load_megacart(NULL, (cv_byte_span){tiny, 65536}) ==
                    CV_STATUS_INVALID_ARGUMENT &&
                cv_machine_load_megacart(live, (cv_byte_span){NULL, 0}) ==
                    CV_STATUS_CONTENT_INVALID &&
                cv_machine_load_flat_cartridge(live, (cv_byte_span){tiny, 65536}) ==
                    CV_STATUS_CONTENT_TOO_LARGE &&
                same_session(live, twin),
            "a NULL, inconsistent or flat-loader refusal was wrong or changed the session");
    REQUIRE(run_ticks(live, 500) && run_ticks(twin, 500) && same_session(live, twin),
            "the sessions diverged after refused loads");
    return 1;
}

static int test_megacart_reset_and_refusal(void) {
    static const uint16_t markers[] = {UINT16_C(0xFFC1), UINT16_C(0xF000)};
    const size_t size = CV_MEGACART_SIZE_64K_BYTES;
    const cv_machine_config config = synthetic_config();
    cv_machine *machine = NULL;
    cv_machine *twin = NULL;
    cv_profile_info profile;
    uint8_t *image = make_parking_image(size);
    uint8_t *flat = make_image(CV_CARTRIDGE_SIZE_BYTES, markers, 2);
    size_t index;

    REQUIRE(image != NULL && flat != NULL, "could not allocate the reset images");
    REQUIRE(load_megacart_machine(image, size, &machine), "the reset image did not load");
    REQUIRE(runs_from_bank_zero(machine), "a loaded session did not start in bank 0");
    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK && runs_from_bank_zero(machine),
            "reset did not return to bank 0");
    REQUIRE(cv_machine_load_megacart(machine, (cv_byte_span){image, size}) == CV_STATUS_OK &&
                runs_from_bank_zero(machine),
            "a second load did not return to bank 0");

    REQUIRE(load_megacart_machine(image, size, &twin) && runs_from_bank_zero(twin),
            "could not park the MegaCart twin in bank 2");
    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK &&
                cv_machine_load_megacart(machine, (cv_byte_span){image, size}) ==
                    CV_STATUS_OK &&
                runs_from_bank_zero(machine),
            "could not park the live MegaCart session in bank 2");
    if (!refuses_without_change(machine, twin)) return 0;

    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){flat, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                run_ticks(machine, 1000),
            "a flat load after a MegaCart session failed");
    REQUIRE(cv_machine_get_profile_info(machine, &profile) == CV_STATUS_OK &&
                profile.cartridge == CV_CARTRIDGE_FLAT_ROM,
            "the flat load did not restore the flat kind");
    for (index = 0; index < 2u; ++index) {
        REQUIRE(peek(machine, (uint16_t)(0x6080u + index)) ==
                    image_byte((size_t)markers[index] - 0x8000u, CV_CARTRIDGE_SIZE_BYTES),
                "a flat session switched banks");
    }
    cv_machine_destroy(twin);
    REQUIRE(cv_machine_create(&config, &twin) == CV_STATUS_OK &&
                cv_machine_load_flat_cartridge(
                    twin, (cv_byte_span){flat, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                run_ticks(twin, 1000) && same_session(machine, twin),
            "a flat session after MegaCart differs from a fresh flat session");
    if (!refuses_without_change(machine, twin)) return 0;

    free(image);
    free(flat);
    cv_machine_destroy(machine);
    cv_machine_destroy(twin);
    return 1;
}

/* A header at $8000 and, at $8010, a program that copies the last image byte,
   the first byte past it and $FFFF to $6081-$6083, then keeps changing the
   backdrop and the tone from a counter at $6090. */
static uint8_t *make_flat_guest(size_t size) {
    const uint16_t last = (uint16_t)(0x8000u + size - 1u);
    const uint16_t past = (uint16_t)(0x8000u + size);
    static const uint8_t display_on[] = {
        0xF3, 0x31, 0xFF, 0x7F, 0x3E, 0xC0, 0xD3, 0xA1, 0x3E, 0x81, 0xD3, 0xA1
    };
    static const uint8_t body[] = {
        0x34,                                     /* loop: INC (HL) */
        0x3A, 0x81, 0x60, 0x86, 0xE6, 0x0F, 0xD3, 0xA1, /* VDP register 7 */
        0x3E, 0x87, 0xD3, 0xA1,
        0x3A, 0x81, 0x60, 0x86, 0xE6, 0x0F, 0xF6, 0x80, 0xD3, 0xFF, /* tone low */
        0x3A, 0x81, 0x60, 0x86, 0xE6, 0x3F, 0xD3, 0xFF,             /* tone high */
        0x7E, 0xE6, 0x07, 0xF6, 0x90, 0xD3, 0xFF                    /* volume */
    };
    uint8_t *image = (uint8_t *)malloc(size);
    size_t offset = 0x10;
    size_t loop;
    if (image == NULL) return NULL;
    memset(image, 0x11, size);
    image[0] = UINT8_C(0x55);
    image[1] = UINT8_C(0xAA);
    image[2] = UINT8_C(0xC3);
    image[3] = UINT8_C(0x10);
    image[4] = UINT8_C(0x80);
    image[0x0A] = UINT8_C(0x10);
    image[0x0B] = UINT8_C(0x80);
    image[size - 1u] = UINT8_C(0x5C);
    memcpy(image + offset, display_on, sizeof(display_on));
    offset += sizeof(display_on);
    offset = emit_copy(image, offset, last, UINT16_C(0x6081));
    offset = emit_copy(image, offset, past, UINT16_C(0x6082));
    offset = emit_copy(image, offset, UINT16_C(0xFFFF), UINT16_C(0x6083));
    image[offset++] = UINT8_C(0x3E);
    image[offset++] = UINT8_C(0xA5);
    offset = emit_store_a(image, offset, UINT16_C(0x60FF));
    image[offset++] = UINT8_C(0x21); /* LD HL,$6090 */
    image[offset++] = UINT8_C(0x90);
    image[offset++] = UINT8_C(0x60);
    loop = 0x8000u + offset;
    memcpy(image + offset, body, sizeof(body));
    offset += sizeof(body);
    image[offset++] = UINT8_C(0xC3); /* JP loop */
    image[offset++] = (uint8_t)loop;
    image[offset] = (uint8_t)(loop >> 8);
    return image;
}

static int test_flat_guests(void) {
    static const size_t sizes[] = {12288, 20480};
    const cv_machine_config config = synthetic_config();
    size_t index;

    for (index = 0; index < sizeof(sizes) / sizeof(sizes[0]); ++index) {
        const size_t size = sizes[index];
        cv_machine *machine = NULL;
        cv_machine *restored = NULL;
        uint8_t *image = make_flat_guest(size);
        uint8_t *state;
        size_t state_size = 0;
        uint8_t counter;

        REQUIRE(image != NULL, "could not allocate a flat guest");
        REQUIRE(cv_machine_create(&config, &machine) == CV_STATUS_OK &&
                    cv_machine_create(&config, &restored) == CV_STATUS_OK &&
                    cv_machine_load_flat_cartridge(machine, (cv_byte_span){image, size}) ==
                        CV_STATUS_OK &&
                    cv_machine_load_flat_cartridge(restored, (cv_byte_span){image, size}) ==
                        CV_STATUS_OK,
                "a flat guest did not load");
        REQUIRE(run_ticks(machine, 100000), "a flat guest did not consume its budget");
        REQUIRE(ram_byte(machine, UINT16_C(0x6081), UINT8_C(0x5C), "flat guest last byte") &&
                    ram_byte(machine, UINT16_C(0x6082), UINT8_C(0xFF), "flat guest past end") &&
                    ram_byte(machine, UINT16_C(0x6083), UINT8_C(0xFF), "flat guest $FFFF") &&
                    ram_byte(machine, UINT16_C(0x60FF), UINT8_C(0xA5), "flat guest done"),
                "a flat guest read the wrong bytes");

        state = save_session(machine, &state_size);
        REQUIRE(state != NULL, "a flat guest did not save");
        counter = peek(machine, UINT16_C(0x6090));
        REQUIRE(run_ticks(machine, 500) && peek(machine, UINT16_C(0x6090)) != counter,
                "a flat guest continuation is empty");
        REQUIRE(run_ticks(machine, 199500), "a flat guest did not continue");
        REQUIRE(cv_machine_load_state(restored, state, state_size) == CV_STATUS_OK &&
                    run_ticks(restored, 500) && run_ticks(restored, 199500) &&
                    same_session(machine, restored),
                "a restored flat guest diverged");

        if (size == 12288) {
            cv_machine *padded_machine = NULL;
            uint8_t *padded = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_16K_BYTES);
            uint8_t *before;
            uint8_t *after;
            size_t before_size = 0;
            size_t after_size = 0;
            REQUIRE(padded != NULL, "could not allocate the padded copy");
            memset(padded, 0xFF, CV_CARTRIDGE_SIZE_16K_BYTES);
            memcpy(padded, image, size);
            REQUIRE(cv_machine_create(&config, &padded_machine) == CV_STATUS_OK &&
                        cv_machine_load_flat_cartridge(
                            padded_machine,
                            (cv_byte_span){padded, CV_CARTRIDGE_SIZE_16K_BYTES}) == CV_STATUS_OK,
                    "the padded copy did not load");
            before = save_session(padded_machine, &before_size);
            REQUIRE(cv_machine_load_state(padded_machine, state, state_size) ==
                        CV_STATUS_STATE_MISMATCH,
                    "the padded copy accepted the 12 KiB state");
            after = save_session(padded_machine, &after_size);
            REQUIRE(before != NULL && after != NULL && before_size == after_size &&
                        memcmp(before, after, before_size) == 0,
                    "a refused state changed the padded machine");
            free(before);
            free(after);
            free(padded);
            cv_machine_destroy(padded_machine);
        }

        free(state);
        free(image);
        cv_machine_destroy(machine);
        cv_machine_destroy(restored);
    }
    return 1;
}

int main(int argc, char **argv) {
    if (argc != 2) return fail("expected generated cartridge path");
    if (!test_admission(argv[1])) return 1;
    puts("EVIDENCE cartridge.admission:passed");
    if (!test_extent()) return 1;
    if (!test_flat_guests()) return 1;
    puts("EVIDENCE cartridge.extent:passed");
    if (!test_refusal()) return 1;
    puts("EVIDENCE cartridge.refusal:passed");
    if (!test_capability()) return 1;
    if (!test_megacart_admission()) return 1;
    if (!test_megacart_banking()) return 1;
    if (!test_megacart_reset_and_refusal()) return 1;
    puts("EVIDENCE cartridge.capability:passed");
    return 0;
}

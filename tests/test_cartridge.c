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
        CV_CARTRIDGE_SIZE_24K_BYTES, CV_CARTRIDGE_SIZE_BYTES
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
        {CV_CARTRIDGE_SIZE_BYTES, {UINT16_C(0xFFFF), 0, 0}, 1}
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
        0, 1, 8191, 8193, 12288, 20480, 24575, 32767, 32769, SIZE_MAX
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

int main(int argc, char **argv) {
    if (argc != 2) return fail("expected generated cartridge path");
    if (!test_admission(argv[1])) return 1;
    puts("EVIDENCE cartridge.admission:passed");
    if (!test_extent()) return 1;
    puts("EVIDENCE cartridge.extent:passed");
    if (!test_refusal()) return 1;
    puts("EVIDENCE cartridge.refusal:passed");
    if (!test_capability()) return 1;
    puts("EVIDENCE cartridge.capability:passed");
    return 0;
}

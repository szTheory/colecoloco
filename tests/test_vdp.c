#include "internal.h"
#include "state_support.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "VDP contract failure: %s\n", (message)); \
            result = 0; \
            goto cleanup; \
        } \
    } while (0)

static int make_machine(cv_machine **out) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    *out = NULL;
    return cv_machine_create(&config, out) == CV_STATUS_OK && *out != NULL;
}

static int read_fixture(const char *path, uint8_t **out_bytes) {
    FILE *file = NULL;
    uint8_t *bytes = NULL;
    size_t count;
    int trailing;
    int close_status;
    *out_bytes = NULL;
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    bytes = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    if (bytes == NULL) {
        fclose(file);
        return 0;
    }
    count = fread(bytes, 1, CV_CARTRIDGE_SIZE_BYTES, file);
    trailing = fgetc(file);
    close_status = fclose(file);
    if (count != CV_CARTRIDGE_SIZE_BYTES || trailing != EOF || close_status != 0) {
        free(bytes);
        return 0;
    }
    *out_bytes = bytes;
    return 1;
}

static int advance_exact(cv_machine *machine, uint64_t ticks) {
    cv_advance_result result;
    return cv_machine_advance(machine, ticks, &result) == CV_STATUS_OK &&
           result.ticks_advanced == ticks &&
           result.stop_reason == CV_ADVANCE_BUDGET_EXHAUSTED;
}

static uint64_t service_io(cv_machine *machine, uint16_t port, bool write, uint8_t value) {
    const uint64_t control = Z80_IORQ | (write ? Z80_WR : Z80_RD);
    uint64_t serviced;
    (void)cv_bus_service(machine, 0);
    serviced = cv_bus_service(machine, Z80_MAKE_PINS(control, port, value));
    (void)cv_bus_service(machine, 0);
    return serviced;
}

static void emit_guest_ld_a(uint8_t *cart, size_t *position, uint8_t value) {
    cart[(*position)++] = UINT8_C(0x3E);
    cart[(*position)++] = value;
}

static void emit_guest_out(uint8_t *cart, size_t *position, uint8_t port) {
    cart[(*position)++] = UINT8_C(0xD3);
    cart[(*position)++] = port;
}

static void emit_guest_in(uint8_t *cart, size_t *position, uint8_t port) {
    cart[(*position)++] = UINT8_C(0xDB);
    cart[(*position)++] = port;
}

static void emit_guest_store_a(uint8_t *cart, size_t *position, uint16_t address) {
    cart[(*position)++] = UINT8_C(0x32);
    cart[(*position)++] = (uint8_t)address;
    cart[(*position)++] = (uint8_t)(address >> 8);
}

static void emit_guest_vdp_address(uint8_t *cart, size_t *position,
                                   uint16_t address, bool read) {
    emit_guest_ld_a(cart, position, (uint8_t)address);
    emit_guest_out(cart, position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, position,
                    (uint8_t)(((address >> 8) & UINT16_C(0x3F)) |
                              (read ? 0 : UINT16_C(0x40))));
    emit_guest_out(cart, position, UINT8_C(0xA1));
}

static int test_cpu_guest_port_protocol(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;
    uint8_t value;

    REQUIRE(cart != NULL, "could not allocate CPU-driven port protocol guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    emit_guest_vdp_address(cart, &position, UINT16_C(0x3FFF), false);
    emit_guest_ld_a(cart, &position, UINT8_C(0xA7));
    emit_guest_out(cart, &position, UINT8_C(0xA0));
    emit_guest_ld_a(cart, &position, UINT8_C(0x5B));
    emit_guest_out(cart, &position, UINT8_C(0xA0)); /* address wraps to zero */
    emit_guest_vdp_address(cart, &position, UINT16_C(0x3FFF), true);
    emit_guest_in(cart, &position, UINT8_C(0xA0));
    emit_guest_store_a(cart, &position, UINT16_C(0x6100));
    emit_guest_in(cart, &position, UINT8_C(0xA0));
    emit_guest_store_a(cart, &position, UINT16_C(0x6101));

    /* Status read interrupts a half-written command; subsequent bytes start fresh. */
    emit_guest_ld_a(cart, &position, UINT8_C(0x20));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, &position, UINT8_C(0x00));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, &position, UINT8_C(0x40));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, &position, UINT8_C(0x66));
    emit_guest_out(cart, &position, UINT8_C(0xA0));

    emit_guest_ld_a(cart, &position, UINT8_C(0x34));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, &position, UINT8_C(0x87));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    cart[position++] = UINT8_C(0x76); /* HALT */
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "CPU-driven VDP port guest exceeded the fixed cartridge extent");
    REQUIRE(make_machine(&machine), "could not create CPU-driven port machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load CPU-driven port guest");
    REQUIRE(advance_exact(machine, UINT64_C(1000)),
            "CPU-driven port guest did not complete within its fixed budget");
    REQUIRE(machine->pins & Z80_HALT,
            "CPU did not execute the VDP protocol guest through its HALT instruction");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                value == UINT8_C(0xA7),
            "actual CPU IN did not return the buffered byte at the read address");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6101), &value) == CV_STATUS_OK &&
                value == UINT8_C(0x5B),
            "actual CPU IN did not return the wrapped next VRAM byte");
    REQUIRE(machine->vdp.vram[0] == UINT8_C(0x66) &&
                machine->vdp.registers[7] == UINT8_C(0x34),
            "CPU OUT status recovery or two-byte register command selected the wrong target");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static void write_vdp_register(cv_machine *machine, uint8_t index, uint8_t value) {
    (void)service_io(machine, UINT16_C(0x00A1), true, value);
    (void)service_io(machine, UINT16_C(0x00A1), true,
                     (uint8_t)(UINT8_C(0x80) | (index & UINT8_C(0x07))));
}

static void set_vdp_address(cv_machine *machine, uint16_t address, bool read) {
    (void)service_io(machine, UINT16_C(0x00A1), true, (uint8_t)address);
    (void)service_io(machine, UINT16_C(0x00A1), true,
                     (uint8_t)(((address >> 8) & UINT16_C(0x3F)) |
                               (read ? 0 : UINT16_C(0x40))));
}

static int test_buffered_ports(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t actual;

    REQUIRE(make_machine(&machine), "could not create port protocol machine");
    set_vdp_address(machine, UINT16_C(0x3FFF), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0xA7));
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x5B));
    REQUIRE(machine->vdp.address == 1,
            "14-bit VDP write address did not wrap from $3FFF to $0000");

    set_vdp_address(machine, UINT16_C(0x3FFF), true);
    actual = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0));
    REQUIRE(actual == UINT8_C(0xA7),
            "read-address command did not prefetch the addressed VRAM byte");
    actual = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0));
    REQUIRE(actual == UINT8_C(0x5B),
            "buffered VDP data read did not wrap and prefetch the next byte");

    set_vdp_address(machine, UINT16_C(0x0020), false);
    (void)service_io(machine, UINT16_C(0xC0A0), true, UINT8_C(0x6A));
    set_vdp_address(machine, UINT16_C(0x0020), true);
    {
        const uint64_t pins = Z80_MAKE_PINS(Z80_IORQ | Z80_RD, UINT16_C(0x47A0), 0);
        uint64_t first;
        uint64_t held;
        (void)cv_bus_service(machine, 0);
        first = cv_bus_service(machine, pins);
        held = cv_bus_service(machine, pins);
        REQUIRE(Z80_GET_DATA(first) == UINT8_C(0x6A) &&
                    Z80_GET_DATA(held) == UINT8_C(0x6A) && machine->vdp.address == UINT16_C(0x0022) &&
                    machine->test_io_dispatches[CV_TEST_IO_A0_READ_DATA] == 3,
                "held mirrored read dispatched twice or advanced the address twice");
        (void)cv_bus_service(machine, 0);
    }
    set_vdp_address(machine, UINT16_C(0x0030), false);
    {
        const uint64_t pins = Z80_MAKE_PINS(Z80_IORQ | Z80_WR, UINT16_C(0x91A0), UINT8_C(0xBA));
        (void)cv_bus_service(machine, 0);
        (void)cv_bus_service(machine, pins);
        (void)cv_bus_service(machine, pins);
        REQUIRE(machine->vdp.vram[UINT16_C(0x0030)] == UINT8_C(0xBA) &&
                    machine->vdp.address == UINT16_C(0x0031),
                "held mirrored write applied the data transfer more than once");
        (void)cv_bus_service(machine, 0);
    }

    write_vdp_register(machine, 7, UINT8_C(0x24));
    REQUIRE(machine->vdp.registers[7] == UINT8_C(0x24) &&
                !machine->vdp.control_pending,
            "two-byte VDP register write did not consume both control transfers");
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    REQUIRE(machine->vdp.control_pending,
            "first control byte did not hold the VDP latch open");
    (void)service_io(machine, UINT16_C(0x00A1), false, 0);
    REQUIRE(!machine->vdp.control_pending,
            "status read did not cancel an incomplete control command");
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x11));
    REQUIRE(machine->vdp.registers[7] == UINT8_C(0x24),
            "a lone control byte incorrectly committed a register value");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_status_fs_and_control_latch(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t status;

    REQUIRE(make_machine(&machine), "could not create status/FS machine");
    machine->vdp.status = UINT8_C(0xE5);
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == UINT8_C(0xE5) && machine->vdp.status == UINT8_C(0x05) &&
                !machine->vdp.control_pending,
            "status read did not return the pre-clear byte, preserve FS, or clear the latch");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0)) == UINT8_C(0x05),
            "second status read did not observe the preserved FS-only byte");

    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    REQUIRE(machine->vdp.control_pending,
            "first control byte did not hold the VDP latch open");
    (void)service_io(machine, UINT16_C(0x00A0), false, 0);
    REQUIRE(!machine->vdp.control_pending,
            "data read did not cancel an incomplete control command");

    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    REQUIRE(machine->vdp.control_pending,
            "first control byte did not hold the VDP latch open");
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x11));
    REQUIRE(!machine->vdp.control_pending,
            "data write did not cancel an incomplete control command");

    set_vdp_address(machine, UINT16_C(0x0040), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0xAB));
    REQUIRE(machine->vdp.read_buffer == UINT8_C(0xAB),
            "data write did not update the read-ahead buffer");
    set_vdp_address(machine, UINT16_C(0x0040), true);
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0)) == UINT8_C(0xAB),
            "write-then-read did not return the written byte");

    write_vdp_register(machine, 1, UINT8_C(0x20));
    machine->vdp.status = UINT8_C(0x60);
    REQUIRE(!cv_vdp_nmi_pending(machine),
            "5S or C asserted the VDP NMI level");
    machine->vdp.status = UINT8_C(0xE0);
    REQUIRE(cv_vdp_nmi_pending(machine),
            "F with IE did not assert the VDP NMI level");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_status_timing_and_enable(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t status;

    REQUIRE(blank != NULL, "could not allocate timing test cartridge");
    REQUIRE(make_machine(&machine), "could not create timing test machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load timing test cartridge");
    REQUIRE(advance_exact(machine, UINT64_C(43775)),
            "could not advance to one tick before the active-field end");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE((status & UINT8_C(0x80)) == 0,
            "F status appeared before tick 43776");
    REQUIRE(advance_exact(machine, 1),
            "could not advance across the active-field end");
    write_vdp_register(machine, 1, UINT8_C(0x20));
    REQUIRE(cv_vdp_nmi_pending(machine),
            "enabling IE while F is pending did not assert the VDP NMI level");
    write_vdp_register(machine, 1, UINT8_C(0x00));
    REQUIRE(!cv_vdp_nmi_pending(machine) && (machine->vdp.status & UINT8_C(0x80)) != 0,
            "disabling IE did not deassert the line while preserving pending F");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == UINT8_C(0x80) && !cv_vdp_nmi_pending(machine),
            "status read did not return and clear F and deassert the NMI level");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0)) == 0,
            "cleared F status reappeared without a new field event");
    REQUIRE(advance_exact(machine, UINT64_C(59735)),
            "could not advance to one tick before the second active-field end");
    REQUIRE((machine->vdp.status & UINT8_C(0x80)) == 0,
            "second F event appeared before tick 103512");
    REQUIRE(advance_exact(machine, 1) && (machine->vdp.status & UINT8_C(0x80)) != 0,
            "second F event did not repeat at tick 103512");
    write_vdp_register(machine, 1, UINT8_C(0x20));
    REQUIRE(cv_vdp_nmi_pending(machine),
            "later IE enable did not assert a new pending VDP NMI level");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0)) == UINT8_C(0x80) &&
                !cv_vdp_nmi_pending(machine),
            "second status acknowledgement did not clear the pending line");
    REQUIRE(advance_exact(machine, UINT64_C(15959)) &&
                machine->vdp.completed_frame_number == 1,
            "second field published before tick 119472");
    REQUIRE(advance_exact(machine, 1) && machine->vdp.completed_frame_number == 2 &&
                machine->vdp.completed_at_tick == UINT64_C(119472),
            "second field did not publish exactly at tick 119472");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sustained_nmi_edge_and_acknowledgement(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    const uint8_t handler[] = {
        UINT8_C(0x3A), UINT8_C(0x80), UINT8_C(0x60), /* LD A,($6080) */
        UINT8_C(0x3C),                               /* INC A */
        UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
        UINT8_C(0xED), UINT8_C(0x45)                /* RETN, deliberately no status read */
    };
    size_t position = 0;
    size_t index;
    uint8_t count = 0;
    uint8_t status;

    REQUIRE(cart != NULL, "could not allocate sustained-NMI guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    for (index = 0; index < sizeof(handler); ++index) {
        cart[position++] = UINT8_C(0x3E); /* LD A,n */
        cart[position++] = handler[index];
        cart[position++] = UINT8_C(0x32); /* LD ($6000+index),A */
        cart[position++] = (uint8_t)index;
        cart[position++] = UINT8_C(0x60);
    }
    cart[position++] = UINT8_C(0x3E); /* LD A,$20; OUT ($A1),A */
    cart[position++] = UINT8_C(0x20);
    cart[position++] = UINT8_C(0xD3);
    cart[position++] = UINT8_C(0xA1);
    cart[position++] = UINT8_C(0x3E); /* LD A,$81; OUT ($A1),A */
    cart[position++] = UINT8_C(0x81);
    cart[position++] = UINT8_C(0xD3);
    cart[position++] = UINT8_C(0xA1);
    cart[position++] = UINT8_C(0x76); /* HALT; JR back to HALT after NMI */
    cart[position++] = UINT8_C(0x18);
    cart[position++] = UINT8_C(0xFD);
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES, "sustained-NMI guest exceeded cartridge");
    REQUIRE(make_machine(&machine), "could not create sustained-NMI machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sustained-NMI guest");
    REQUIRE(advance_exact(machine, UINT64_C(43776)),
            "could not advance to the first F event");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK && count == 0,
            "NMI handler ran before the CPU observed the newly raised VDP level");
    REQUIRE(advance_exact(machine, 64) &&
                cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK &&
                count == UINT8_C(1),
            "first VDP NMI edge did not reach the RAM handler");
    REQUIRE(advance_exact(machine, UINT64_C(103512) - machine->guest_ticks) &&
                cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK &&
                count == UINT8_C(1),
            "sustained uncleared F level retriggered the NMI handler");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == UINT8_C(0x80), "guest-visible status acknowledgement missed pending F");
    REQUIRE(advance_exact(machine, 1), "CPU did not sample the deasserted NMI level");
    REQUIRE(advance_exact(machine, UINT64_C(163248) - machine->guest_ticks) &&
                advance_exact(machine, 64) &&
                cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK &&
                count == UINT8_C(2),
            "acknowledgement did not permit one new NMI edge on the next field");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int frame_info_equals(const cv_video_frame_info *info, uint64_t number,
                             uint64_t tick) {
    return info->width == CV_VIDEO_WIDTH && info->height == CV_VIDEO_HEIGHT &&
           info->row_bytes == CV_VIDEO_ROW_BYTES &&
           info->pixel_bytes == CV_VIDEO_PIXEL_BYTES &&
           info->format == CV_VIDEO_FORMAT_PALETTE_INDEX8 &&
           info->frame_number == number && info->completed_at_tick == tick;
}

static int frame_info_padding_is_zero(const cv_video_frame_info *info) {
    const unsigned char *representation = (const unsigned char *)info;
    size_t byte;

    for (byte = 0; byte < sizeof(*info); ++byte) {
#define FRAME_INFO_COVERS(member) \
        (byte >= offsetof(cv_video_frame_info, member) && \
         byte - offsetof(cv_video_frame_info, member) < sizeof(info->member))
        const int belongs_to_member = FRAME_INFO_COVERS(width) || FRAME_INFO_COVERS(height) ||
                                      FRAME_INFO_COVERS(row_bytes) ||
                                      FRAME_INFO_COVERS(pixel_bytes) ||
                                      FRAME_INFO_COVERS(format) ||
                                      FRAME_INFO_COVERS(frame_number) ||
                                      FRAME_INFO_COVERS(completed_at_tick);
#undef FRAME_INFO_COVERS
        if (!belongs_to_member && representation[byte] != 0) return 0;
    }
    return 1;
}

static void seed_pattern_zero_display(cv_machine *machine, uint8_t color_byte) {
    cv_vdp_state *vdp = &machine->vdp;
    size_t index;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    for (index = 0; index < 8; ++index) vdp->vram[index] = UINT8_C(0xF0);
    for (index = 0; index < 768; ++index) vdp->vram[UINT16_C(0x1800) + index] = 0;
    vdp->vram[UINT16_C(0x3FC0)] = color_byte;
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0);
    vdp->registers[0] = 0;
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x16); /* low four bits select $1800 */
    vdp->registers[3] = UINT8_C(0xFF);
    vdp->registers[4] = UINT8_C(0x08); /* low three bits select pattern base zero */
    vdp->registers[5] = UINT8_C(0xB6); /* low seven bits select SAT at $1B00 */
    vdp->registers[7] = UINT8_C(0x04);
    vdp->address = UINT16_C(0x3FC0);
}

static void seed_graphics_i_edges(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[0] = UINT8_C(0xF0); /* pattern zero: foreground in left half */
    vdp->vram[1] = UINT8_C(0x80); /* next scanline: first pixel only */
    vdp->vram[8u * 8u] = UINT8_C(0x00); /* pattern eight is transparent */
    vdp->vram[UINT16_C(0x1800)] = 0;
    vdp->vram[UINT16_C(0x1801)] = 8;
    vdp->vram[UINT16_C(0x1802)] = 8;
    vdp->vram[UINT16_C(0x1808)] = 0;
    vdp->vram[UINT16_C(0x3FC0)] = UINT8_C(0x20); /* fg 2, transparent bg */
    vdp->vram[UINT16_C(0x3FC1)] = 0; /* pattern eight resolves through backdrop */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0);
    vdp->registers[0] = 0;
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x16); /* name base mask -> $1800 */
    vdp->registers[3] = UINT8_C(0xFF); /* color base mask -> $3FC0 */
    vdp->registers[4] = UINT8_C(0x08); /* pattern base mask -> $0000 */
    vdp->registers[5] = UINT8_C(0xB6); /* SAT base mask -> $1B00 */
    vdp->registers[7] = UINT8_C(0x04);
}

/* Graphics II block-boundary scene: zero name bytes select character codes
   $000, $100 and $200 for the three screen thirds; pattern and color rows match
   the frozen graphics-ii-oracle block_boundaries case. */
static void seed_graphics_ii_block_boundaries(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x0000)] = UINT8_C(0xFF); /* pattern $000 row 0 */
    vdp->vram[UINT16_C(0x0800)] = UINT8_C(0x0F); /* pattern $100 row 0 */
    vdp->vram[UINT16_C(0x0807)] = UINT8_C(0xFF); /* pattern $100 row 7 */
    vdp->vram[UINT16_C(0x1000)] = UINT8_C(0xF0); /* pattern $200 row 0 */
    vdp->vram[UINT16_C(0x2000)] = UINT8_C(0x21); /* color $000 row 0 */
    vdp->vram[UINT16_C(0x2007)] = UINT8_C(0x0A); /* color $000 row 7 */
    vdp->vram[UINT16_C(0x2800)] = UINT8_C(0x43); /* color $100 row 0 */
    vdp->vram[UINT16_C(0x2807)] = UINT8_C(0x70); /* color $100 row 7 */
    vdp->vram[UINT16_C(0x3000)] = UINT8_C(0x65); /* color $200 row 0 */
    vdp->vram[UINT16_C(0x3007)] = UINT8_C(0x0B); /* color $200 row 7 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
    vdp->registers[0] = UINT8_C(0x02); /* Graphics II, external video off */
    vdp->registers[1] = UINT8_C(0x40); /* display enable */
    vdp->registers[2] = UINT8_C(0x06); /* name base $1800 */
    vdp->registers[3] = UINT8_C(0xFF); /* color base $2000, full mask */
    vdp->registers[4] = UINT8_C(0x03); /* pattern base $0000, full mask */
    vdp->registers[5] = UINT8_C(0xB6); /* SAT base $1B00 */
    vdp->registers[7] = UINT8_C(0x04); /* backdrop index four */
}

/* R4 bit 2 selects pattern base $2000; R3 bit 7 clear keeps color at $0000. */
static void seed_graphics_ii_pattern_base_high(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x2000)] = UINT8_C(0x80); /* pattern $000 row 0 */
    vdp->vram[UINT16_C(0x0000)] = UINT8_C(0x3C); /* color $000 row 0 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
    vdp->registers[0] = UINT8_C(0x02);
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x06); /* name base $1800 */
    vdp->registers[3] = UINT8_C(0x7F); /* color base $0000, full color mask */
    vdp->registers[4] = UINT8_C(0x07); /* pattern base $2000, full high mask */
    vdp->registers[5] = UINT8_C(0xB6);
    vdp->registers[7] = UINT8_C(0x04);
}

/* R3 bit 7 selects color base $2000; R4 bit 2 clear keeps patterns at $0000. */
static void seed_graphics_ii_color_base_high(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x0000)] = UINT8_C(0x80); /* pattern $000 row 0 */
    vdp->vram[UINT16_C(0x2000)] = UINT8_C(0x4D); /* color $000 row 0 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
    vdp->registers[0] = UINT8_C(0x02);
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x06);
    vdp->registers[3] = UINT8_C(0xFF); /* color base $2000, full color mask */
    vdp->registers[4] = UINT8_C(0x03); /* pattern base $0000, full high mask */
    vdp->registers[5] = UINT8_C(0xB6);
    vdp->registers[7] = UINT8_C(0x04);
}

/* Zero R4 high mask and R3 low mask fold block-1/2 names onto chars 3 and 5. */
static void seed_graphics_ii_char_mask_zero(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x1900)] = UINT8_C(0x05); /* name index $100 */
    vdp->vram[UINT16_C(0x1A00)] = UINT8_C(0x03); /* name index $200 */
    vdp->vram[UINT16_C(0x0028)] = UINT8_C(0x80); /* pattern 5 row 0 */
    vdp->vram[UINT16_C(0x2028)] = UINT8_C(0x67); /* color 5 row 0 */
    vdp->vram[UINT16_C(0x0018)] = UINT8_C(0x40); /* pattern 3 row 0 */
    vdp->vram[UINT16_C(0x2018)] = UINT8_C(0x89); /* color 3 row 0 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
    vdp->registers[0] = UINT8_C(0x02);
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x06);
    vdp->registers[3] = UINT8_C(0x80); /* color base $2000, zero low mask */
    vdp->registers[4] = UINT8_C(0x00); /* pattern base $0000, zero high mask */
    vdp->registers[5] = UINT8_C(0xB6);
    vdp->registers[7] = UINT8_C(0x04);
}

/* R2 $0F places the name table at $3C00; row 191 x 255 reads entry 767. */
static void seed_graphics_ii_name_extent(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x3EFF)] = UINT8_C(0x01); /* last name entry */
    vdp->vram[UINT16_C(0x100F)] = UINT8_C(0x01); /* pattern $201 row 7 */
    vdp->vram[UINT16_C(0x300F)] = UINT8_C(0xCD); /* color $201 row 7 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
    vdp->registers[0] = UINT8_C(0x02);
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[2] = UINT8_C(0x0F); /* name base $3C00 */
    vdp->registers[3] = UINT8_C(0xFF);
    vdp->registers[4] = UINT8_C(0x03);
    vdp->registers[5] = UINT8_C(0xB6);
    vdp->registers[7] = UINT8_C(0x04);
}

/* A zeroed Graphics II configuration renders only the R7 backdrop. */
static void seed_graphics_ii_zeroed(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    memset(vdp->registers, 0, sizeof(vdp->registers));
    vdp->registers[0] = UINT8_C(0x02);
    vdp->registers[1] = UINT8_C(0x40);
    vdp->registers[5] = UINT8_C(0xB6); /* SAT base $1B00 */
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0); /* terminate the empty SAT */
}

/* Two sprites composite over the block-boundary background on row zero. */
static void seed_sat_entry(cv_vdp_state *vdp, unsigned int entry, uint8_t y,
                           uint8_t x, uint8_t name, uint8_t color);

static void seed_graphics_ii_sprite_composite(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    seed_graphics_ii_block_boundaries(machine);
    vdp->registers[6] = UINT8_C(0x02); /* sprite pattern base $1000 */
    vdp->vram[UINT16_C(0x1000)] = UINT8_C(0xF0); /* sprite pattern 0 row 0 */
    vdp->vram[UINT16_C(0x1008)] = UINT8_C(0x0F); /* sprite pattern 1 row 0 */
    seed_sat_entry(vdp, 0, UINT8_C(0xFF), UINT8_C(0x00), UINT8_C(0x00), UINT8_C(0x0A));
    seed_sat_entry(vdp, 1, UINT8_C(0xFF), UINT8_C(0x08), UINT8_C(0x01), UINT8_C(0x0C));
    seed_sat_entry(vdp, 2, UINT8_C(0xD0), 0, 0, 0);
}

static void seed_sprite_base(cv_machine *machine, uint8_t r1) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    vdp->vram[UINT16_C(0x3FC0)] = 0; /* transparent background color byte */
    vdp->registers[0] = 0;
    vdp->registers[1] = r1;
    vdp->registers[2] = UINT8_C(0x16); /* name base $1800 */
    vdp->registers[3] = UINT8_C(0xFF); /* color base $3FC0 */
    vdp->registers[4] = UINT8_C(0x08); /* background pattern base $0000 */
    vdp->registers[5] = UINT8_C(0xB6); /* SAT base $1B00 */
    vdp->registers[6] = UINT8_C(0x02); /* sprite pattern base $1000 */
    vdp->registers[7] = UINT8_C(0x04); /* backdrop index four */
}

static void seed_sat_entry(cv_vdp_state *vdp, unsigned int entry, uint8_t y,
                           uint8_t x, uint8_t name, uint8_t color) {
    const uint16_t address = (uint16_t)(UINT16_C(0x1B00) + entry * 4u);
    vdp->vram[address] = y;
    vdp->vram[address + 1u] = x;
    vdp->vram[address + 2u] = name;
    vdp->vram[address + 3u] = color;
}

static void seed_sprite_pattern_rows(cv_vdp_state *vdp, uint8_t pattern,
                                     uint8_t value) {
    unsigned int row;
    for (row = 0; row < 8; ++row) {
        vdp->vram[UINT16_C(0x1000) + (uint16_t)pattern * 8u + row] = value;
    }
}

static int test_graphics_i_edges_and_backdrop(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate Graphics I edge guest");
    REQUIRE(make_machine(&machine), "could not create Graphics I edge machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics I edge guest");
    seed_graphics_i_edges(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics I edge field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics I edge field did not publish at the full-field boundary");
    REQUIRE(pixels[0] == 2 && pixels[3] == 2 && pixels[4] == 4 && pixels[7] == 4 &&
                pixels[8] == 4 && pixels[16] == 4 && pixels[17] == 4 &&
                pixels[CV_VIDEO_ROW_BYTES] == 2 && pixels[CV_VIDEO_ROW_BYTES + 1] == 4,
            "Graphics I names, row boundaries, color masks, or transparent backdrop differed");

    write_vdp_register(machine, 7, 0);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "zero-backdrop Graphics I field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 2, UINT64_C(119472)) && pixels[4] == 1 &&
                pixels[16] == 1,
            "zero backdrop did not resolve transparent pixels to palette index one");

    write_vdp_register(machine, 1, 0); /* display disabled: qualified backdrop field */
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "display-off backdrop field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 3, UINT64_C(179208)),
            "display-off backdrop field did not remain a supported output");
    for (size_t index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        REQUIRE(pixels[index] == 1,
                "display-off field did not render the zero-register backdrop as black index one");
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* Regression: the stock ColecoVision BIOS sets R1 bit 7 for the console's
   16 KiB VRAM. That is the normal configuration, not a 4 KiB refusal, and it
   must publish a Graphics I frame. */
static int test_16k_selector_supported(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate 16K-selector guest");
    REQUIRE(make_machine(&machine), "could not create 16K-selector machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load 16K-selector guest");
    seed_graphics_i_edges(machine);
    write_vdp_register(machine, 0, UINT8_C(0x00));
    write_vdp_register(machine, 1, UINT8_C(0xC0)); /* 16 KiB VRAM + display on */
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "16K-selector Graphics I field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "the BIOS-style 16K selector was refused instead of publishing a frame");
    REQUIRE(pixels[0] == 2 && pixels[3] == 2 && pixels[4] == 4 && pixels[7] == 4 &&
                pixels[8] == 4 && pixels[16] == 4 && pixels[17] == 4 &&
                pixels[CV_VIDEO_ROW_BYTES] == 2 && pixels[CV_VIDEO_ROW_BYTES + 1] == 4,
            "the 16K-selector frame differed from the independent Graphics I edges");
    REQUIRE(machine->vdp.completed_supported,
            "the 16K-selector field was marked unsupported");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_block_boundaries(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    size_t x;

    REQUIRE(blank != NULL, "could not allocate Graphics II block guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II block machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II block guest");
    seed_graphics_ii_block_boundaries(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II block-boundary field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II block-boundary field did not publish at the full-field boundary");
    for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
        REQUIRE(pixels[x] == 2,
                "Graphics II first-block row zero did not use the $000 color byte");
        REQUIRE(pixels[63u * CV_VIDEO_ROW_BYTES + x] == 10,
                "Graphics II first-block row 63 did not use the $000 row-7 color byte");
        REQUIRE(pixels[64u * CV_VIDEO_ROW_BYTES + x] == ((x & 7u) < 4u ? 3u : 4u),
                "Graphics II second-block row 64 did not select block $100");
        REQUIRE(pixels[127u * CV_VIDEO_ROW_BYTES + x] == 7,
                "Graphics II second-block row 127 did not use the $100 row-7 color byte");
        REQUIRE(pixels[128u * CV_VIDEO_ROW_BYTES + x] == ((x & 7u) < 4u ? 6u : 5u),
                "Graphics II third-block row 128 did not select block $200");
        REQUIRE(pixels[191u * CV_VIDEO_ROW_BYTES + x] == 11,
                "Graphics II third-block row 191 did not use the $200 row-7 color byte");
    }
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0,
            "a background-only Graphics II scene latched 5S or C from its empty SAT");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

enum {
    TEST_TAINT_ILLEGAL = 1,
    TEST_TAINT_EXTERNAL_VIDEO
};

static int test_graphics_ii_pattern_base_high(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate Graphics II pattern-base guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II pattern-base machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II pattern-base guest");
    seed_graphics_ii_pattern_base_high(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II pattern-base field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II pattern-base field did not publish at the full-field boundary");
    REQUIRE(pixels[0] == 3 && pixels[1] == 12,
            "R4 bit 2 did not select the $2000 pattern base");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_color_base_high(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate Graphics II color-base guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II color-base machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II color-base guest");
    seed_graphics_ii_color_base_high(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II color-base field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II color-base field did not publish at the full-field boundary");
    REQUIRE(pixels[0] == 4 && pixels[1] == 13,
            "R3 bit 7 did not select the $2000 color base");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_char_mask_zero(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const size_t row64 = 64u * CV_VIDEO_ROW_BYTES;
    const size_t row128 = 128u * CV_VIDEO_ROW_BYTES;

    REQUIRE(blank != NULL, "could not allocate Graphics II mask guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II mask machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II mask guest");
    seed_graphics_ii_char_mask_zero(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II mask field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II mask field did not publish at the full-field boundary");
    REQUIRE(pixels[row64 + 0] == 6 && pixels[row64 + 1] == 7,
            "zero masks did not fold the block-1 name onto character five");
    REQUIRE(pixels[row128 + 0] == 9 && pixels[row128 + 1] == 8,
            "zero masks did not fold the block-2 name onto character three");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_name_extent(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const size_t last_row = 191u * CV_VIDEO_ROW_BYTES;

    REQUIRE(blank != NULL, "could not allocate Graphics II name-extent guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II name-extent machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II name-extent guest");
    seed_graphics_ii_name_extent(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II name-extent field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II name-extent field did not publish at the full-field boundary");
    REQUIRE(pixels[last_row + 255] == 12 && pixels[last_row + 254] == 13,
            "the last name entry at $3EFF did not drive the x=255, y=191 pixel");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_zeroed(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    size_t x;

    REQUIRE(blank != NULL, "could not allocate Graphics II zeroed guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II zeroed machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II zeroed guest");
    seed_graphics_ii_zeroed(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "zeroed Graphics II field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "zeroed Graphics II field did not publish at the full-field boundary");
    for (x = 0; x < CV_VIDEO_WIDTH; ++x) {
        REQUIRE(pixels[x] == 1,
                "zeroed Graphics II field did not render the zero backdrop as index one");
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_graphics_ii_sprite_composite(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    size_t x;

    REQUIRE(blank != NULL, "could not allocate Graphics II sprite-composite guest");
    REQUIRE(make_machine(&machine), "could not create Graphics II sprite-composite machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Graphics II sprite-composite guest");
    seed_graphics_ii_sprite_composite(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Graphics II sprite-composite field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Graphics II sprite-composite field did not publish at the full-field boundary");
    for (x = 0; x < 4; ++x) {
        REQUIRE(pixels[x] == 10,
                "a non-zero sprite color did not replace the Graphics II pixel");
    }
    for (x = 4; x < 8; ++x) {
        REQUIRE(pixels[x] == 2,
                "a transparent sprite pixel did not leave the Graphics II pixel unchanged");
    }
    for (x = 8; x < 12; ++x) {
        REQUIRE(pixels[x] == 2,
                "the second sprite's transparent pixels did not leave the background unchanged");
    }
    for (x = 12; x < 16; ++x) {
        REQUIRE(pixels[x] == 12,
                "the second sprite's non-zero color did not replace the Graphics II pixel");
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_unsupported_field_taint(unsigned int kind) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    uint8_t previous_pixels[CV_VIDEO_PIXEL_BYTES];
    uint8_t canary_pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    cv_video_frame_info previous_info;
    cv_video_frame_info canary_info;
    uint8_t unsupported_reg = 0;
    uint8_t unsupported_value = 0;
    uint8_t restored_value = 0;
    uint64_t taint_ticks = UINT64_C(3000);
    const char *label = "unknown";

    REQUIRE(blank != NULL, "could not allocate unsupported-field guest");
    REQUIRE(make_machine(&machine), "could not create unsupported-field machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load unsupported-field guest");
    seed_graphics_i_edges(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "qualified field before the taint case did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, previous_pixels, sizeof(previous_pixels),
                                        &previous_info) == CV_STATUS_OK &&
                frame_info_equals(&previous_info, 1, UINT64_C(59736)),
            "qualified field before the taint case was not available");

    if (kind == TEST_TAINT_ILLEGAL) {
        unsupported_reg = 1;
        unsupported_value = UINT8_C(0x58); /* display on plus R1 bits 3 and 4 */
        restored_value = UINT8_C(0x40);
        label = "illegal mode";
    } else {
        unsupported_reg = 0;
        unsupported_value = UINT8_C(0x01); /* external video enabled */
        restored_value = 0;
        label = "external video";
    }

    write_vdp_register(machine, unsupported_reg, unsupported_value);
    REQUIRE(advance_exact(machine, taint_ticks), "unsupported input was not sampled mid-field");
    write_vdp_register(machine, unsupported_reg, restored_value);
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                memcmp(previous_pixels, pixels, sizeof(pixels)) == 0 &&
                frame_info_equals(&info, previous_info.frame_number,
                                  previous_info.completed_at_tick),
            "partial unsupported field replaced the last qualified completed frame");
    REQUIRE(advance_exact(machine, UINT64_C(59736) - taint_ticks),
            "unsupported field did not reach its completion boundary");
    REQUIRE(machine->vdp.field_supported,
            "field taint did not reset after unsupported field completion");
    memset(canary_pixels, UINT8_C(0xA5), sizeof(canary_pixels));
    memset(&canary_info, UINT8_C(0x5A), sizeof(canary_info));
    REQUIRE(cv_machine_copy_video_frame(machine, canary_pixels, sizeof(canary_pixels),
                                        &canary_info) == CV_STATUS_VIDEO_UNSUPPORTED,
            "restoring a supported register before field completion erased its unsupported taint");
    REQUIRE(canary_pixels[0] == UINT8_C(0xA5) &&
                canary_pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA5) &&
                ((const uint8_t *)&canary_info)[0] == UINT8_C(0x5A),
            "unsupported frame refusal changed caller outputs");
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "fully supported recovery field did not complete after taint case");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 3, UINT64_C(179208)),
            "fully supported field did not recover video output after unsupported completion");

cleanup:
    if (!result) fprintf(stderr, "Unsupported-field case: %s\n", label);
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_refused_configurations(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const char *label = "none";
    struct refused_config {
        uint8_t r0;
        uint8_t r1;
        const char *label;
    } cases[] = {
        {UINT8_C(0x01), UINT8_C(0x40), "external video (R0 bit 0)"},
        {UINT8_C(0x00), UINT8_C(0x18), "illegal Text plus Multicolor"},
        {UINT8_C(0x02), UINT8_C(0x08), "illegal Graphics II plus Multicolor"}
    };
    unsigned int index;

    REQUIRE(blank != NULL, "could not allocate refusal-matrix guest");
    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        label = cases[index].label;
        REQUIRE(make_machine(&machine), "could not create refusal-matrix machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load refusal-matrix guest");
        seed_graphics_i_edges(machine);
        write_vdp_register(machine, 0, cases[index].r0);
        write_vdp_register(machine, 1, cases[index].r1);
        REQUIRE(advance_exact(machine, UINT64_C(59736)),
                "a refused configuration field did not complete");
        memset(pixels, UINT8_C(0xA5), sizeof(pixels));
        memset(&info, UINT8_C(0x5A), sizeof(info));
        REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                    CV_STATUS_VIDEO_UNSUPPORTED,
                "a refused configuration published a frame");
        REQUIRE(pixels[0] == UINT8_C(0xA5) &&
                    pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA5) &&
                    ((const uint8_t *)&info)[0] == UINT8_C(0x5A),
                "a refused configuration altered caller outputs");
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    if (!result) fprintf(stderr, "Refused-configuration case: %s\n", label);
    cv_machine_destroy(machine);
    free(blank);
    return result;
}

static int test_display_off_precedence(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const char *label = "none";
    const uint8_t supported_r0[] = {UINT8_C(0x00), UINT8_C(0x02)};
    const char *supported_labels[] = {"Graphics I display off", "Graphics II display off"};
    struct refused_off {
        uint8_t r0;
        uint8_t r1;
        const char *label;
    } refused[] = {
        {UINT8_C(0x01), UINT8_C(0x00), "external video display off"}
    };
    unsigned int index;
    size_t byte;

    REQUIRE(blank != NULL, "could not allocate display-off precedence guest");

    /* Supported display-off fields publish the R7 backdrop. */
    for (index = 0; index < sizeof(supported_r0); ++index) {
        label = supported_labels[index];
        REQUIRE(make_machine(&machine), "could not create display-off machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load display-off guest");
        seed_graphics_i_edges(machine);
        write_vdp_register(machine, 0, supported_r0[index]);
        write_vdp_register(machine, 1, UINT8_C(0x00)); /* display blank */
        write_vdp_register(machine, 7, UINT8_C(0x04)); /* backdrop index four */
        REQUIRE(advance_exact(machine, UINT64_C(59736)),
                "a supported display-off field did not complete");
        REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                    CV_STATUS_OK,
                "a supported display-off field was refused");
        for (byte = 0; byte < CV_VIDEO_PIXEL_BYTES; ++byte) {
            REQUIRE(pixels[byte] == 4,
                    "a supported display-off field did not publish the backdrop");
        }
        cv_machine_destroy(machine);
        machine = NULL;
    }

    /* The BIOS-style 16K selector with display blank also publishes the backdrop. */
    label = "16K display off";
    REQUIRE(make_machine(&machine), "could not create 16K display-off machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load 16K display-off guest");
    seed_graphics_i_edges(machine);
    write_vdp_register(machine, 0, UINT8_C(0x00));
    write_vdp_register(machine, 1, UINT8_C(0x80)); /* 16 KiB VRAM, display blank */
    write_vdp_register(machine, 7, UINT8_C(0x04));
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "a 16K display-off field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK,
            "a 16K display-off field was refused");
    for (byte = 0; byte < CV_VIDEO_PIXEL_BYTES; ++byte) {
        REQUIRE(pixels[byte] == 4,
                "a 16K display-off field did not publish the backdrop");
    }
    cv_machine_destroy(machine);
    machine = NULL;

    /* Unsupported configurations refuse even with display blank. */
    for (index = 0; index < sizeof(refused) / sizeof(refused[0]); ++index) {
        label = refused[index].label;
        REQUIRE(make_machine(&machine), "could not create refused display-off machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load refused display-off guest");
        seed_graphics_i_edges(machine);
        write_vdp_register(machine, 0, refused[index].r0);
        write_vdp_register(machine, 1, refused[index].r1);
        write_vdp_register(machine, 7, UINT8_C(0x04));
        REQUIRE(advance_exact(machine, UINT64_C(59736)),
                "a refused display-off field did not complete");
        memset(pixels, UINT8_C(0xA5), sizeof(pixels));
        memset(&info, UINT8_C(0x5A), sizeof(info));
        REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                    CV_STATUS_VIDEO_UNSUPPORTED,
                "an unsupported display-off field published a backdrop frame");
        REQUIRE(pixels[0] == UINT8_C(0xA5) &&
                    pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA5) &&
                    ((const uint8_t *)&info)[0] == UINT8_C(0x5A),
                "an unsupported display-off field altered caller outputs");
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    if (!result) fprintf(stderr, "Display-off precedence case: %s\n", label);
    cv_machine_destroy(machine);
    free(blank);
    return result;
}

static int test_refused_status_coherence(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t status;

    REQUIRE(blank != NULL, "could not allocate refused-status guest");

    /* IE set: F sets at the field boundary and asserts NMI while refused. */
    REQUIRE(make_machine(&machine), "could not create refused-status machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load refused-status guest");
    seed_graphics_i_edges(machine);
    write_vdp_register(machine, 1, UINT8_C(0x78)); /* illegal mode, display on, IE set */
    REQUIRE(advance_exact(machine, UINT64_C(43776)),
            "a refused illegal-mode field did not reach the F boundary");
    REQUIRE(!machine->vdp.field_supported,
            "the refused-status field was not refused");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_F) != 0,
            "F did not set while the illegal-mode field was refused");
    REQUIRE(cv_vdp_nmi_pending(machine),
            "F with IE did not assert NMI while the field was refused");

    /* A prior 5S/FS/C state and a held control latch are cleared by a read. */
    machine->vdp.status = UINT8_C(0xE5); /* F, 5S, C and FS=5 */
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    REQUIRE(machine->vdp.control_pending,
            "refused-status setup did not leave a partial control command");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == UINT8_C(0xE5) && machine->vdp.status == UINT8_C(0x05) &&
                !machine->vdp.control_pending,
            "a refused-field status read did not return the pre-clear byte, clear F/5S/C and the control latch, or preserve FS");
    REQUIRE(!cv_vdp_nmi_pending(machine),
            "NMI stayed asserted after a status read cleared F");
    cv_machine_destroy(machine);
    machine = NULL;

    /* IE clear: F still sets at the boundary but never asserts NMI. */
    REQUIRE(make_machine(&machine), "could not create IE-clear refused-status machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load IE-clear refused-status guest");
    seed_graphics_i_edges(machine);
    write_vdp_register(machine, 1, UINT8_C(0x58)); /* illegal mode, display on, IE clear */
    REQUIRE(advance_exact(machine, UINT64_C(43776)),
            "a refused IE-clear illegal-mode field did not reach the F boundary");
    REQUIRE(!machine->vdp.field_supported,
            "the IE-clear refused-status field was not refused");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_F) != 0,
            "F did not set while the IE-clear illegal-mode field was refused");
    REQUIRE(!cv_vdp_nmi_pending(machine),
            "F without IE asserted NMI while the field was refused");
    machine->vdp.status = UINT8_C(0xE5);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == UINT8_C(0xE5) && machine->vdp.status == UINT8_C(0x05) &&
                !machine->vdp.control_pending && !cv_vdp_nmi_pending(machine),
            "the IE-clear refused-field status read was incoherent");

cleanup:
    cv_machine_destroy(machine);
    free(blank);
    return result;
}

static int test_refused_no_sprite_work(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    const char *label = "none";
    struct refused_work {
        uint8_t r0;
        uint8_t r1;
        const char *label;
    } cases[] = {
        {UINT8_C(0x00), UINT8_C(0x58), "illegal mode"},
        {UINT8_C(0x01), UINT8_C(0x40), "external video"}
    };
    unsigned int index;

    REQUIRE(blank != NULL, "could not allocate refused-work guest");
    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        label = cases[index].label;
        /* A fresh machine per configuration keeps the work counters at zero. */
        REQUIRE(make_machine(&machine), "could not create refused-work machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load refused-work guest");
        seed_pattern_zero_display(machine, UINT8_C(0x24));
        machine->vdp.vram[UINT16_C(0x1B00)] = UINT8_C(0x10); /* a present sprite Y */
        machine->vdp.vram[UINT16_C(0x1B04)] = UINT8_C(0xD0); /* terminator */
        write_vdp_register(machine, 0, cases[index].r0);
        write_vdp_register(machine, 1, cases[index].r1);
        REQUIRE(advance_exact(machine, UINT64_C(59736)),
                "a refused field with a present SAT did not complete");
        REQUIRE(machine->vdp.work.sat_scans == 0 &&
                    machine->vdp.work.sprite_pattern_bytes == 0 &&
                    machine->vdp.work.occupancy_tests == 0,
                "a field refused from its first active line evaluated sprites");
        REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0,
                "a field refused from its first active line set 5S or C");
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    if (!result) fprintf(stderr, "Refused no-sprite-work case: %s\n", label);
    cv_machine_destroy(machine);
    free(blank);
    return result;
}

static int test_sat_present_graphics_i_publishes(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate SAT-present guest");
    REQUIRE(make_machine(&machine), "could not create SAT-present machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load SAT-present guest");
    seed_pattern_zero_display(machine, UINT8_C(0x24));
    machine->vdp.vram[UINT16_C(0x1B00)] = UINT8_C(0x10); /* a present sprite Y */
    machine->vdp.vram[UINT16_C(0x1B04)] = UINT8_C(0xD0);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "SAT-present Graphics I field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "a SAT-present Graphics I field was refused instead of published");
    REQUIRE(machine->vdp.completed_frame_number == 1,
            "SAT-present Graphics I field did not advance the frame number");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_single_8x8(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate single-sprite guest");
    REQUIRE(make_machine(&machine), "could not create single-sprite machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load single-sprite guest");
    seed_sprite_base(machine, UINT8_C(0x40));
    machine->vdp.vram[UINT16_C(0x1000)] = UINT8_C(0x80);
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), UINT8_C(0x20), 0, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0, 0, 0);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "single-sprite field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "single-sprite field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10),
            "single sprite pixel at (32,17) was not color 10");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(4),
            "background pixel adjacent to the single sprite changed");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_geometry_boundaries(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate sprite-boundary guest");
    REQUIRE(make_machine(&machine), "could not create sprite-boundary machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sprite-boundary guest");

    /* Y boundaries: each visible sprite is a one-pixel vertical bar. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x00), 0x00, 0x00, UINT8_C(0x08));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x01), 0x0A, 0x00, UINT8_C(0x09));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xFF), 0x14, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 3, UINT8_C(0xFE), 0x1E, 0x00, UINT8_C(0x0B));
    seed_sat_entry(&machine->vdp, 4, UINT8_C(0xF8), 0x28, 0x00, UINT8_C(0x0C));
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0xF7), 0x32, 0x00, UINT8_C(0x0D));
    seed_sat_entry(&machine->vdp, 6, UINT8_C(0xC0), 0x3C, 0x00, UINT8_C(0x0E));
    seed_sat_entry(&machine->vdp, 7, UINT8_C(0xD1), 0x46, 0x00, UINT8_C(0x0F));
    seed_sat_entry(&machine->vdp, 8, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "Y-boundary field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "Y-boundary field did not publish");
    REQUIRE(pixels[1u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(8),
            "Y=$00 did not place the sprite one line below the top");
    REQUIRE(pixels[2u * CV_VIDEO_ROW_BYTES + 10u] == UINT8_C(9),
            "Y=$01 did not place the sprite two lines below the top");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[1u * CV_VIDEO_ROW_BYTES + 10u] == UINT8_C(4),
            "Y=$00 or Y=$01 drew above its stored top");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 20u] == UINT8_C(10),
            "Y=$FF did not place the sprite on line 0");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 30u] == UINT8_C(11) &&
                pixels[6u * CV_VIDEO_ROW_BYTES + 30u] == UINT8_C(11) &&
                pixels[7u * CV_VIDEO_ROW_BYTES + 30u] == UINT8_C(4),
            "Y=$FE did not hide only its top row and show lines 0-6");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 40u] == UINT8_C(12) &&
                pixels[1u * CV_VIDEO_ROW_BYTES + 40u] == UINT8_C(4),
            "Y=$F8 did not show only line 0");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 50u] == UINT8_C(4) &&
                pixels[0u * CV_VIDEO_ROW_BYTES + 60u] == UINT8_C(4) &&
                pixels[0u * CV_VIDEO_ROW_BYTES + 70u] == UINT8_C(4),
            "Y=$F7, $C0 or $D1 drew a pixel instead of hiding its own sprite");

    /* Y $80-$DF is the normal lower half, not negative top bleed-in. A sprite
       at $90 starts on line 145; $BE starts on line 191, the last active line. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x90), 0x00, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xBE), 0x0A, 0x00, UINT8_C(0x0B));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "lower-half Y field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 2, UINT64_C(119472)),
            "lower-half Y field did not publish");
    REQUIRE(pixels[145u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(10),
            "Y=$90 did not place the sprite on line 145 (lower-half sprite hidden)");
    REQUIRE(pixels[191u * CV_VIDEO_ROW_BYTES + 10u] == UINT8_C(11),
            "Y=$BE did not place the sprite on the last active line 191");
    REQUIRE(pixels[144u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[190u * CV_VIDEO_ROW_BYTES + 10u] == UINT8_C(4),
            "lower-half Y sprites drew above their stored top");

    /* X edges: raw X places the pattern at the exact left and right edges. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x00, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x10), 0xFF, 0x00, UINT8_C(0x0C));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "X-edge field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 3, UINT64_C(179208)),
            "X-edge field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 255u] == UINT8_C(12) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 1u] == UINT8_C(4),
            "X=0 or X=255 did not place the sprite at the exact edge");

    /* Early clock shifts X left by exactly 32 pixels. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x20), 0x00, 0x00, UINT8_C(0x8A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x30), 0x20, 0x00, UINT8_C(0x8C));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "early-clock field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 4, UINT64_C(238944)),
            "early-clock field did not publish");
    REQUIRE(pixels[33u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[33u * CV_VIDEO_ROW_BYTES + 1u] == UINT8_C(4),
            "early clock at X=0 did not render off-screen left");
    REQUIRE(pixels[49u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(12) &&
                pixels[49u * CV_VIDEO_ROW_BYTES + 1u] == UINT8_C(4),
            "early clock at X=32 did not render starting at x=0");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_geometry_sizes(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate sprite-size guest");
    REQUIRE(make_machine(&machine), "could not create sprite-size machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sprite-size guest");

    /* 16x16 column-major TL, BL, TR, BR with a masked pattern name. */
    seed_sprite_base(machine, UINT8_C(0x42));
    seed_sprite_pattern_rows(&machine->vdp, 4, UINT8_C(0x00));
    seed_sprite_pattern_rows(&machine->vdp, 5, UINT8_C(0x00));
    seed_sprite_pattern_rows(&machine->vdp, 6, UINT8_C(0x00));
    seed_sprite_pattern_rows(&machine->vdp, 7, UINT8_C(0x00));
    machine->vdp.vram[UINT16_C(0x1020)] = UINT8_C(0x80); /* TL row 0 */
    machine->vdp.vram[UINT16_C(0x1028)] = UINT8_C(0x40); /* BL row 8 */
    machine->vdp.vram[UINT16_C(0x1030)] = UINT8_C(0x08); /* TR row 0 */
    machine->vdp.vram[UINT16_C(0x1038)] = UINT8_C(0x01); /* BR row 8 */
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x20, UINT8_C(0x05), UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "16x16 field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "16x16 field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 44u] == UINT8_C(10),
            "16x16 top-left or top-right quadrant was misplaced");
    REQUIRE(pixels[25u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(10) &&
                pixels[25u * CV_VIDEO_ROW_BYTES + 47u] == UINT8_C(10),
            "16x16 bottom-left or bottom-right quadrant was misplaced");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(4) &&
                pixels[25u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(4),
            "16x16 quadrants bled into adjacent columns");

    /* 8x8 magnification: each set bit is an exact 2x2 block. */
    seed_sprite_base(machine, UINT8_C(0x41));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x20, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "8x8 magnified field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 2, UINT64_C(119472)),
            "8x8 magnified field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(10) &&
                pixels[18u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[18u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(10),
            "8x8 magnification did not expand a set bit to a 2x2 block");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 34u] == UINT8_C(4) &&
                pixels[32u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[33u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(4),
            "8x8 magnification rounded the block width or line span");

    /* 16x16 magnification: each quadrant bit is an exact 2x2 block. */
    seed_sprite_base(machine, UINT8_C(0x43));
    machine->vdp.vram[UINT16_C(0x1020)] = UINT8_C(0x80);
    machine->vdp.vram[UINT16_C(0x1028)] = UINT8_C(0x40);
    machine->vdp.vram[UINT16_C(0x1030)] = UINT8_C(0x08);
    machine->vdp.vram[UINT16_C(0x1038)] = UINT8_C(0x01);
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x20, UINT8_C(0x05), UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "16x16 magnified field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 3, UINT64_C(179208)),
            "16x16 magnified field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 56u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 57u] == UINT8_C(10),
            "16x16 magnified top quadrants were misplaced");
    REQUIRE(pixels[33u * CV_VIDEO_ROW_BYTES + 34u] == UINT8_C(10) &&
                pixels[33u * CV_VIDEO_ROW_BYTES + 35u] == UINT8_C(10) &&
                pixels[33u * CV_VIDEO_ROW_BYTES + 62u] == UINT8_C(10) &&
                pixels[33u * CV_VIDEO_ROW_BYTES + 63u] == UINT8_C(10),
            "16x16 magnified bottom quadrants were misplaced");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 34u] == UINT8_C(4) &&
                pixels[48u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(4),
            "16x16 magnification rounded the block width or line span");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_geometry_priority(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate sprite-priority guest");
    REQUIRE(make_machine(&machine), "could not create sprite-priority machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sprite-priority guest");

    /* Two overlapping sprites: the lower SAT index wins every shared pixel. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x20, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x10), 0x21, 0x00, UINT8_C(0x0C));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "priority field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "priority field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 33u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 35u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 36u] == UINT8_C(12) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 37u] == UINT8_C(4),
            "overlapping sprites did not resolve to the lower SAT index");

    /* Edge-touching sprites at X=0 and X=8 do not merge or collide. Clear the
       previous scene's C latch so the assertion below proves this field. */
    machine->vdp.status = 0;
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xFF));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0x10), 0x00, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x10), 0x08, 0x00, UINT8_C(0x0C));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "edge-touching field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 2, UINT64_C(119472)),
            "edge-touching field did not publish");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0,
            "edge-touching sprites set collision occupancy");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 7u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 8u] == UINT8_C(12) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 15u] == UINT8_C(12) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 16u] == UINT8_C(4),
            "edge-touching sprites merged or bled into adjacent pixels");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_geometry_terminators(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate sprite-terminator guest");
    REQUIRE(make_machine(&machine), "could not create sprite-terminator machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sprite-terminator guest");

    /* $C0 hides only its own sprite; a later entry still draws. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xC0), 0x00, 0x00, UINT8_C(0x0E));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0x10), 0x20, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "$C0 terminator field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "$C0 terminator field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4),
            "$C0 was treated as a terminator instead of hiding only its own sprite");

    /* An empty table draws nothing. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "empty-table field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 2, UINT64_C(119472)),
            "empty-table field did not publish");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(4),
            "an empty sprite table drew a sprite");

    /* A first-entry $D0 still terminates. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "$D0 terminator field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 3, UINT64_C(179208)),
            "$D0 terminator field did not publish");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(4),
            "a first-entry $D0 did not terminate the sprite scan");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_sprite_geometry_entry_31(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    unsigned int entry;

    REQUIRE(blank != NULL, "could not allocate entry-31 guest");
    REQUIRE(make_machine(&machine), "could not create entry-31 machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load entry-31 guest");
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0x80));
    for (entry = 0; entry < 31; ++entry) {
        seed_sat_entry(&machine->vdp, entry, UINT8_C(0xC0), 0x00, 0x00, UINT8_C(0x0E));
    }
    seed_sat_entry(&machine->vdp, 31, UINT8_C(0x10), 0x20, 0x00, UINT8_C(0x0A));
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "entry-31 field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "entry-31 field did not publish");
    REQUIRE(pixels[17u * CV_VIDEO_ROW_BYTES + 32u] == UINT8_C(10) &&
                pixels[17u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(4),
            "the SAT scan did not reach and draw entry 31");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static void seed_five_sprite_scene(cv_machine *machine, uint8_t y) {
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, y, 0x00, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 1, y, 0x20, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 2, y, 0x40, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 3, y, 0x60, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 4, y, 0x80, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0xD0), 0x00, 0x00, 0x00);
}

static int test_five_sprite_guest_trace(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;
    uint8_t value;

    REQUIRE(cart != NULL, "could not allocate five-sprite status guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_store_a(cart, &position, UINT16_C(0x6100));
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_store_a(cart, &position, UINT16_C(0x6101));
    cart[position++] = UINT8_C(0x76); /* HALT */
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "five-sprite status guest exceeded the fixed cartridge extent");
    REQUIRE(make_machine(&machine), "could not create five-sprite status machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load five-sprite status guest");
    seed_five_sprite_scene(machine, UINT8_C(0xFF));
    REQUIRE(advance_exact(machine, UINT64_C(1000)),
            "five-sprite status guest did not complete within its fixed budget");
    REQUIRE(machine->pins & Z80_HALT,
            "CPU did not execute the five-sprite status guest through HALT");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                value == UINT8_C(0x44),
            "guest status read did not observe 5S with FS four");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6101), &value) == CV_STATUS_OK &&
                value == UINT8_C(0x04),
            "second status read did not observe FS preserved after 5S cleared");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int test_five_sprite_adjacent_window(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate five-sprite window guest");
    REQUIRE(make_machine(&machine), "could not create five-sprite window machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load five-sprite window guest");
    seed_five_sprite_scene(machine, UINT8_C(0x09));
    REQUIRE(advance_exact(machine, UINT64_C(2280)),
            "could not reach the fifth-sprite line boundary");
    REQUIRE(machine->vdp.raster_line == 10 && machine->vdp.raster_dot == 0,
            "did not reach line ten at dot zero");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) == 0,
            "5S set before the first pixel of the fifth-sprite line");
    REQUIRE(advance_exact(machine, 1),
            "could not sample the first fifth-sprite line pixel");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(4),
            "5S did not set with FS four on the first fifth-sprite line");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_five_sprite_not_drawn(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate visible-fifth guest");
    REQUIRE(make_machine(&machine), "could not create visible-fifth machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load visible-fifth guest");
    /* The first four sprites draw colors 10 through 13. The fifth stores a
       non-zero color 14 but is suppressed, so x 128 through 131 stay backdrop. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x0A));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0x20, 0x00, UINT8_C(0x0B));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xFF), 0x40, 0x00, UINT8_C(0x0C));
    seed_sat_entry(&machine->vdp, 3, UINT8_C(0xFF), 0x60, 0x00, UINT8_C(0x0D));
    seed_sat_entry(&machine->vdp, 4, UINT8_C(0xFF), 0x80, 0x00, UINT8_C(0x0E));
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "visible-fifth field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "visible-fifth field did not publish");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(4),
            "a visible fifth sprite did not set 5S with FS four");
    REQUIRE(pixels[0u * CV_VIDEO_ROW_BYTES + 0u] == UINT8_C(10) &&
                pixels[0u * CV_VIDEO_ROW_BYTES + 96u] == UINT8_C(13) &&
                pixels[0u * CV_VIDEO_ROW_BYTES + 128u] == UINT8_C(4) &&
                pixels[0u * CV_VIDEO_ROW_BYTES + 131u] == UINT8_C(4),
            "the fifth sprite with a non-zero color was drawn");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static void seed_collision_pair(cv_machine *machine, uint8_t y) {
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, y, 0x00, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 1, y, 0x00, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
}

static int test_collision_guest_trace(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;
    uint8_t value;

    REQUIRE(cart != NULL, "could not allocate collision status guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_store_a(cart, &position, UINT16_C(0x6100));
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_store_a(cart, &position, UINT16_C(0x6101));
    cart[position++] = UINT8_C(0x76); /* HALT */
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "collision status guest exceeded the fixed cartridge extent");
    REQUIRE(make_machine(&machine), "could not create collision status machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load collision status guest");
    /* The scan ends at the entry-2 terminator, so FS holds 2 (fs_tracking_cases:
       FS follows the last visited entry); a status read keeps it, so the low bits stay 2. */
    seed_collision_pair(machine, UINT8_C(0xFF));
    REQUIRE(advance_exact(machine, UINT64_C(1000)),
            "collision status guest did not complete within its fixed budget");
    REQUIRE(machine->pins & Z80_HALT,
            "CPU did not execute the collision status guest through HALT");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                value == UINT8_C(0x22),
            "guest status read did not observe the collision bit");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6101), &value) == CV_STATUS_OK &&
                value == UINT8_C(0x02),
            "second status read did not observe C cleared after the read");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int test_collision_adjacent_window(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate collision window guest");
    REQUIRE(make_machine(&machine), "could not create collision window machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load collision window guest");
    seed_collision_pair(machine, UINT8_C(0x09));
    REQUIRE(advance_exact(machine, UINT64_C(2280)),
            "could not reach the collision line boundary");
    REQUIRE(machine->vdp.raster_line == 10 && machine->vdp.raster_dot == 0,
            "did not reach line ten at dot zero");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0,
            "collision set before the first pixel of the collision line");
    REQUIRE(advance_exact(machine, 1),
            "could not sample the first collision line pixel");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) != 0,
            "collision did not set on the collision line");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_collision_visible_area_policy(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate visible-area policy guest");
    REQUIRE(make_machine(&machine), "could not create visible-area policy machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load visible-area policy guest");

    /* Two 16x16 magnified sprites at X 255 overlap only at x 271-272. */
    seed_sprite_base(machine, UINT8_C(0x43));
    machine->vdp.vram[UINT16_C(0x1010)] = UINT8_C(0x80); /* TR row zero. */
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0xFF, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0xFF, 0x00, UINT8_C(0x06));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "off-screen-only overlap field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0,
            "collision occupancy outside the visible area set C");

    /* The terminated control at X 240 overlaps at x 240-255. */
    seed_sprite_base(machine, UINT8_C(0x43));
    machine->vdp.vram[UINT16_C(0x1000)] = UINT8_C(0xFF); /* TL row zero. */
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0xF0, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0xF0, 0x00, UINT8_C(0x06));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "visible-area control field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) != 0,
            "visible overlapping pattern bits did not set C");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_collision_fifth_and_post_d0_excluded(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate exclusion guest");
    REQUIRE(make_machine(&machine), "could not create exclusion machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load exclusion guest");

    /* The suppressed fifth overlaps entry zero but never sets occupancy. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0x20, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xFF), 0x40, 0x00, UINT8_C(0x06));
    seed_sat_entry(&machine->vdp, 3, UINT8_C(0xFF), 0x60, 0x00, UINT8_C(0x07));
    seed_sat_entry(&machine->vdp, 4, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x08));
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "suppressed-fifth field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0,
            "the suppressed fifth sprite set collision occupancy");

    /* The terminated control makes the overlapping pair both displayed. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xFF), 0x40, 0x00, UINT8_C(0x06));
    seed_sat_entry(&machine->vdp, 3, UINT8_C(0xFF), 0x60, 0x00, UINT8_C(0x07));
    seed_sat_entry(&machine->vdp, 4, UINT8_C(0xFF), 0x80, 0x00, UINT8_C(0x08));
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "displayed-overlap control field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) != 0,
            "two displayed overlapping sprites did not set C");

    /* An entry after the $D0 terminator never participates. C persists across
       fields until a status read or reset, so clear it before this scene. */
    machine->vdp.status = 0;
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x05));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x06));
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "post-terminator field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0,
            "a sprite after the $D0 terminator set collision occupancy");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_collision_persistence_and_read_clear(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t status;

    REQUIRE(blank != NULL, "could not allocate collision persistence guest");
    REQUIRE(make_machine(&machine), "could not create collision persistence machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load collision persistence guest");
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, 0x05);
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xFF), 0x00, 0x00, 0x06);
    seed_sat_entry(&machine->vdp, 2, UINT8_C(0x10), 0x80, 0x00, 0x05);
    seed_sat_entry(&machine->vdp, 3, UINT8_C(0x10), 0xA0, 0x00, 0x06);
    seed_sat_entry(&machine->vdp, 4, UINT8_C(0x10), 0xC0, 0x00, 0x07);
    seed_sat_entry(&machine->vdp, 5, UINT8_C(0x10), 0xE0, 0x00, 0x08);
    seed_sat_entry(&machine->vdp, 6, UINT8_C(0x10), 0xFA, 0x00, 0x09);
    seed_sat_entry(&machine->vdp, 7, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "collision persistence field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(6),
            "C, 5S or FS did not persist to the field boundary");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE((status & CV_VDP_STATUS_C) != 0 && (status & CV_VDP_STATUS_5S) != 0 &&
                (status & CV_VDP_STATUS_FS) == UINT8_C(6),
            "status read did not return the pre-clear C, 5S and FS byte");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_C) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_5S) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(6),
            "status read did not clear C and 5S while preserving FS");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static void seed_sprite_row(cv_vdp_state *vdp, unsigned int count, uint8_t y) {
    static const uint8_t xs[5] = {0x00, 0x20, 0x40, 0x60, 0x80};
    unsigned int entry;
    for (entry = 0; entry < count; ++entry) {
        seed_sat_entry(vdp, entry, y, xs[entry], 0x00, 0x00);
    }
    seed_sat_entry(vdp, count, UINT8_C(0xD0), 0x00, 0x00, 0x00);
}

static int test_five_sprite_size_counts(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate sprite-size-count guest");
    REQUIRE(make_machine(&machine), "could not create sprite-size-count machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load sprite-size-count guest");

    /* Four 16x16 sprites leave 5S clear; each counts as one per covered line. */
    seed_sprite_base(machine, UINT8_C(0x42));
    machine->vdp.vram[UINT16_C(0x1000)] = UINT8_C(0xF0); /* TL row zero. */
    seed_sprite_row(&machine->vdp, 4, UINT8_C(0xFF));
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "four 16x16 sprites field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) == 0,
            "four 16x16 sprites set 5S");

    /* Five 16x16 sprites set 5S with the fifth index. */
    seed_sprite_base(machine, UINT8_C(0x42));
    machine->vdp.vram[UINT16_C(0x1000)] = UINT8_C(0xF0);
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    machine->vdp.status = 0; /* clear F from the prior field */
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "five 16x16 sprites field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(4),
            "five 16x16 sprites did not set 5S with FS four");

    /* Four magnified 8x8 sprites leave 5S clear. */
    seed_sprite_base(machine, UINT8_C(0x41));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 4, UINT8_C(0xFF));
    machine->vdp.status = 0;
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "four magnified sprites field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) == 0,
            "four magnified sprites set 5S");

    /* Five magnified 8x8 sprites set 5S with the fifth index. */
    seed_sprite_base(machine, UINT8_C(0x41));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    machine->vdp.status = 0;
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "five magnified sprites field did not complete");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(4),
            "five magnified sprites did not set 5S with FS four");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_five_sprite_display_off_and_empty(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate display-off guest");
    REQUIRE(make_machine(&machine), "could not create display-off machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load display-off guest");

    /* An empty table leaves 5S, C and FS clear. */
    seed_sprite_base(machine, UINT8_C(0x40));
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "empty-table edge field did not complete");
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 0,
            "an empty table latched 5S, C or FS");

    /* Display off evaluates no sprites. */
    seed_sprite_base(machine, UINT8_C(0x00));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    machine->vdp.status = 0;
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "display-off edge field did not complete");
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 0,
            "display-off latched 5S, C or FS");

    /* A refused illegal-mode field latches neither 5S nor C. */
    seed_sprite_base(machine, UINT8_C(0x58));
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    machine->vdp.status = 0;
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "refused-mode edge field did not complete");
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0,
            "a refused illegal-mode field latched 5S or C");

    /* External video is refused before the sprite prepass. */
    seed_sprite_base(machine, UINT8_C(0x40));
    machine->vdp.registers[0] = UINT8_C(0x01);
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    machine->vdp.status = 0;
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "external-video edge field did not complete");
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0,
            "an external-video field latched 5S or C");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_five_sprite_f_clear_condition(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t status;

    REQUIRE(blank != NULL, "could not allocate F-clear guest");
    REQUIRE(make_machine(&machine), "could not create F-clear machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load F-clear guest");
    seed_five_sprite_scene(machine, UINT8_C(0x09));
    REQUIRE(advance_exact(machine, UINT64_C(2280)),
            "could not reach the F-clear line boundary");
    machine->vdp.status |= UINT8_C(0x80); /* pending F suppresses 5S */
    REQUIRE(advance_exact(machine, 1),
            "could not sample the first F-set fifth-sprite line");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) == 0,
            "5S set while F was pending");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE((status & UINT8_C(0x80)) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_5S) == 0,
            "status read did not clear F or left 5S set");
    REQUIRE(advance_exact(machine, UINT64_C(228)),
            "could not sample the next qualifying line");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == UINT8_C(4),
            "5S did not set on the next qualifying line after F cleared");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_five_sprite_no_nmi(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(blank != NULL, "could not allocate fifth-sprite NMI guest");
    REQUIRE(make_machine(&machine), "could not create fifth-sprite NMI machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load fifth-sprite NMI guest");
    seed_sprite_base(machine, UINT8_C(0x60)); /* display enabled, IE set */
    seed_sprite_pattern_rows(&machine->vdp, 0, UINT8_C(0xF0));
    seed_sprite_row(&machine->vdp, 5, UINT8_C(0xFF));
    REQUIRE(advance_exact(machine, 1),
            "could not sample the first fifth-sprite line");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_5S) != 0,
            "5S did not set with IE set");
    REQUIRE(!cv_vdp_nmi_pending(machine),
            "5S asserted NMI with IE set and F clear");
    REQUIRE(advance_exact(machine, UINT64_C(43775)),
            "could not reach the first F event");
    REQUIRE((machine->vdp.status & UINT8_C(0x80)) != 0 && cv_vdp_nmi_pending(machine),
            "F with IE did not assert the VDP NMI level");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_external_video_mid_last_line_taint(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;

    REQUIRE(blank != NULL, "could not allocate mid-last-line guest");
    REQUIRE(make_machine(&machine), "could not create mid-last-line machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load mid-last-line guest");
    seed_graphics_i_edges(machine);

    /* Tick 43549 samples dot zero of the last active line (191), latching its
       mode; the remaining active dots of that line are still unsampled. */
    REQUIRE(advance_exact(machine, UINT64_C(43549)),
            "could not advance to the last active line after its latch");
    REQUIRE(machine->vdp.raster_line == 191 && machine->vdp.raster_dot == 1 &&
                machine->vdp.mode_latched_line == 191 &&
                machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I,
            "did not reach line 191 just after its per-line latch");

    /* Set R0 bit 0 after the latch and before the line finishes. */
    write_vdp_register(machine, 0, UINT8_C(0x01));
    REQUIRE(machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I &&
                machine->vdp.mode_latched_line == 191,
            "the mid-line external-video write changed the latched mode");

    REQUIRE(advance_exact(machine, UINT64_C(59736) - UINT64_C(43549)),
            "the tainted last active line did not reach field completion");
    memset(pixels, UINT8_C(0xA5), sizeof(pixels));
    memset(&info, UINT8_C(0x5A), sizeof(info));
    REQUIRE(!machine->vdp.completed_supported,
            "a mid-last-line external-video write did not taint the completed field");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                CV_STATUS_VIDEO_UNSUPPORTED,
            "a mid-last-line external-video write published a supported field");
    REQUIRE(pixels[0] == UINT8_C(0xA5) &&
                pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA5) &&
                ((const uint8_t *)&info)[0] == UINT8_C(0x5A),
            "the unsupported mid-last-line field altered caller outputs");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_reset_and_replacement_lifecycle(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    uint8_t byte;

    REQUIRE(cart != NULL, "could not allocate lifecycle cartridge");
    REQUIRE(make_machine(&machine), "could not create lifecycle machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load lifecycle cartridge");
    set_vdp_address(machine, UINT16_C(0x1234), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0xA5));
    write_vdp_register(machine, 1, UINT8_C(0x20));
    REQUIRE(advance_exact(machine, UINT64_C(43776)) && cv_vdp_nmi_pending(machine),
            "lifecycle machine did not accumulate pending F before reset");
    set_vdp_address(machine, UINT16_C(0x1234), true);
    REQUIRE(machine->vdp.read_buffer == UINT8_C(0xA5),
            "lifecycle setup did not place a nonzero byte in the read buffer");
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x39));
    REQUIRE(machine->vdp.control_pending,
            "lifecycle test did not leave a partial VDP control command");
    REQUIRE(cv_machine_reset(machine) == CV_STATUS_OK,
            "machine reset failed during VDP lifecycle test");
    REQUIRE(machine->vdp.vram[UINT16_C(0x1234)] == UINT8_C(0xA5) &&
                machine->vdp.status == 0 && !cv_vdp_nmi_pending(machine) &&
                !machine->vdp.control_pending && machine->vdp.address == 0 &&
                machine->vdp.read_buffer == 0 &&
                memcmp(machine->vdp.registers, (uint8_t[8]){0}, 8) == 0 &&
                machine->vdp.raster_line == 0 && machine->vdp.raster_dot == 0 &&
                machine->vdp.completed_frame_number == 0 && !machine->vdp.has_completed_field &&
                machine->guest_ticks == 0,
            "reset failed to retain VRAM while clearing VDP protocol, timing, F, and output state");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x1234), &byte) == CV_STATUS_NOT_RAM,
            "reset lifecycle sanity check accepted a non-RAM address");
    memset(pixels, UINT8_C(0xA6), sizeof(pixels));
    memset(&info, UINT8_C(0x5B), sizeof(info));
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                CV_STATUS_VIDEO_NOT_READY && pixels[0] == UINT8_C(0xA6) &&
                ((const uint8_t *)&info)[0] == UINT8_C(0x5B),
            "reset left a stale frame available or changed refused-copy outputs");

    seed_graphics_i_edges(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)) &&
                cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK,
            "lifecycle replacement precondition frame did not complete");
    machine->vdp.vram[UINT16_C(0x1234)] = UINT8_C(0xA5);
    {
        const cv_video_frame_info old_info = info;
        const uint8_t old_first_pixel = pixels[0];
        const cv_status refused = cv_machine_load_flat_cartridge(
            machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES - 1u});
        REQUIRE(refused == CV_STATUS_CONTENT_INVALID && machine->guest_ticks == UINT64_C(59736) &&
                    machine->vdp.vram[UINT16_C(0x1234)] == UINT8_C(0xA5),
                "refused short cartridge replacement altered live machine or VRAM");
        REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                    frame_info_equals(&info, old_info.frame_number, old_info.completed_at_tick) &&
                    pixels[0] == old_first_pixel,
                "refused replacement discarded a completed frame");
    }
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "valid cartridge replacement did not commit");
    REQUIRE(machine->vdp.vram[UINT16_C(0x1234)] == 0 && machine->guest_ticks == 0 &&
                machine->vdp.completed_frame_number == 0 && !machine->vdp.has_completed_field &&
                cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                    CV_STATUS_VIDEO_NOT_READY,
            "successful replacement did not clear VRAM, time, frame counter, and availability");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int test_split_advance_and_instance_isolation(void) {
    int result = 1;
    cv_machine *continuous = NULL;
    cv_machine *split = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t continuous_pixels[CV_VIDEO_PIXEL_BYTES];
    uint8_t split_pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info continuous_info;
    cv_video_frame_info split_info;
    static const uint64_t chunks[] = {UINT64_C(1), UINT64_C(43775), UINT64_C(1),
                                      UINT64_C(15959), UINT64_C(59736)};

    REQUIRE(blank != NULL, "could not allocate split-run guest");
    REQUIRE(make_machine(&continuous) && make_machine(&split),
            "could not create independent split-run machines");
    REQUIRE(cv_machine_load_flat_cartridge(
                continuous, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                cv_machine_load_flat_cartridge(
                    split, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load split-run guest into both machines");
    seed_graphics_i_edges(continuous);
    seed_graphics_i_edges(split);
    REQUIRE(advance_exact(continuous, UINT64_C(119472)),
            "continuous machine did not complete two fields");
    for (size_t index = 0; index < sizeof(chunks) / sizeof(chunks[0]); ++index) {
        REQUIRE(advance_exact(split, chunks[index]), "split machine rejected an exact tick chunk");
    }
    REQUIRE(continuous->guest_ticks == split->guest_ticks &&
                cv_state_compare(continuous, split) &&
                continuous->pins == split->pins &&
                memcmp(&continuous->cpu, &split->cpu, sizeof(continuous->cpu)) == 0,
            "split advances diverged from the continuous VDP/CPU state");
    REQUIRE(cv_machine_copy_video_frame(continuous, continuous_pixels,
                                        sizeof(continuous_pixels), &continuous_info) == CV_STATUS_OK &&
                cv_machine_copy_video_frame(split, split_pixels, sizeof(split_pixels),
                                            &split_info) == CV_STATUS_OK &&
                memcmp(continuous_pixels, split_pixels, sizeof(split_pixels)) == 0 &&
                frame_info_equals(&continuous_info, 2, UINT64_C(119472)) &&
                frame_info_equals(&split_info, 2, UINT64_C(119472)),
            "split advance did not expose the same latest completed frame as continuous advance");
    REQUIRE(continuous->vdp.vram != split->vdp.vram,
            "separate machine handles unexpectedly share VDP storage");
    continuous->vdp.vram[0] = UINT8_C(0xA5);
    REQUIRE(split->vdp.vram[0] == UINT8_C(0xF0),
            "write in one machine changed another machine's VDP memory");
    REQUIRE(advance_exact(continuous, UINT64_C(200)) &&
                cv_machine_copy_video_frame(split, split_pixels, sizeof(split_pixels), &split_info) ==
                    CV_STATUS_OK && memcmp(split_pixels, continuous_pixels, sizeof(split_pixels)) == 0,
            "advancing one machine changed the other machine's published frame");
    REQUIRE(advance_exact(continuous, UINT64_C(119472)) &&
                cv_machine_copy_video_frame(continuous, continuous_pixels,
                                            sizeof(continuous_pixels), &continuous_info) == CV_STATUS_OK &&
                frame_info_equals(&continuous_info, 4, UINT64_C(238944)),
            "long advance did not expose the latest completed frame only");
    REQUIRE(cv_machine_copy_video_frame(split, split_pixels, sizeof(split_pixels), &split_info) ==
                    CV_STATUS_OK && frame_info_equals(&split_info, 2, UINT64_C(119472)),
            "interleaved long advance changed the other handle's latest completed field");

cleanup:
    free(blank);
    cv_machine_destroy(continuous);
    cv_machine_destroy(split);
    return result;
}

static int test_cpu_write_is_raster_timed(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    size_t position = 0;
    size_t index;
    uint64_t write_tick = 0;

    REQUIRE(cart != NULL, "could not allocate mid-raster write guest");
    emit_guest_ld_a(cart, &position, UINT8_C(0x34));
    position += 4374; /* M1 wait-aware NOP run places the CPU OUT near visible line 96 */
    cart[position++] = UINT8_C(0xD3); /* OUT ($A0),A */
    cart[position++] = UINT8_C(0xA0);
    cart[position++] = UINT8_C(0x76);
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "mid-raster guest exceeded the fixed cartridge extent");
    REQUIRE(make_machine(&machine), "could not create mid-raster write machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load mid-raster write guest");
    seed_pattern_zero_display(machine, UINT8_C(0x24));
    REQUIRE(advance_exact(machine, UINT64_C(21800)),
            "mid-raster guest did not reach the bounded write window");
    cv_test_reset_observations(machine);
    REQUIRE(advance_exact(machine, UINT64_C(200)),
            "mid-raster guest did not execute its VDP data write");
    for (index = 0; index < machine->test_bus_trace_count; ++index) {
        const cv_test_bus_event *event = &machine->test_bus_trace[index];
        if ((event->pins & (Z80_IORQ | Z80_WR)) == (Z80_IORQ | Z80_WR) &&
            ((uint8_t)Z80_GET_ADDR(event->pins) & UINT8_C(0xE0)) == UINT8_C(0xA0) &&
            Z80_GET_DATA(event->pins) == UINT8_C(0x34) &&
            (write_tick == 0 || event->guest_tick < write_tick)) {
            write_tick = event->guest_tick;
        }
    }
    if (!(write_tick >= UINT64_C(21888) && write_tick < UINT64_C(22116) &&
          machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_DATA] == 1 &&
          machine->vdp.vram[UINT16_C(0x3FC0)] == UINT8_C(0x34))) {
        fprintf(stderr,
                "VDP contract failure: CPU VDP OUT tick=%llu dispatches=%u color=%02X trace=%zu overflow=%d guest=%llu pc=%04X step=%u halt=%d\n",
                (unsigned long long)write_tick,
                (unsigned int)machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_DATA],
                (unsigned int)machine->vdp.vram[UINT16_C(0x3FC0)],
                machine->test_bus_trace_count, (int)machine->test_bus_trace_overflow,
                (unsigned long long)machine->guest_ticks, (unsigned int)machine->cpu.pc,
                (unsigned int)machine->cpu.step, (machine->pins & Z80_HALT) != 0);
        result = 0;
        goto cleanup;
    }
    REQUIRE(advance_exact(machine, UINT64_C(59736) - machine->guest_ticks),
            "mid-raster guest did not finish its first field");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "mid-raster write field did not publish at its full-field boundary");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        const uint64_t x = index % CV_VIDEO_ROW_BYTES;
        const uint64_t y = index / CV_VIDEO_ROW_BYTES;
        const uint64_t pixel_event_master = 2u * (y * UINT64_C(342) + x + 1u);
        const uint64_t sample_tick = (pixel_event_master + 2u) / 3u;
        const uint8_t expected = (x % 8u) < 4u
                                     ? (sample_tick >= write_tick ? UINT8_C(3) : UINT8_C(2))
                                     : UINT8_C(4);
        if (pixels[index] != expected) {
            fprintf(stderr,
                    "VDP contract failure: pixel (%llu,%llu) expected %u from OUT tick %llu, got %u\n",
                    (unsigned long long)x, (unsigned long long)y, (unsigned int)expected,
                    (unsigned long long)write_tick, (unsigned int)pixels[index]);
            result = 0;
            goto cleanup;
        }
    }

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int test_timed_public_frame(const char *fixture_path) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *fixture = NULL;
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES + 8];
    uint8_t prior_pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    cv_video_frame_info prior_info;
    uint8_t counter = 0;
    size_t index;

    REQUIRE(read_fixture(fixture_path, &fixture), "video guest must be exactly 32768 bytes");
    REQUIRE(make_machine(&machine), "could not create public frame test machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){fixture, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load the original video guest");
    memset(pixels, UINT8_C(0xA7), sizeof(pixels));
    memset(&info, UINT8_C(0x5C), sizeof(info));
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, &info) ==
                CV_STATUS_VIDEO_NOT_READY,
            "frame copy succeeded before a completed field existed");
    REQUIRE(pixels[0] == UINT8_C(0xA7) && pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA7) &&
                ((const uint8_t *)&info)[0] == UINT8_C(0x5C),
            "not-ready frame refusal changed caller output");
    REQUIRE(advance_exact(machine, UINT64_C(59735)),
            "video guest failed before tick 59735");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, &info) ==
                CV_STATUS_VIDEO_NOT_READY,
            "frame copy succeeded before full-field boundary 59736");
    REQUIRE(advance_exact(machine, 1), "video guest failed across first field completion");
    memset(&info, UINT8_C(0x5C), sizeof(info));
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES, &info) ==
                CV_STATUS_OK && frame_info_equals(&info, UINT64_C(1), UINT64_C(59736)) &&
                frame_info_padding_is_zero(&info),
            "first completed frame metadata or cleared struct padding was incorrect");
    for (index = CV_VIDEO_PIXEL_BYTES; index < sizeof(pixels); ++index) {
        REQUIRE(pixels[index] == UINT8_C(0xA7),
                "successful frame copy overwrote excess caller capacity");
    }
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6080), &counter) == CV_STATUS_OK &&
                counter == UINT8_C(1),
            "first field did not reach the guest status-reading NMI handler");

    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "video guest failed through second full-field completion");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, UINT64_C(2), UINT64_C(119472)),
            "second completed frame metadata did not identify tick 119472");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        const unsigned int x = (unsigned int)(index % CV_VIDEO_ROW_BYTES);
        const uint8_t expected = (x % 8u) < 4u ? UINT8_C(2) : UINT8_C(4);
        REQUIRE(pixels[index] == expected,
                "second frame disagrees with the independent Graphics I pixel oracle");
    }
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6080), &counter) == CV_STATUS_OK &&
                counter == UINT8_C(2),
            "second field did not reach and acknowledge the real VDP NMI handler");
    memcpy(prior_pixels, pixels, sizeof(prior_pixels));
    prior_info = info;
    REQUIRE(advance_exact(machine, UINT64_C(1024)),
            "partial next field did not advance while the guest remained in its wait loop");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                memcmp(prior_pixels, pixels, sizeof(prior_pixels)) == 0 &&
                frame_info_equals(&info, prior_info.frame_number, prior_info.completed_at_tick),
            "partial next field changed the prior completed frame or metadata");

cleanup:
    free(fixture);
    cv_machine_destroy(machine);
    return result;
}

static int test_vdp_oracle_identity(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const size_t row8 = 8u * CV_VIDEO_ROW_BYTES;
    const size_t last = (CV_VIDEO_HEIGHT - 1u) * CV_VIDEO_ROW_BYTES;

    REQUIRE(blank != NULL, "could not allocate oracle identity guest");
    REQUIRE(make_machine(&machine), "could not create oracle identity machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load oracle identity guest");
    seed_graphics_i_edges(machine);
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "oracle identity field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                frame_info_equals(&info, 1, UINT64_C(59736)),
            "oracle identity field did not publish at tick 59736");
    REQUIRE(pixels[0] == 2 && pixels[3] == 2 && pixels[4] == 4 && pixels[7] == 4 &&
                pixels[8] == 4 && pixels[16] == 4 && pixels[24] == 2 &&
                pixels[27] == 2 && pixels[28] == 4 && pixels[255] == 4,
            "frozen oracle row-zero literals differed");
    REQUIRE(pixels[row8 + 0] == 2 && pixels[row8 + 3] == 2 && pixels[row8 + 4] == 4 &&
                pixels[row8 + 7] == 4 && pixels[row8 + 8] == 2 && pixels[row8 + 255] == 4,
            "frozen oracle row-eight boundary literals differed");
    REQUIRE(pixels[last + 0] == 4 && pixels[last + 127] == 4 && pixels[last + 255] == 4,
            "frozen oracle last-active-row literals differed");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_cpu_guest_register_status(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    static const uint8_t values[8] = {
        UINT8_C(0x00), UINT8_C(0x40), UINT8_C(0x16), UINT8_C(0xFF),
        UINT8_C(0x08), UINT8_C(0xB6), UINT8_C(0x00), UINT8_C(0x04)
    };
    size_t position = 0;
    size_t index;
    uint8_t value;

    REQUIRE(cart != NULL, "could not allocate register/status guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    for (index = 0; index < 8; ++index) {
        emit_guest_ld_a(cart, &position, values[index]);
        emit_guest_out(cart, &position, UINT8_C(0xA1));
        emit_guest_ld_a(cart, &position, (uint8_t)(UINT8_C(0x80) | index));
        emit_guest_out(cart, &position, UINT8_C(0xA1));
    }
    emit_guest_in(cart, &position, UINT8_C(0xA1));
    emit_guest_store_a(cart, &position, UINT16_C(0x6100));
    cart[position++] = UINT8_C(0x76); /* HALT */
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "register/status guest exceeded the fixed cartridge extent");
    REQUIRE(make_machine(&machine), "could not create register/status machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load register/status guest");
    machine->vdp.status = UINT8_C(0xE5);
    REQUIRE(advance_exact(machine, UINT64_C(1000)),
            "register/status guest did not complete within its fixed budget");
    REQUIRE(machine->pins & Z80_HALT,
            "CPU did not execute the register/status guest through HALT");
    for (index = 0; index < 8; ++index) {
        REQUIRE(machine->vdp.registers[index] == values[index],
                "guest OUT did not commit the expected VDP register value");
    }
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                value == UINT8_C(0xE5),
            "guest status read did not observe the pre-clear status byte");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

static int test_mode_latch_reset_and_first_tick(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t index;

    REQUIRE(blank != NULL, "could not allocate lazy-latch guest");
    REQUIRE(make_machine(&machine), "could not create lazy-latch machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load lazy-latch guest");
    REQUIRE(machine->vdp.mode_latched_line == UINT16_MAX &&
                machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I,
            "reset did not arm the lazy mode latch sentinel");
    for (index = 0; index < CV_VDP_SPRITE_BUFFER_ENTRIES; ++index) {
        REQUIRE(machine->vdp.sprite_color[index] == 0 &&
                    machine->vdp.sprite_occ[index] == 0,
                "reset did not clear a sprite line buffer entry");
    }
    REQUIRE(!machine->vdp.sprite_line_valid && machine->vdp.sprite_line_number == 0 &&
                machine->vdp.sprites_drawn_this_line == 0,
            "reset did not clear the per-line sprite fields");
    REQUIRE(advance_exact(machine, 1),
            "could not advance one CPU tick past reset");
    REQUIRE(machine->vdp.mode_latched_line == 0,
            "the first active line did not latch after one CPU tick");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_mode_matrix(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    unsigned int combination;

    REQUIRE(blank != NULL, "could not allocate mode-matrix guest");
    for (combination = 0; combination < 8; ++combination) {
        const bool r0_b1 = (combination & 1u) != 0;
        const bool r1_b3 = (combination & 2u) != 0;
        const bool r1_b4 = (combination & 4u) != 0;
        const uint8_t r0 = r0_b1 ? UINT8_C(0x02) : UINT8_C(0x00);
        const uint8_t r1 = (uint8_t)(UINT8_C(0x40) |
                                     (r1_b3 ? UINT8_C(0x08) : UINT8_C(0x00)) |
                                     (r1_b4 ? UINT8_C(0x10) : UINT8_C(0x00)));
        const int supported = (int)r0_b1 + (int)r1_b3 + (int)r1_b4 <= 1;
        cv_status status;

        REQUIRE(make_machine(&machine), "could not create mode-matrix machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load mode-matrix guest");
        seed_graphics_i_edges(machine);
        write_vdp_register(machine, 0, r0);
        write_vdp_register(machine, 1, r1);
        REQUIRE(advance_exact(machine, UINT64_C(59736)),
                "mode-matrix field did not complete");
        memset(pixels, UINT8_C(0xA5), sizeof(pixels));
        memset(&info, UINT8_C(0x5A), sizeof(info));
        status = cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info);
        if (supported) {
            REQUIRE(status == CV_STATUS_OK && frame_info_equals(&info, 1, UINT64_C(59736)),
                    "supported mode combination did not publish a frame");
        } else {
            REQUIRE(status == CV_STATUS_VIDEO_UNSUPPORTED &&
                        pixels[0] == UINT8_C(0xA5) &&
                        pixels[CV_VIDEO_PIXEL_BYTES - 1] == UINT8_C(0xA5) &&
                        ((const uint8_t *)&info)[0] == UINT8_C(0x5A),
                    "unsupported mode combination published or altered caller outputs");
        }
        cv_machine_destroy(machine);
        machine = NULL;
    }

    /* R1 bit 3 with R0 bit 1 clear is Multicolor, never a Graphics I or II frame. */
    REQUIRE(make_machine(&machine), "could not create label-hazard machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load label-hazard guest");
    seed_graphics_i_edges(machine);
    write_vdp_register(machine, 0, UINT8_C(0x00));
    write_vdp_register(machine, 1, UINT8_C(0x48));
    REQUIRE(advance_exact(machine, UINT64_C(59736)),
            "label-hazard field did not complete");
    REQUIRE(cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) == CV_STATUS_OK &&
                pixels[0] == 15 && pixels[4] == 4,
            "R1 bit 3 alone did not publish Multicolor blocks");

cleanup:
    cv_machine_destroy(machine);
    free(blank);
    return result;
}

static int test_per_line_mode_latch(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t before_pixel;
    size_t index;

    REQUIRE(blank != NULL, "could not allocate per-line latch guest");
    REQUIRE(make_machine(&machine), "could not create per-line latch machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load per-line latch guest");
    seed_graphics_i_edges(machine);
    REQUIRE(advance_exact(machine, UINT64_C(2280)),
            "could not reach the line-ten boundary");
    REQUIRE(machine->vdp.raster_line == 10 && machine->vdp.raster_dot == 0,
            "did not reach line ten at dot zero");
    REQUIRE(advance_exact(machine, 1),
            "could not sample the first line-ten pixel");
    REQUIRE(machine->vdp.mode_latched_line == 10 &&
                machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I,
            "line ten did not latch Graphics I");
    before_pixel = machine->vdp.frames[machine->vdp.draw_index][10u * CV_VIDEO_ROW_BYTES];
    write_vdp_register(machine, 0, UINT8_C(0x02));
    REQUIRE(machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I &&
                machine->vdp.mode_latched_line == 10,
            "mid-line register write changed the latched mode");
    REQUIRE(advance_exact(machine, 2),
            "could not sample after the mid-line write");
    REQUIRE(machine->vdp.raster_line == 10 &&
                machine->vdp.frames[machine->vdp.draw_index][10u * CV_VIDEO_ROW_BYTES] ==
                    before_pixel,
            "mid-line write changed an already-sampled pixel");
    for (index = 0; index < 400 && machine->vdp.mode_latched_line != 11; ++index) {
        REQUIRE(advance_exact(machine, 1), "could not advance to the next line");
    }
    REQUIRE(machine->vdp.mode_latched_line == 11, "line eleven did not latch");
    REQUIRE(machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_II,
            "line eleven did not latch the mid-line Graphics II write");
    REQUIRE(machine->vdp.field_supported,
            "Graphics II line tainted a supported field");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_vram_port_policy(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t expected;

    REQUIRE(make_machine(&machine), "could not create VRAM policy machine");
    set_vdp_address(machine, UINT16_C(0x3FFF), false);
    REQUIRE(machine->vdp.address == UINT16_C(0x3FFF),
            "two-write write-address setup selected the wrong address");
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x5A));
    REQUIRE(machine->vdp.vram[UINT16_C(0x3FFF)] == UINT8_C(0x5A) &&
                machine->vdp.address == 0,
            "data write did not wrap from $3FFF to zero");
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x6B));
    REQUIRE(machine->vdp.vram[0] == UINT8_C(0x6B) && machine->vdp.address == 1,
            "second data write did not increment after the wrap");

    machine->vdp.read_buffer = UINT8_C(0x33);
    set_vdp_address(machine, UINT16_C(0x0300), false);
    REQUIRE(machine->vdp.address == UINT16_C(0x0300) &&
                machine->vdp.read_buffer == UINT8_C(0x33),
            "write-direction setup prefetched or selected the wrong address");

    machine->vdp.vram[UINT16_C(0x0100)] = UINT8_C(0x7E);
    set_vdp_address(machine, UINT16_C(0x0100), true);
    REQUIRE(machine->vdp.address == UINT16_C(0x0101) &&
                machine->vdp.read_buffer == UINT8_C(0x7E),
            "read-address setup did not prefetch the addressed byte");
    expected = machine->vdp.read_buffer;
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0)) == expected &&
                machine->vdp.address == UINT16_C(0x0102),
            "data read did not return and advance the prefetched byte");

    set_vdp_address(machine, UINT16_C(0x0200), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x77));
    REQUIRE(machine->vdp.read_buffer == UINT8_C(0x77),
            "data write did not update the read-ahead buffer");
    set_vdp_address(machine, UINT16_C(0x0200), true);
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0)) == UINT8_C(0x77),
            "write-updates-read-ahead was not observable through the data port");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

/* Pixel literals below are copied from the vector_pixels lists of the frozen
   text_mode_* cases in tests/fixtures/vdp-oracle-v1.json. */
typedef struct vector_pixel {
    uint16_t x;
    uint16_t y;
    uint8_t color;
} vector_pixel;

static int vectors_match(const uint8_t *pixels, const vector_pixel *vectors,
                         size_t count) {
    size_t index;
    for (index = 0; index < count; ++index) {
        const uint8_t actual = pixels[(size_t)vectors[index].y * CV_VIDEO_ROW_BYTES +
                                      vectors[index].x];
        if (actual != vectors[index].color) {
            fprintf(stderr, "pixel (%u,%u) expected %u, got %u\n",
                    (unsigned int)vectors[index].x, (unsigned int)vectors[index].y,
                    (unsigned int)vectors[index].color, (unsigned int)actual);
            return 0;
        }
    }
    return 1;
}

/* Advance one whole field from the current field boundary and copy its frame. */
static int publish_field(cv_machine *machine, uint8_t *pixels) {
    cv_video_frame_info info;
    return advance_exact(machine, UINT64_C(59736)) &&
           cv_machine_copy_video_frame(machine, pixels, CV_VIDEO_PIXEL_BYTES,
                                       &info) == CV_STATUS_OK;
}

static void seed_text_scene(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    memset(vdp->registers, 0, sizeof(vdp->registers));
    vdp->vram[UINT16_C(0x0008)] = UINT8_C(0xAB); /* pattern one row 0 */
    vdp->vram[UINT16_C(0x000F)] = UINT8_C(0x84); /* pattern one row 7 */
    vdp->vram[UINT16_C(0x1800)] = 1;             /* name entry 0 */
    vdp->vram[UINT16_C(0x1800) + 40u] = 1;       /* name entry 40 */
    vdp->vram[UINT16_C(0x1800) + 920u] = 1;      /* first cell of the last row */
    vdp->vram[UINT16_C(0x1800) + 959u] = 1;      /* last cell */
    vdp->registers[1] = UINT8_C(0x50);           /* Text, display on */
    vdp->registers[2] = UINT8_C(0x06);           /* name base $1800 */
    vdp->registers[7] = UINT8_C(0x4A);
}

/* The Text scene plus five overlapping 8x8 sprites on line zero. */
static void seed_text_sprite_scene(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    unsigned int entry;
    seed_text_scene(machine);
    vdp->registers[5] = UINT8_C(0x40); /* SAT base $2000 */
    vdp->registers[6] = UINT8_C(0x01); /* sprite pattern base $0800 */
    vdp->vram[UINT16_C(0x0800)] = UINT8_C(0xFF);
    for (entry = 0; entry < 5; ++entry) {
        const uint16_t address = (uint16_t)(UINT16_C(0x2000) + entry * 4u);
        vdp->vram[address] = UINT8_C(0xFF);
        vdp->vram[address + 1u] = (uint8_t)(entry * 2u);
        vdp->vram[address + 3u] = (uint8_t)(entry + 1u);
    }
    vdp->vram[UINT16_C(0x2000) + 5u * 4u] = UINT8_C(0xD0);
}

static int test_text_mode_pixels(void) {
    static const vector_pixel scene[] = {
        {6, 0, 4},     {7, 0, 10},    {8, 0, 4},   {9, 0, 10},  {10, 0, 4},
        {11, 0, 10},   {6, 8, 4},     {7, 8, 10},  {8, 8, 4},   {9, 8, 10},
        {10, 8, 4},    {11, 8, 10},   {5, 191, 10}, {6, 191, 4}, {240, 191, 4},
        {245, 191, 4}, {246, 191, 10}, {255, 191, 10}
    };
    static const vector_pixel high_base[] = {{6, 0, 4}, {7, 0, 10}};
    static const vector_pixel name_base[] = {{6, 0, 4}, {7, 0, 10}};
    static const vector_pixel foreground_zero[] = {{6, 0, 10}, {7, 0, 10}};
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    uint8_t second[CV_VIDEO_PIXEL_BYTES];
    size_t index;

    REQUIRE(blank != NULL, "could not allocate Text guest");
    REQUIRE(make_machine(&machine), "could not create Text machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Text guest");

    seed_text_scene(machine);
    REQUIRE(publish_field(machine, pixels), "a Text field did not publish");
    REQUIRE(vectors_match(pixels, scene, sizeof(scene) / sizeof(scene[0])),
            "Text cells, stride, last cell or borders differ from the frozen vectors");
    REQUIRE(publish_field(machine, second) &&
                memcmp(pixels, second, sizeof(pixels)) == 0,
            "two Text fields with unchanged registers and VRAM differed");

    /* Name 255 with R4 = 7 reads the pattern byte at $3FF8. */
    memset(machine->vdp.vram, 0, sizeof(machine->vdp.vram));
    machine->vdp.vram[UINT16_C(0x1800)] = 255;
    machine->vdp.vram[UINT16_C(0x3FF8)] = UINT8_C(0x80);
    machine->vdp.registers[4] = UINT8_C(0x07);
    REQUIRE(publish_field(machine, pixels), "the high-base Text field did not publish");
    REQUIRE(vectors_match(pixels, high_base, sizeof(high_base) / sizeof(high_base[0])),
            "Text name 255 did not read the pattern at $3FF8");

    /* R2 = 5 moves the name table to $1400. */
    memset(machine->vdp.vram, 0, sizeof(machine->vdp.vram));
    machine->vdp.vram[UINT16_C(0x0008)] = UINT8_C(0x80);
    machine->vdp.vram[UINT16_C(0x1400)] = 1;
    machine->vdp.registers[2] = UINT8_C(0x05);
    machine->vdp.registers[4] = 0;
    REQUIRE(publish_field(machine, pixels), "the moved-name Text field did not publish");
    REQUIRE(vectors_match(pixels, name_base, sizeof(name_base) / sizeof(name_base[0])),
            "Text did not read the name table selected by R2");

    /* Foreground color zero shows the backdrop, not index zero. */
    seed_text_scene(machine);
    machine->vdp.registers[7] = UINT8_C(0x0A);
    REQUIRE(publish_field(machine, pixels), "the foreground-zero Text field did not publish");
    REQUIRE(vectors_match(pixels, foreground_zero,
                          sizeof(foreground_zero) / sizeof(foreground_zero[0])),
            "Text foreground color zero did not show the backdrop");

    /* Zeroed VRAM is all backdrop, with color zero shown as index one. */
    memset(machine->vdp.vram, 0, sizeof(machine->vdp.vram));
    machine->vdp.registers[7] = UINT8_C(0x4A);
    REQUIRE(publish_field(machine, pixels), "the empty Text field did not publish");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        REQUIRE(pixels[index] == 10, "an empty Text field was not all backdrop");
    }
    machine->vdp.registers[7] = UINT8_C(0x40);
    REQUIRE(publish_field(machine, pixels), "the color-zero Text field did not publish");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        REQUIRE(pixels[index] == 1, "Text backdrop color zero was not index one");
    }

    /* Display blank in Text publishes the backdrop. */
    seed_text_scene(machine);
    machine->vdp.registers[1] = UINT8_C(0x10);
    REQUIRE(publish_field(machine, pixels), "a display-off Text field did not publish");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        REQUIRE(pixels[index] == 10, "a display-off Text field was not all backdrop");
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

static int test_text_mode_sprites_and_status(void) {
    static const vector_pixel sprites[] = {{0, 0, 10}, {5, 0, 10}, {6, 0, 4}, {7, 0, 10}};
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t plain[CV_VIDEO_PIXEL_BYTES];
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];

    REQUIRE(blank != NULL, "could not allocate Text sprite guest");
    REQUIRE(make_machine(&machine), "could not create Text sprite machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Text sprite guest");

    seed_text_scene(machine);
    machine->vdp.registers[5] = UINT8_C(0x40);
    machine->vdp.vram[UINT16_C(0x2000)] = UINT8_C(0xD0); /* empty sprite table */
    REQUIRE(publish_field(machine, plain), "the empty-table Text field did not publish");

    seed_text_sprite_scene(machine);
    machine->vdp.status = 0;
    REQUIRE(publish_field(machine, pixels), "the Text sprite field did not publish");
    REQUIRE(vectors_match(pixels, sprites, sizeof(sprites) / sizeof(sprites[0])) &&
                memcmp(plain, pixels, sizeof(plain)) == 0,
            "a Text field drew sprites");
    REQUIRE((machine->vdp.status & (CV_VDP_STATUS_5S | CV_VDP_STATUS_C)) == 0,
            "a Text field with five overlapping sprites set 5S or C");
    REQUIRE((machine->vdp.status & CV_VDP_STATUS_F) != 0,
            "F did not set on a Text field");
    REQUIRE(machine->vdp.work.sat_scans == 0 &&
                machine->vdp.work.sprite_pattern_bytes == 0 &&
                machine->vdp.work.occupancy_tests == 0,
            "a Text field evaluated sprites");

    /* Earlier 5S, C and FS survive Text fields until a status read. */
    machine->vdp.status = (uint8_t)(CV_VDP_STATUS_5S | CV_VDP_STATUS_C | 5u);
    REQUIRE(publish_field(machine, pixels), "the latched-status Text field did not publish");
    REQUIRE(machine->vdp.status ==
                (uint8_t)(CV_VDP_STATUS_F | CV_VDP_STATUS_5S | CV_VDP_STATUS_C | 5u),
            "a Text field changed previously latched 5S, C or FS");

    /* F with IE asserts NMI at the usual tick. */
    machine->vdp.status = 0;
    machine->vdp.registers[1] = UINT8_C(0x70);
    REQUIRE(advance_exact(machine, UINT64_C(43775)) && !cv_vdp_nmi_pending(machine),
            "a Text field asserted NMI before the F boundary");
    REQUIRE(advance_exact(machine, 1) && cv_vdp_nmi_pending(machine),
            "a Text field did not assert NMI at the F boundary");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* Pixel literals below are copied from the vector_pixels lists of the frozen
   multicolor_mode_* cases in tests/fixtures/vdp-oracle-v1.json. */
static void seed_multicolor_scene(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    memset(vdp->vram, 0, sizeof(vdp->vram));
    memset(vdp->registers, 0, sizeof(vdp->registers));
    vdp->vram[UINT16_C(0x1800)] = 2;
    vdp->vram[UINT16_C(0x1800) + 32u] = 2;
    vdp->vram[UINT16_C(0x1800) + 128u] = 2;
    vdp->vram[UINT16_C(0x0010)] = UINT8_C(0x12);
    vdp->vram[UINT16_C(0x0011)] = UINT8_C(0x34);
    vdp->vram[UINT16_C(0x0012)] = UINT8_C(0x56);
    vdp->vram[UINT16_C(0x1B00)] = UINT8_C(0xD0);
    vdp->registers[1] = UINT8_C(0x48); /* Multicolor, display on */
    vdp->registers[2] = UINT8_C(0x06);
    vdp->registers[5] = UINT8_C(0x36);
    vdp->registers[7] = UINT8_C(0x0E);
}

static int test_multicolor_pixels(void) {
    static const vector_pixel scene[] = {
        {0, 0, 1}, {4, 0, 2}, {0, 4, 3}, {4, 4, 4}, {0, 8, 5}, {0, 32, 1}
    };
    static const vector_pixel colour_zero[] = {{0, 0, 4}, {4, 0, 2}};
    static const vector_pixel sprite[] = {{0, 0, 15}, {1, 0, 1}};
    static const vector_pixel bases[] = {
        {0, 0, 2},   {4, 0, 3},   {0, 4, 4},   {4, 4, 5},   {8, 0, 14},
        {0, 16, 6},  {4, 16, 7},  {0, 20, 8},  {4, 20, 9},
        {0, 24, 10}, {4, 24, 11}, {0, 28, 12}, {4, 28, 13}
    };
    static const uint8_t pattern_255[8] = {0x23, 0x45, 0x00, 0x00, 0x67, 0x89, 0xAB, 0xCD};
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    size_t index;

    REQUIRE(blank != NULL, "could not allocate Multicolor guest");
    REQUIRE(make_machine(&machine), "could not create Multicolor machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Multicolor guest");

    seed_multicolor_scene(machine);
    REQUIRE(publish_field(machine, pixels), "a Multicolor field did not publish");
    REQUIRE(vectors_match(pixels, scene, sizeof(scene) / sizeof(scene[0])),
            "Multicolor nibbles or row cycle differ from the frozen vectors");

    memset(machine->vdp.vram, 0, sizeof(machine->vdp.vram));
    machine->vdp.vram[UINT16_C(0x1800)] = 2;
    machine->vdp.vram[UINT16_C(0x0010)] = UINT8_C(0x02);
    machine->vdp.vram[UINT16_C(0x1B00)] = UINT8_C(0xD0);
    machine->vdp.registers[7] = UINT8_C(0x04);
    REQUIRE(publish_field(machine, pixels), "the color-zero Multicolor field did not publish");
    REQUIRE(vectors_match(pixels, colour_zero,
                          sizeof(colour_zero) / sizeof(colour_zero[0])),
            "Multicolor color zero did not show the backdrop");

    seed_multicolor_scene(machine);
    machine->vdp.registers[6] = UINT8_C(0x01); /* sprite pattern base $0800 */
    machine->vdp.vram[UINT16_C(0x0800)] = UINT8_C(0x80);
    seed_sat_entry(&machine->vdp, 0, UINT8_C(0xFF), 0x00, 0x00, UINT8_C(0x0F));
    seed_sat_entry(&machine->vdp, 1, UINT8_C(0xD0), 0x00, 0x00, 0x00);
    REQUIRE(publish_field(machine, pixels), "the Multicolor sprite field did not publish");
    REQUIRE(vectors_match(pixels, sprite, sizeof(sprite) / sizeof(sprite[0])),
            "a sprite did not composite over Multicolor blocks");

    /* R2 = 5, R4 = 7 and name 255: names at $1400, pattern bytes at $3FF8.
       Name rows two and three read pattern bytes four to seven. */
    seed_multicolor_scene(machine);
    memset(machine->vdp.vram, 0, sizeof(machine->vdp.vram));
    machine->vdp.vram[UINT16_C(0x1400)] = 255;
    machine->vdp.vram[UINT16_C(0x1400) + 64u] = 255;
    machine->vdp.vram[UINT16_C(0x1400) + 96u] = 255;
    memcpy(&machine->vdp.vram[UINT16_C(0x3FF8)], pattern_255, sizeof(pattern_255));
    machine->vdp.vram[UINT16_C(0x1B00)] = UINT8_C(0xD0);
    machine->vdp.registers[2] = UINT8_C(0x05);
    machine->vdp.registers[4] = UINT8_C(0x07);
    REQUIRE(publish_field(machine, pixels), "the moved-base Multicolor field did not publish");
    REQUIRE(vectors_match(pixels, bases, sizeof(bases) / sizeof(bases[0])),
            "Multicolor bases, name index or pattern bytes 4 to 7 differ from the frozen vectors");

    /* Display blank in Multicolor publishes the backdrop. */
    seed_multicolor_scene(machine);
    machine->vdp.registers[1] = UINT8_C(0x08);
    REQUIRE(publish_field(machine, pixels), "a display-off Multicolor field did not publish");
    for (index = 0; index < CV_VIDEO_PIXEL_BYTES; ++index) {
        REQUIRE(pixels[index] == 14, "a display-off Multicolor field was not all backdrop");
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* The same five-sprite and collision scenes latch the same status byte in
   Graphics I and in Multicolor. */
static int test_multicolor_sprite_status(void) {
    static const uint8_t modes[2] = {UINT8_C(0x40), UINT8_C(0x48)};
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    unsigned int index;

    REQUIRE(blank != NULL, "could not allocate Multicolor status guest");
    for (index = 0; index < 2; ++index) {
        REQUIRE(make_machine(&machine), "could not create Multicolor status machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load Multicolor status guest");

        seed_five_sprite_scene(machine, UINT8_C(0xFF));
        machine->vdp.registers[1] = modes[index];
        REQUIRE(publish_field(machine, pixels), "a five-sprite field did not publish");
        REQUIRE(machine->vdp.status ==
                    (uint8_t)(CV_VDP_STATUS_F | CV_VDP_STATUS_5S | 4u),
                "the five-sprite status byte differs between Graphics I and Multicolor");

        seed_collision_pair(machine, UINT8_C(0xFF));
        machine->vdp.registers[1] = modes[index];
        machine->vdp.status = 0;
        REQUIRE(publish_field(machine, pixels), "a collision field did not publish");
        /* The pair ends at the entry-2 terminator, so FS holds 2 (fs_tracking_cases). */
        REQUIRE(machine->vdp.status == (uint8_t)(CV_VDP_STATUS_F | CV_VDP_STATUS_C | 2u),
                "the collision status byte differs between Graphics I and Multicolor");
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* A mid-line Text write takes effect on the next line and keeps the field. */
static int test_text_switch_between_lines(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t pixels[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    const size_t row11 = 11u * CV_VIDEO_ROW_BYTES;
    size_t x;

    REQUIRE(blank != NULL, "could not allocate Text switch guest");
    REQUIRE(make_machine(&machine), "could not create Text switch machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load Text switch guest");
    seed_text_scene(machine);
    machine->vdp.vram[UINT16_C(0x000B)] = UINT8_C(0x80); /* pattern one row 3 */
    machine->vdp.registers[1] = UINT8_C(0x40);           /* start in Graphics I */
    REQUIRE(advance_exact(machine, UINT64_C(2281)) &&
                machine->vdp.mode_latched_line == 10 &&
                machine->vdp.mode_latched == CV_VDP_MODE_GRAPHICS_I,
            "line ten did not latch Graphics I before the Text write");
    write_vdp_register(machine, 1, UINT8_C(0x50));
    REQUIRE(advance_exact(machine, UINT64_C(59736) - UINT64_C(2281)) &&
                cv_machine_copy_video_frame(machine, pixels, sizeof(pixels), &info) ==
                    CV_STATUS_OK,
            "a between-lines switch to Text did not keep the field supported");
    for (x = 0; x < 6; ++x) {
        REQUIRE(pixels[row11 + x] == 10, "line eleven did not show the Text left border");
    }
    REQUIRE(pixels[row11 + 6] == 4, "line eleven did not show the Text cell");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* Graphics II to Text takes two register writes. R1 goes first, because R0
   first would pass through legal Graphics I. Both writes within one line keep
   the field; a line start between them refuses the whole field. */
static int test_two_write_mode_transition(void) {
    static const struct transition {
        uint8_t display;
        bool line_between;
        const char *label;
    } cases[] = {
        {UINT8_C(0x40), false, "same line"},
        {UINT8_C(0x40), true, "line start between, display on"},
        {UINT8_C(0x00), true, "line start between, display blank"}
    };
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_video_status_info status;
    const char *label = "none";
    unsigned int index;

    REQUIRE(blank != NULL, "could not allocate two-write guest");
    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        label = cases[index].label;
        REQUIRE(make_machine(&machine), "could not create two-write machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load two-write guest");
        seed_graphics_ii_block_boundaries(machine);
        machine->vdp.registers[1] = cases[index].display;
        REQUIRE(advance_exact(machine, UINT64_C(2281)), "could not reach line ten");
        write_vdp_register(machine, 1, (uint8_t)(cases[index].display | UINT8_C(0x10)));
        if (cases[index].line_between) {
            REQUIRE(advance_exact(machine, UINT64_C(228)) &&
                        machine->vdp.mode_latched_line == 11,
                    "no line start fell between the two writes");
        }
        write_vdp_register(machine, 0, UINT8_C(0x00));
        REQUIRE(advance_exact(machine, UINT64_C(59736) - machine->guest_ticks) &&
                    cv_machine_get_video_status(machine, &status) == CV_STATUS_OK,
                "the transition field did not complete");
        if (cases[index].line_between) {
            REQUIRE(status.supported == 0 &&
                        status.refusal_reason == CV_VIDEO_REFUSAL_ILLEGAL_MODE &&
                        status.latched_mode == CV_VIDEO_MODE_ILLEGAL,
                    "a line start between the two writes did not refuse the field");
        } else {
            REQUIRE(status.supported == 1 &&
                        status.refusal_reason == CV_VIDEO_REFUSAL_NONE &&
                        status.latched_mode == CV_VIDEO_MODE_TEXT,
                    "two writes within one line did not keep the field supported");
        }
        /* The following field is fully Text and publishes. */
        REQUIRE(advance_exact(machine, UINT64_C(59736)) &&
                    cv_machine_get_video_status(machine, &status) == CV_STATUS_OK &&
                    status.supported == 1 && status.latched_mode == CV_VIDEO_MODE_TEXT,
                "the field after the transition did not publish Text");
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    if (!result) fprintf(stderr, "Two-write transition case: %s\n", label);
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

/* 0.3.0 and 0.4.0 saved a refused Text or Multicolor field as field_supported
   false with that latched mode. The seams reproduce it: the loaded state
   refuses that one field with reason NONE, then publishes. */
static int test_refused_mode_state_continuation(void) {
    static const struct old_state {
        uint8_t r1;
        cv_vdp_mode latched;
        cv_video_mode mode;
        const char *label;
    } cases[] = {
        {UINT8_C(0x50), CV_VDP_MODE_TEXT, CV_VIDEO_MODE_TEXT, "Text"},
        {UINT8_C(0x48), CV_VDP_MODE_MULTICOLOR, CV_VIDEO_MODE_MULTICOLOR, "Multicolor"}
    };
    int result = 1;
    cv_machine *machine = NULL;
    cv_machine *loaded = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint8_t *state = NULL;
    uint8_t first[CV_VIDEO_PIXEL_BYTES];
    uint8_t second[CV_VIDEO_PIXEL_BYTES];
    cv_video_frame_info info;
    cv_video_status_info status;
    const char *label = "none";
    size_t size = 0;
    size_t written = 0;
    unsigned int index;
    unsigned int load;

    REQUIRE(blank != NULL, "could not allocate old-state guest");
    for (index = 0; index < sizeof(cases) / sizeof(cases[0]); ++index) {
        label = cases[index].label;
        REQUIRE(make_machine(&machine), "could not create old-state machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load old-state guest");
        seed_text_scene(machine);
        machine->vdp.registers[1] = cases[index].r1;
        REQUIRE(advance_exact(machine, UINT64_C(30000)), "could not advance mid-field");
        machine->vdp.mode_latched = cases[index].latched;
        machine->vdp.field_supported = false;
        REQUIRE(cv_machine_get_state_size(machine, &size) == CV_STATUS_OK,
                "could not size the old state");
        state = (uint8_t *)malloc(size);
        REQUIRE(state != NULL &&
                    cv_machine_save_state(machine, state, size, &written) == CV_STATUS_OK &&
                    written == size,
                "could not save the old state");

        for (load = 0; load < 2; ++load) {
            REQUIRE(make_machine(&loaded), "could not create the loading machine");
            REQUIRE(cv_machine_load_flat_cartridge(
                        loaded, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK &&
                        cv_machine_load_state(loaded, state, size) == CV_STATUS_OK,
                    "the old state did not load");
            REQUIRE(advance_exact(loaded, UINT64_C(29736)) &&
                        cv_machine_get_video_status(loaded, &status) == CV_STATUS_OK &&
                        status.supported == 0 &&
                        status.refusal_reason == CV_VIDEO_REFUSAL_NONE &&
                        status.latched_mode == cases[index].mode,
                    "the loaded field was not refused once with reason NONE");
            REQUIRE(advance_exact(loaded, UINT64_C(59736)) &&
                        cv_machine_get_video_status(loaded, &status) == CV_STATUS_OK &&
                        status.supported == 1 && status.latched_mode == cases[index].mode &&
                        cv_machine_copy_video_frame(loaded, load == 0 ? first : second,
                                                    CV_VIDEO_PIXEL_BYTES, &info) == CV_STATUS_OK,
                    "the field after the refused one did not publish");
            cv_machine_destroy(loaded);
            loaded = NULL;
        }
        REQUIRE(memcmp(first, second, sizeof(first)) == 0,
                "loading the same state twice gave different continuations");
        free(state);
        state = NULL;
        cv_machine_destroy(machine);
        machine = NULL;
    }

cleanup:
    if (!result) fprintf(stderr, "Old-state continuation case: %s\n", label);
    free(state);
    free(blank);
    cv_machine_destroy(loaded);
    cv_machine_destroy(machine);
    return result;
}

/* Guest-observed F and NMI position. The numbers come from the manifest keys
   f_guest_observation and nmi_guest_observation in tests/fixtures/vdp-oracle-v1.json.
   They are derived from Zilog Z80 T-state tables (IN 11, store 13, BIT 8, JR taken
   12; poll period 44), not from emulator output. F is set at tick 43776. Ticks are
   whole guest ticks counted by advance_exact from machine creation. */
static int test_guest_observed_f_and_nmi_position(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    const uint8_t handler[] = {
        UINT8_C(0x3A), UINT8_C(0x80), UINT8_C(0x60), /* LD A,($6080) */
        UINT8_C(0x3C),                               /* INC A */
        UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
        UINT8_C(0xED), UINT8_C(0x45)                /* RETN, deliberately no status read */
    };
    size_t position = 0;
    size_t index;
    uint64_t tick;
    uint8_t value = 0;
    uint8_t count = 0;
    bool observed = false;

    REQUIRE(cart != NULL, "could not allocate guest-observed F guest");
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    emit_guest_in(cart, &position, UINT8_C(0xA1));          /* poll: IN A,($A1) */
    emit_guest_store_a(cart, &position, UINT16_C(0x6100));  /* LD ($6100),A */
    cart[position++] = UINT8_C(0xCB);                       /* BIT 7,A */
    cart[position++] = UINT8_C(0x7F);
    cart[position++] = UINT8_C(0x28);                       /* JR Z,poll */
    cart[position++] = UINT8_C(0xF7);
    cart[position++] = UINT8_C(0x76);                       /* HALT */
    REQUIRE(make_machine(&machine), "could not create guest-observed F machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load guest-observed F guest");
    REQUIRE(advance_exact(machine, UINT64_C(43786)),
            "could not advance to the frozen earliest F store tick minus one");
    REQUIRE(cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                (value & UINT8_C(0x80)) == 0,
            "guest observed F before the frozen earliest store tick 43787");
    for (tick = UINT64_C(43786); tick < UINT64_C(43835) && !observed; ++tick) {
        REQUIRE(advance_exact(machine, 1), "could not step the F polling guest");
        observed = cv_machine_peek_ram(machine, UINT16_C(0x6100), &value) == CV_STATUS_OK &&
                   (value & UINT8_C(0x80)) != 0;
    }
    REQUIRE(observed, "guest had not observed F by the frozen latest store tick 43835");
    free(cart);
    cart = NULL;
    cv_machine_destroy(machine);
    machine = NULL;

    cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    REQUIRE(cart != NULL, "could not allocate guest-observed NMI guest");
    position = 0;
    cart[position++] = UINT8_C(0x31);
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    for (index = 0; index < sizeof(handler); ++index) {
        cart[position++] = UINT8_C(0x3E);
        cart[position++] = handler[index];
        cart[position++] = UINT8_C(0x32);
        cart[position++] = (uint8_t)index;
        cart[position++] = UINT8_C(0x60);
    }
    emit_guest_ld_a(cart, &position, UINT8_C(0x20));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    emit_guest_ld_a(cart, &position, UINT8_C(0x81));
    emit_guest_out(cart, &position, UINT8_C(0xA1));
    cart[position++] = UINT8_C(0x76); /* HALT; JR back to HALT after NMI */
    cart[position++] = UINT8_C(0x18);
    cart[position++] = UINT8_C(0xFD);
    REQUIRE(make_machine(&machine), "could not create guest-observed NMI machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load guest-observed NMI guest");
    REQUIRE(advance_exact(machine, UINT64_C(43776) + 50) &&
                cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK &&
                count == 0,
            "NMI handler stored before the frozen 51-tick minimum after F");
    REQUIRE(advance_exact(machine, 14) &&
                cv_machine_peek_ram(machine, UINT16_C(0x6080), &count) == CV_STATUS_OK &&
                count == UINT8_C(1),
            "NMI handler had not run within the frozen 64 ticks after F");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

/* Register-write address rule, from the manifest key register_write_address in
   tests/fixtures/vdp-oracle-v1.json. Model-derived: the TI manual says only that the
   CPU address is destroyed by a register write; MAME and openMSX agree on the value
   ((second & 0x3F) << 8) | first, with no read-ahead.
   Open unknown, recorded in the manifest: MAME and openMSX also change the address
   low byte on the first control byte; the core deliberately does not (case 4). */
static int test_register_write_sets_address(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0;
    size_t index;
    static const struct { uint16_t start; uint8_t first; uint8_t second; uint16_t expected; }
        table[] = {
            {UINT16_C(0x1234), UINT8_C(0xFF), UINT8_C(0x81), UINT16_C(0x01FF)},
            {UINT16_C(0x1234), UINT8_C(0x00), UINT8_C(0x82), UINT16_C(0x0200)},
            {UINT16_C(0x1234), UINT8_C(0xFF), UINT8_C(0xBB), UINT16_C(0x3BFF)},
        };

    REQUIRE(cart != NULL, "could not allocate register-write guest");
    REQUIRE(make_machine(&machine), "could not create register-write machine");

    /* Case 1: a register write inside a VRAM write stream. The stream address low byte
       equals the first byte on purpose; case 2 separates a latch from an address low byte. */
    set_vdp_address(machine, UINT16_C(0x0133), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0xA1));
    write_vdp_register(machine, 7, UINT8_C(0x34));
    REQUIRE(machine->vdp.address == UINT16_C(0x0734) &&
                machine->vdp.registers[7] == UINT8_C(0x34) &&
                !machine->vdp.control_pending &&
                machine->vdp.vram[UINT16_C(0x0134)] == 0,
            "register write did not leave the address at the frozen value");
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x5C));
    REQUIRE(machine->vdp.vram[UINT16_C(0x0734)] == UINT8_C(0x5C),
            "register write did not leave the address at the frozen value");

    /* Case 2: a state-shaped pending byte with a different address low byte. */
    machine->vdp.address = UINT16_C(0x1299);
    machine->vdp.control_latch = UINT8_C(0x34);
    machine->vdp.control_pending = true;
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x87));
    REQUIRE(machine->vdp.address == UINT16_C(0x0734) && !machine->vdp.control_pending,
            "register write did not complete from the stored control latch");

    /* Case 3: frozen table; every start address low byte differs from the first byte. */
    for (index = 0; index < sizeof(table) / sizeof(table[0]); ++index) {
        machine->vdp.address = table[index].start;
        (void)service_io(machine, UINT16_C(0x00A1), true, table[index].first);
        (void)service_io(machine, UINT16_C(0x00A1), true, table[index].second);
        REQUIRE(machine->vdp.address == table[index].expected,
                "register write address differs from a frozen table case");
    }

    /* Case 4: a lone first control byte leaves the address alone (open unknown). */
    machine->vdp.address = UINT16_C(0x1234);
    machine->vdp.control_pending = false;
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0xAB));
    REQUIRE(machine->vdp.address == UINT16_C(0x1234) && machine->vdp.control_pending,
            "a lone first control byte changed the address");
    machine->vdp.control_pending = false;

    /* Case 5: no read-ahead; the read buffer keeps its value. */
    machine->vdp.vram[UINT16_C(0x0200)] = UINT8_C(0x77);
    machine->vdp.read_buffer = UINT8_C(0x5A);
    machine->vdp.address = UINT16_C(0x1234);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x00));
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x82));
    REQUIRE(machine->vdp.read_buffer == UINT8_C(0x5A),
            "register write changed the read buffer or read ahead");
    cv_machine_destroy(machine);
    machine = NULL;

    /* Case 6: real Z80 guest through the mirrored control port $BD and data port $BC. */
    cart[position++] = UINT8_C(0x31); /* LD SP,$7FFF */
    cart[position++] = UINT8_C(0xFF);
    cart[position++] = UINT8_C(0x7F);
    emit_guest_vdp_address(cart, &position, UINT16_C(0x0300), false);
    emit_guest_ld_a(cart, &position, UINT8_C(0x11));
    emit_guest_out(cart, &position, UINT8_C(0xA0));
    emit_guest_ld_a(cart, &position, UINT8_C(0x34));
    emit_guest_out(cart, &position, UINT8_C(0xBD));
    emit_guest_ld_a(cart, &position, UINT8_C(0x87));
    emit_guest_out(cart, &position, UINT8_C(0xBD));
    emit_guest_ld_a(cart, &position, UINT8_C(0x22));
    emit_guest_out(cart, &position, UINT8_C(0xBC));
    cart[position++] = UINT8_C(0x76); /* HALT */
    REQUIRE(make_machine(&machine), "could not create register-write guest machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){cart, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load register-write guest");
    REQUIRE(advance_exact(machine, UINT64_C(1000)) && (machine->pins & Z80_HALT),
            "register-write guest did not complete within its fixed budget");
    REQUIRE(machine->vdp.vram[UINT16_C(0x0300)] == UINT8_C(0x11) &&
                machine->vdp.vram[UINT16_C(0x0734)] == UINT8_C(0x22),
            "guest register write in a VRAM stream wrote the next byte to the wrong address");

cleanup:
    free(cart);
    cv_machine_destroy(machine);
    return result;
}

/* FS tracking. Literals come from the manifest key fs_tracking_cases in
   tests/fixtures/vdp-oracle-v1.json. Model-derived: the TI manual documents FS only
   while 5S is set; MAME and the F18A description agree that FS otherwise holds the
   last visited sprite entry. Open unknowns recorded in the manifest: a display-off
   line leaves FS unchanged here (MAME gives 31 after a status read), and FS is frozen
   at 4 with 5S clear when F is pending on a fifth-sprite line. */
static int advance_to_line_sample(cv_machine *machine, uint16_t line) {
    const uint64_t target = (uint64_t)line * 228u + 1u;
    return machine->guest_ticks <= target &&
           advance_exact(machine, target - machine->guest_ticks);
}

static void seed_fs_scene(cv_machine *machine, unsigned int terminator_entry) {
    unsigned int entry;
    seed_sprite_base(machine, UINT8_C(0x40));
    for (entry = 0; entry < 32; ++entry) {
        seed_sat_entry(&machine->vdp, entry, entry == terminator_entry ? UINT8_C(0xD0)
                                                                       : UINT8_C(0xC0),
                       0, 0, 0);
    }
}

static int test_fs_tracks_last_visited_entry(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *blank = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    static const struct { unsigned int terminator; uint8_t expected; } terminators[] = {
        {3, 3}, {0, 0}, {32, 31}, /* terminator 32 means none: 32 hidden entries */
    };
    size_t index;
    uint8_t status;
    uint8_t second;

    REQUIRE(blank != NULL, "could not allocate FS tracking guest");
    for (index = 0; index < sizeof(terminators) / sizeof(terminators[0]); ++index) {
        REQUIRE(make_machine(&machine), "could not create FS tracking machine");
        REQUIRE(cv_machine_load_flat_cartridge(
                    machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
                "could not load FS tracking guest");
        seed_fs_scene(machine, terminators[index].terminator);
        REQUIRE(advance_to_line_sample(machine, 100), "could not scan FS line 100");
        status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
        REQUIRE((status & UINT8_C(0x1F)) == terminators[index].expected &&
                    (status & CV_VDP_STATUS_5S) == 0,
                "FS did not hold the terminator entry index");
        cv_machine_destroy(machine);
        machine = NULL;
    }

    /* Latched freeze: five sprites on lines 32-39, terminator at entry 5, F clear. */
    REQUIRE(make_machine(&machine), "could not create FS freeze machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load FS freeze guest");
    seed_five_sprite_scene(machine, UINT8_C(0x1F));
    REQUIRE(advance_to_line_sample(machine, 1) &&
                (machine->vdp.status & CV_VDP_STATUS_5S) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 5,
            "FS was not frozen by a latched 5S");
    REQUIRE(advance_to_line_sample(machine, 32) &&
                (machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 4,
            "FS was not frozen by a latched 5S");
    REQUIRE(advance_to_line_sample(machine, 33) &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 4,
            "FS was not frozen by a latched 5S");
    REQUIRE(advance_to_line_sample(machine, 45) &&
                (machine->vdp.status & CV_VDP_STATUS_5S) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 4,
            "FS was not frozen by a latched 5S");
    cv_machine_destroy(machine);
    machine = NULL;

    /* F pending: 5S stays clear; FS follows the fifth qualifying sprite. */
    REQUIRE(make_machine(&machine), "could not create FS F-pending machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load FS F-pending guest");
    seed_five_sprite_scene(machine, UINT8_C(0x1F));
    REQUIRE(advance_exact(machine, UINT64_C(228)), "could not reach line one");
    machine->vdp.status |= UINT8_C(0x80);
    REQUIRE(advance_exact(machine, 1) &&
                (machine->vdp.status & CV_VDP_STATUS_5S) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 5,
            "FS did not follow the fifth qualifying sprite while F was pending");
    REQUIRE(advance_exact(machine, UINT64_C(33) * 228u - machine->guest_ticks) &&
                advance_exact(machine, 1) && (machine->vdp.status & UINT8_C(0x80)) != 0 &&
                (machine->vdp.status & CV_VDP_STATUS_5S) == 0 &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 4,
            "FS did not follow the fifth qualifying sprite while F was pending");
    cv_machine_destroy(machine);
    machine = NULL;

    /* Display off: a preloaded FS is left unchanged (open unknown, policy). */
    REQUIRE(make_machine(&machine), "could not create FS display-off machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load FS display-off guest");
    seed_five_sprite_scene(machine, UINT8_C(0x1F));
    machine->vdp.registers[1] = 0;
    machine->vdp.status = UINT8_C(0x0A);
    REQUIRE(advance_to_line_sample(machine, 33) &&
                (machine->vdp.status & UINT8_C(0x1F)) == UINT8_C(0x0A),
            "FS changed on a display-off line");
    cv_machine_destroy(machine);
    machine = NULL;

    /* Status read keeps FS; the next scanned line rewrites it. */
    REQUIRE(make_machine(&machine), "could not create FS status-read machine");
    REQUIRE(cv_machine_load_flat_cartridge(
                machine, (cv_byte_span){blank, CV_CARTRIDGE_SIZE_BYTES}) == CV_STATUS_OK,
            "could not load FS status-read guest");
    seed_fs_scene(machine, 3);
    REQUIRE(advance_to_line_sample(machine, 100), "could not scan FS status-read line");
    status = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    second = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), false, 0));
    REQUIRE(status == 3 && second == 3,
            "FS did not follow the status-read then next-line sequence");
    machine->vdp.status = 0;
    REQUIRE(advance_to_line_sample(machine, 101) &&
                (machine->vdp.status & CV_VDP_STATUS_FS) == 3,
            "FS did not follow the status-read then next-line sequence");

cleanup:
    free(blank);
    cv_machine_destroy(machine);
    return result;
}

int main(int argc, char **argv) {
    if (argc != 2) {
        fprintf(stderr, "VDP contract failure: expected video fixture path\n");
        return EXIT_FAILURE;
    }
    if (!test_guest_observed_f_and_nmi_position()) return EXIT_FAILURE;
    if (!test_register_write_sets_address()) return EXIT_FAILURE;
    if (!test_fs_tracks_last_visited_entry()) return EXIT_FAILURE;
    if (!test_cpu_guest_port_protocol()) return EXIT_FAILURE;
    if (!test_cpu_guest_register_status()) return EXIT_FAILURE;
    if (!test_mode_latch_reset_and_first_tick()) return EXIT_FAILURE;
    if (!test_vdp_oracle_identity()) return EXIT_FAILURE;
    if (!test_mode_matrix()) return EXIT_FAILURE;
    if (!test_per_line_mode_latch()) return EXIT_FAILURE;
    if (!test_vram_port_policy()) return EXIT_FAILURE;
    if (!test_buffered_ports()) return EXIT_FAILURE;
    if (!test_status_fs_and_control_latch()) return EXIT_FAILURE;
    if (!test_status_timing_and_enable()) return EXIT_FAILURE;
    if (!test_sustained_nmi_edge_and_acknowledgement()) return EXIT_FAILURE;
    if (!test_cpu_write_is_raster_timed()) return EXIT_FAILURE;
    if (!test_graphics_i_edges_and_backdrop()) return EXIT_FAILURE;
    if (!test_16k_selector_supported()) return EXIT_FAILURE;
    if (!test_graphics_ii_block_boundaries()) return EXIT_FAILURE;
    if (!test_unsupported_field_taint(TEST_TAINT_ILLEGAL)) return EXIT_FAILURE;
    if (!test_unsupported_field_taint(TEST_TAINT_EXTERNAL_VIDEO)) return EXIT_FAILURE;
    if (!test_sat_present_graphics_i_publishes()) return EXIT_FAILURE;
    if (!test_sprite_single_8x8()) return EXIT_FAILURE;
    if (!test_sprite_geometry_boundaries()) return EXIT_FAILURE;
    if (!test_sprite_geometry_sizes()) return EXIT_FAILURE;
    if (!test_sprite_geometry_priority()) return EXIT_FAILURE;
    if (!test_sprite_geometry_terminators()) return EXIT_FAILURE;
    if (!test_sprite_geometry_entry_31()) return EXIT_FAILURE;
    puts("EVIDENCE vdp.sprites:passed");
    if (!test_five_sprite_guest_trace()) return EXIT_FAILURE;
    if (!test_five_sprite_adjacent_window()) return EXIT_FAILURE;
    if (!test_five_sprite_not_drawn()) return EXIT_FAILURE;
    if (!test_collision_guest_trace()) return EXIT_FAILURE;
    if (!test_collision_adjacent_window()) return EXIT_FAILURE;
    if (!test_collision_visible_area_policy()) return EXIT_FAILURE;
    if (!test_collision_fifth_and_post_d0_excluded()) return EXIT_FAILURE;
    if (!test_collision_persistence_and_read_clear()) return EXIT_FAILURE;
    puts("EVIDENCE vdp.collision:passed");
    if (!test_five_sprite_size_counts()) return EXIT_FAILURE;
    if (!test_five_sprite_display_off_and_empty()) return EXIT_FAILURE;
    if (!test_five_sprite_f_clear_condition()) return EXIT_FAILURE;
    if (!test_five_sprite_no_nmi()) return EXIT_FAILURE;
    puts("EVIDENCE vdp.fifth_sprite_status:passed");
    if (!test_external_video_mid_last_line_taint()) return EXIT_FAILURE;
    if (!test_reset_and_replacement_lifecycle()) return EXIT_FAILURE;
    if (!test_split_advance_and_instance_isolation()) return EXIT_FAILURE;
    if (!test_graphics_ii_pattern_base_high()) return EXIT_FAILURE;
    if (!test_graphics_ii_color_base_high()) return EXIT_FAILURE;
    if (!test_graphics_ii_char_mask_zero()) return EXIT_FAILURE;
    if (!test_graphics_ii_name_extent()) return EXIT_FAILURE;
    if (!test_graphics_ii_zeroed()) return EXIT_FAILURE;
    if (!test_graphics_ii_sprite_composite()) return EXIT_FAILURE;
    puts("EVIDENCE vdp.graphics_ii:passed");
    if (!test_text_mode_pixels()) return EXIT_FAILURE;
    if (!test_text_mode_sprites_and_status()) return EXIT_FAILURE;
    if (!test_multicolor_pixels()) return EXIT_FAILURE;
    if (!test_multicolor_sprite_status()) return EXIT_FAILURE;
    if (!test_text_switch_between_lines()) return EXIT_FAILURE;
    if (!test_two_write_mode_transition()) return EXIT_FAILURE;
    if (!test_refused_mode_state_continuation()) return EXIT_FAILURE;
    if (!test_refused_configurations()) return EXIT_FAILURE;
    if (!test_display_off_precedence()) return EXIT_FAILURE;
    if (!test_refused_status_coherence()) return EXIT_FAILURE;
    if (!test_refused_no_sprite_work()) return EXIT_FAILURE;
    if (!test_timed_public_frame(argv[1])) return EXIT_FAILURE;
    puts("EVIDENCE vdp.contract:passed");
    return EXIT_SUCCESS;
}

#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REQUIRE(condition, message) \
    do { \
        if (!(condition)) { \
            fprintf(stderr, "bus contract failure: %s\n", (message)); \
            result = 0; \
            goto cleanup; \
        } \
    } while (0)

static int make_machine(cv_machine **out, const uint8_t *cartridge) {
    cv_machine_config config;
    config.profile = CV_PROFILE_BASE_NTSC;
    config.boot_route = CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM;
    config.firmware = (cv_byte_span){NULL, 0};
    *out = NULL;
    if (cv_machine_create(&config, out) != CV_STATUS_OK || *out == NULL) return 0;
    if (cartridge != NULL &&
        cv_machine_load_flat_cartridge(
            *out, (cv_byte_span){cartridge, CV_CARTRIDGE_SIZE_BYTES}) != CV_STATUS_OK) {
        cv_machine_destroy(*out);
        *out = NULL;
        return 0;
    }
    return 1;
}

static int get_ram(const cv_machine *machine, uint16_t address, uint8_t *out) {
    return cv_machine_peek_ram(machine, address, out) == CV_STATUS_OK;
}

static int ram_equals(const cv_machine *machine, uint16_t address, uint8_t expected) {
    uint8_t actual = 0;
    if (!get_ram(machine, address, &actual) || actual != expected) {
        fprintf(stderr, "RAM $%04X expected $%02X, got $%02X\n", address, expected, actual);
        return 0;
    }
    return 1;
}

static int run_until_halt(cv_machine *machine, uint64_t max_ticks) {
    uint64_t elapsed = 0;
    while (elapsed < max_ticks) {
        cv_advance_result result;
        const uint64_t budget = max_ticks - elapsed < 127 ? max_ticks - elapsed : 127;
        if (cv_machine_advance(machine, budget, &result) != CV_STATUS_OK ||
            result.ticks_advanced != budget) {
            return 0;
        }
        elapsed += budget;
        if (result.cpu_state == CV_CPU_HALTED) return 1;
    }
    return 0;
}

static int run_until_ram(cv_machine *machine, uint16_t address, uint8_t expected,
                         uint64_t max_ticks) {
    uint64_t elapsed = 0;
    while (elapsed < max_ticks) {
        uint8_t actual = 0;
        cv_advance_result result;
        const uint64_t budget = max_ticks - elapsed < 127 ? max_ticks - elapsed : 127;
        if (get_ram(machine, address, &actual) && actual == expected) return 1;
        if (cv_machine_advance(machine, budget, &result) != CV_STATUS_OK ||
            result.ticks_advanced != budget) {
            return 0;
        }
        elapsed += budget;
        if (result.cpu_state == CV_CPU_HALTED) {
            return get_ram(machine, address, &actual) && actual == expected;
        }
    }
    return ram_equals(machine, address, expected);
}

static int trace_has_ordered_addresses(const cv_machine *machine,
                                       const uint16_t *addresses, size_t count) {
    size_t next = 0;
    size_t index;
    for (index = 0; index < machine->test_bus_trace_count && next < count; ++index) {
        if (Z80_GET_ADDR(machine->test_bus_trace[index].pins) == addresses[next]) ++next;
    }
    return next == count;
}

static int same_cpu_and_session(const cv_machine *left, const cv_machine *right) {
    const z80_t *a = &left->cpu;
    const z80_t *b = &right->cpu;
    return a->pc == b->pc && a->step == b->step && a->addr == b->addr &&
           a->pins == b->pins && a->int_bits == b->int_bits && a->af == b->af &&
           a->bc == b->bc && a->de == b->de && a->hl == b->hl && a->ix == b->ix &&
           a->iy == b->iy && a->wz == b->wz && a->sp == b->sp && a->ir == b->ir &&
           a->af2 == b->af2 && a->bc2 == b->bc2 && a->de2 == b->de2 && a->hl2 == b->hl2 &&
           a->im == b->im && a->iff1 == b->iff1 && a->iff2 == b->iff2 &&
           left->pins == right->pins && left->guest_ticks == right->guest_ticks &&
           memcmp(left->ram, right->ram, sizeof(left->ram)) == 0;
}

static void emit_byte(uint8_t *cart, size_t *position, uint8_t value) {
    cart[(*position)++] = value;
}

static void emit_ld_a_immediate(uint8_t *cart, size_t *position, uint8_t value) {
    emit_byte(cart, position, UINT8_C(0x3E));
    emit_byte(cart, position, value);
}

static void emit_store_a(uint8_t *cart, size_t *position, uint16_t address) {
    emit_byte(cart, position, UINT8_C(0x32));
    emit_byte(cart, position, (uint8_t)address);
    emit_byte(cart, position, (uint8_t)(address >> 8));
}

static void emit_load_a(uint8_t *cart, size_t *position, uint16_t address) {
    emit_byte(cart, position, UINT8_C(0x3A));
    emit_byte(cart, position, (uint8_t)address);
    emit_byte(cart, position, (uint8_t)(address >> 8));
}

static int test_real_nmi_round_trip(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    size_t position = 0x0100;
    size_t loop_start;
    size_t jump_not_zero_offset;
    size_t jump_not_zero_after;
    size_t jump_back_offset;
    size_t jump_back_after;
    size_t done_offset;
    const uint8_t handler[] = {
        UINT8_C(0x3E), UINT8_C(0x4D),             /* LD A,$4D */
        UINT8_C(0x32), UINT8_C(0x80), UINT8_C(0x60), /* LD ($6080),A */
        UINT8_C(0xED), UINT8_C(0x45)              /* RETN */
    };
    size_t index;

    REQUIRE(cart != NULL, "could not allocate synthetic NMI cartridge");
    cart[0] = UINT8_C(0xC3); /* JP $8100 */
    cart[1] = UINT8_C(0x00);
    cart[2] = UINT8_C(0x81);
    emit_byte(cart, &position, UINT8_C(0x31)); /* LD SP,$7FFF */
    emit_byte(cart, &position, UINT8_C(0xFF));
    emit_byte(cart, &position, UINT8_C(0x7F));
    for (index = 0; index < sizeof(handler); ++index) {
        emit_ld_a_immediate(cart, &position, handler[index]);
        emit_store_a(cart, &position, (uint16_t)(UINT16_C(0x6000) + index));
    }
    emit_ld_a_immediate(cart, &position, UINT8_C(0x37));
    emit_store_a(cart, &position, UINT16_C(0x6081));
    loop_start = position;
    emit_load_a(cart, &position, UINT16_C(0x6080));
    emit_byte(cart, &position, UINT8_C(0xFE)); /* CP $4D */
    emit_byte(cart, &position, UINT8_C(0x4D));
    emit_byte(cart, &position, UINT8_C(0x28)); /* JR Z,done */
    jump_not_zero_offset = position++;
    jump_not_zero_after = position;
    emit_byte(cart, &position, UINT8_C(0x18)); /* JR loop */
    jump_back_offset = position++;
    jump_back_after = position;
    done_offset = position;
    emit_ld_a_immediate(cart, &position, UINT8_C(0xA5));
    emit_store_a(cart, &position, UINT16_C(0x6082));
    emit_byte(cart, &position, UINT8_C(0x76)); /* HALT */
    cart[jump_not_zero_offset] = (uint8_t)((int)done_offset - (int)jump_not_zero_after);
    cart[jump_back_offset] = (uint8_t)((int)loop_start - (int)jump_back_after);

    REQUIRE(make_machine(&machine, cart), "could not create NMI test machine");
    REQUIRE(run_until_ram(machine, UINT16_C(0x6081), UINT8_C(0x37), UINT64_C(20000)),
            "guest did not install the RAM handler and reach its NMI wait loop");
    REQUIRE(ram_equals(machine, UINT16_C(0x6080), 0),
            "NMI marker changed before the injected line");
    cv_test_reset_observations(machine);
    cv_test_pulse_nmi(machine);
    {
        cv_advance_result tick;
        REQUIRE(cv_machine_advance(machine, 1, &tick) == CV_STATUS_OK &&
                    tick.ticks_advanced == 1,
                "private NMI pulse did not advance one real CPU tick");
    }
    cv_test_release_nmi(machine);
    REQUIRE(run_until_ram(machine, UINT16_C(0x6082), UINT8_C(0xA5), UINT64_C(20000)),
            "real NMI handler did not run and resume its mainline continuation");
    REQUIRE(ram_equals(machine, UINT16_C(0x6080), UINT8_C(0x4D)) &&
                ram_equals(machine, UINT16_C(0x6081), UINT8_C(0x37)) &&
                ram_equals(machine, UINT16_C(0x6082), UINT8_C(0xA5)),
            "NMI handler result or pre/post-interrupt continuation markers are wrong");
    {
        const uint16_t route[] = {UINT16_C(0x0066), UINT16_C(0x0067),
                                  UINT16_C(0x0068), UINT16_C(0x6000)};
        REQUIRE(trace_has_ordered_addresses(machine, route, sizeof(route) / sizeof(route[0])),
                "NMI did not fetch the $0066 shim and execute the $6000 RAM handler");
        REQUIRE(!machine->test_bus_trace_overflow,
                "NMI bus trace overflowed its fixed test buffer");
    }
    puts("EVIDENCE cpu.nmi:passed");

cleanup:
    cv_machine_destroy(machine);
    free(cart);
    return result;
}

static int test_reset_fetch_order(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    const uint16_t route[] = {0, 1, 2, UINT16_C(0x8000)};

    REQUIRE(cart != NULL, "could not allocate reset test cartridge");
    cart[0] = UINT8_C(0x3E);
    cart[1] = UINT8_C(0x5A);
    cart[2] = UINT8_C(0x32);
    REQUIRE(make_machine(&machine, cart), "could not create reset test machine");
    cv_test_reset_observations(machine);
    {
        cv_advance_result tick;
        REQUIRE(cv_machine_advance(machine, 32, &tick) == CV_STATUS_OK &&
                    tick.ticks_advanced == 32,
                "reset bus vector could not advance the real CPU");
    }
    REQUIRE(trace_has_ordered_addresses(machine, route, sizeof(route) / sizeof(route[0])),
            "reset trace must fetch $0000/$0001/$0002 before entering $8000");
    REQUIRE((machine->test_bus_trace[0].pins & (Z80_M1 | Z80_MREQ | Z80_RD)) ==
                (Z80_M1 | Z80_MREQ | Z80_RD),
            "reset must begin with a real M1 memory read at $0000");
    puts("EVIDENCE cpu.reset:passed");

cleanup:
    cv_machine_destroy(machine);
    free(cart);
    return result;
}

static int test_memory_map_edges_and_ram_aliases(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)malloc(CV_CARTRIDGE_SIZE_BYTES);
    size_t position = 0;
    size_t index;
    static const uint16_t addresses[] = {
        UINT16_C(0x0000), UINT16_C(0x1FFF), UINT16_C(0x2000), UINT16_C(0x5FFF),
        UINT16_C(0x6000), UINT16_C(0x7FFF), UINT16_C(0x8000), UINT16_C(0x9FFF),
        UINT16_C(0xA000), UINT16_C(0xBFFF), UINT16_C(0xC000), UINT16_C(0xDFFF),
        UINT16_C(0xE000), UINT16_C(0xFFFF)
    };
    static const uint8_t writes[] = {
        0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26,
        0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D
    };
    static const uint8_t expected[] = {
        0xC3, 0x00, 0xFF, 0xFF, 0x24, 0x25, 0x3E,
        0x91, 0xA2, 0xB3, 0xC4, 0xD5, 0xE6, 0xF7
    };

    REQUIRE(cart != NULL, "could not allocate memory-map cartridge");
    memset(cart, UINT8_C(0x5A), CV_CARTRIDGE_SIZE_BYTES);
    cart[0x1FFF] = UINT8_C(0x91);
    cart[0x2000] = UINT8_C(0xA2);
    cart[0x3FFF] = UINT8_C(0xB3);
    cart[0x4000] = UINT8_C(0xC4);
    cart[0x5FFF] = UINT8_C(0xD5);
    cart[0x6000] = UINT8_C(0xE6);
    cart[0x7FFF] = UINT8_C(0xF7);
    for (index = 0; index < sizeof(addresses) / sizeof(addresses[0]); ++index) {
        const uint16_t marker = (uint16_t)(UINT16_C(0x6100) + index);
        emit_ld_a_immediate(cart, &position, writes[index]);
        emit_store_a(cart, &position, addresses[index]);
        emit_load_a(cart, &position, addresses[index]);
        emit_store_a(cart, &position, marker);
    }
    for (index = 0; index < 8; ++index) {
        emit_load_a(cart, &position, (uint16_t)(UINT16_C(0x6000) + index * 0x0400));
        emit_store_a(cart, &position, (uint16_t)(UINT16_C(0x6200) + index));
        emit_load_a(cart, &position, (uint16_t)(UINT16_C(0x63FF) + index * 0x0400));
        emit_store_a(cart, &position, (uint16_t)(UINT16_C(0x6210) + index));
    }
    emit_byte(cart, &position, UINT8_C(0x76));
    REQUIRE(position < CV_CARTRIDGE_SIZE_BYTES,
            "memory-map test program exceeded the exact flat cartridge extent");
    REQUIRE(make_machine(&machine, cart), "could not create memory-map test machine");
    cv_test_reset_observations(machine);
    REQUIRE(run_until_halt(machine, UINT64_C(30000)),
            "CPU did not finish all memory-map boundary and alias reads");
    for (index = 0; index < sizeof(addresses) / sizeof(addresses[0]); ++index) {
        REQUIRE(ram_equals(machine, (uint16_t)(UINT16_C(0x6100) + index), expected[index]),
                "CPU-written boundary marker disagrees with the independent literal map");
    }
    for (index = 0; index < 8; ++index) {
        REQUIRE(ram_equals(machine, (uint16_t)(UINT16_C(0x6200) + index), UINT8_C(0x24)) &&
                    ram_equals(machine, (uint16_t)(UINT16_C(0x6210) + index), UINT8_C(0x25)),
                "a RAM mirror did not expose its shared 1 KiB physical byte");
    }
    REQUIRE(!machine->test_bus_trace_overflow,
            "memory-map trace overflowed its fixed test buffer");
    puts("EVIDENCE bus.memory_map:passed");

cleanup:
    cv_machine_destroy(machine);
    free(cart);
    return result;
}

static uint64_t service_io(cv_machine *machine, uint16_t port, bool write, uint8_t value,
                           bool acknowledge) {
    uint64_t control = Z80_IORQ;
    uint64_t pins;
    uint64_t serviced;
    control |= write ? Z80_WR : Z80_RD;
    if (acknowledge) control |= Z80_M1;
    pins = Z80_MAKE_PINS(control, port, value);
    (void)cv_bus_service(machine, 0);
    serviced = cv_bus_service(machine, pins);
    (void)cv_bus_service(machine, 0);
    return serviced;
}

static int test_io_decode_and_acknowledge(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint32_t dispatches_before_ack;
    uint64_t pins;
    uint64_t serviced;

    REQUIRE(make_machine(&machine, NULL), "could not create I/O decoder test machine");
    cv_test_reset_observations(machine);
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x0080), true, 0x11, false)) == 0x11 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x129F), true, 0x12, false)) == 0x12,
            "$80/$9F and high-byte mirrors must preserve ordinary I/O write data");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), true, 0x21, false)) == 0x21 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x00A1), true, 0x22, false)) == 0x22 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x38BF), true, 0x23, false)) == 0x23,
            "VDP data/control mode or high-byte I/O mirror was lost");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00C0), true, 0x31, false)) == 0x31 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x22DF), true, 0x32, false)) == 0x32 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x00E0), true, 0x41, false)) == 0x41 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x00FF), true, 0x42, false)) == 0x42,
            "$C0/$DF and $E0/$FF windows were not dispatched independently");
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x0580), false, 0, false)) == 0xFF &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x01C0), false, 0, false)) == 0xFF &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x02A0), false, 0, false)) == 0x00 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x02A1), false, 0, false)) == 0x00 &&
                Z80_GET_DATA(service_io(machine, UINT16_C(0x00E1), false, 0, false)) == 0x7F,
            "implemented VDP data/status reads or unrelated $FF placeholders changed");
    REQUIRE(machine->test_io_dispatches[CV_TEST_IO_80_WRITE] == 2 &&
                machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_DATA] == 1 &&
                machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_CONTROL] == 2 &&
                machine->test_io_dispatches[CV_TEST_IO_C0_WRITE] == 2 &&
                machine->test_io_dispatches[CV_TEST_IO_E0_WRITE] == 2 &&
                machine->test_io_dispatches[CV_TEST_IO_A0_READ_DATA] == 1 &&
                machine->test_io_dispatches[CV_TEST_IO_A0_READ_CONTROL] == 1 &&
                machine->test_io_dispatches[CV_TEST_IO_E0_READ] == 1,
            "I/O low-byte windows, A0 modes, directions and high-page mirrors collided");
    dispatches_before_ack = machine->test_io_dispatches[CV_TEST_IO_A0_READ_DATA];
    pins = Z80_MAKE_PINS(Z80_IORQ | Z80_M1 | Z80_RD, UINT16_C(0x12A0), 0);
    serviced = cv_bus_service(machine, pins);
    REQUIRE(machine->test_io_dispatches[CV_TEST_IO_A0_READ_DATA] == dispatches_before_ack,
            "IORQ+M1 interrupt acknowledge dispatched as an ordinary VDP read");
    (void)serviced;
    pins = Z80_MAKE_PINS(Z80_MREQ | Z80_RD, UINT16_C(0x00A0), 0);
    serviced = cv_bus_service(machine, pins);
    REQUIRE(Z80_GET_DATA(serviced) == 0,
            "memory reads must stay separate from the I/O port space");
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x20), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x40), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x5A), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x20), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x00), false);
    REQUIRE(Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0, false)) == 0x5A,
            "memory and I/O spaces must remain distinct for the same low address");
    puts("EVIDENCE bus.io_decode:passed");

cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_vdp_read_address_prefetch(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t first;
    uint8_t second;

    REQUIRE(make_machine(&machine, NULL), "could not create VDP protocol test machine");
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x00), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x40), false);
    (void)service_io(machine, UINT16_C(0x00A0), true, UINT8_C(0x5A), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x00), false);
    (void)service_io(machine, UINT16_C(0x00A1), true, UINT8_C(0x00), false);
    first = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0, false));
    second = Z80_GET_DATA(service_io(machine, UINT16_C(0x00A0), false, 0, false));
    REQUIRE(first == UINT8_C(0x5A) && second == UINT8_C(0x00),
            "read-address command must prefetch the addressed VRAM byte before the first data read");
cleanup:
    cv_machine_destroy(machine);
    return result;
}

static int test_real_cpu_read_write_io(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);

    REQUIRE(cart != NULL, "could not allocate CPU read/write test cartridge");
    cart[0] = UINT8_C(0x3E); /* LD A,$5C */
    cart[1] = UINT8_C(0x5C);
    cart[2] = UINT8_C(0x32); /* LD ($6100),A */
    cart[3] = UINT8_C(0x00);
    cart[4] = UINT8_C(0x61);
    cart[5] = UINT8_C(0x3A); /* LD A,($6100) */
    cart[6] = UINT8_C(0x00);
    cart[7] = UINT8_C(0x61);
    cart[8] = UINT8_C(0xD3); /* OUT ($80),A; full port is $5C80 */
    cart[9] = UINT8_C(0x80);
    cart[10] = UINT8_C(0xDB); /* IN A,($E1); full port is $5CE1 */
    cart[11] = UINT8_C(0xE1);
    cart[12] = UINT8_C(0x32); /* LD ($6101),A */
    cart[13] = UINT8_C(0x01);
    cart[14] = UINT8_C(0x61);
    cart[15] = UINT8_C(0x76);
    REQUIRE(make_machine(&machine, cart), "could not create CPU read/write test machine");
    cv_test_reset_observations(machine);
    REQUIRE(run_until_halt(machine, UINT64_C(5000)),
            "real CPU read/write and I/O instruction sequence did not halt");
    REQUIRE(ram_equals(machine, UINT16_C(0x6100), UINT8_C(0x5C)) &&
                ram_equals(machine, UINT16_C(0x6101), UINT8_C(0x7F)),
            "CPU memory read/write or next-tick I/O read delivery was wrong");
    REQUIRE(machine->test_io_dispatches[CV_TEST_IO_80_WRITE] == 1 &&
                machine->test_io_dispatches[CV_TEST_IO_E0_READ] == 1,
            "real CPU OUT/IN instructions missed their selected port windows");
    puts("EVIDENCE cpu.read_write_io:passed");

cleanup:
    cv_machine_destroy(machine);
    free(cart);
    return result;
}

static int trace_has_request_and_wait(const cv_machine *machine, bool write) {
    size_t index;
    for (index = 0; index < machine->test_bus_trace_count; ++index) {
        const uint64_t pins = machine->test_bus_trace[index].pins;
        if ((pins & (Z80_IORQ | (write ? Z80_WR : Z80_RD))) ==
                (Z80_IORQ | (write ? Z80_WR : Z80_RD)) &&
            (pins & Z80_WAIT) != 0) {
            return 1;
        }
    }
    return 0;
}

static int test_wait_hold_once_and_m1_policy(void) {
    int result = 1;
    cv_machine *machine = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    uint64_t pins;
    uint64_t first;
    uint64_t held;
    uint64_t released;
    size_t index;
    unsigned int m1_count = 0;
    unsigned int m1_wait_count = 0;

    REQUIRE(cart != NULL, "could not allocate WAIT test cartridge");
    cart[0] = UINT8_C(0x3E); /* LD A,$5A */
    cart[1] = UINT8_C(0x5A);
    cart[2] = UINT8_C(0xD3); /* OUT ($A0),A; low-byte A0 data mode */
    cart[3] = UINT8_C(0xA0);
    cart[4] = UINT8_C(0x3E);
    cart[5] = UINT8_C(0x33);
    cart[6] = UINT8_C(0x32);
    cart[7] = UINT8_C(0x00);
    cart[8] = UINT8_C(0x61);
    cart[9] = UINT8_C(0x76);
    REQUIRE(make_machine(&machine, cart), "could not create WAIT test machine");
    cv_test_reset_observations(machine);

    machine->test_force_wait = true;
    pins = Z80_MAKE_PINS(Z80_IORQ | Z80_WR, UINT16_C(0x5AA0), UINT8_C(0x5A));
    first = cv_bus_service(machine, pins);
    held = cv_bus_service(machine, first);
    machine->test_force_wait = false;
    released = cv_bus_service(machine, held);
    REQUIRE((first & Z80_WAIT) != 0 && (held & Z80_WAIT) != 0 &&
                (released & Z80_WAIT) == 0,
            "held I/O write did not retain WAIT until its explicit release");
    REQUIRE(machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_DATA] == 1,
            "WAIT-held I/O write dispatched more than once");
    (void)cv_bus_service(machine, 0);

    machine->ram[0] = UINT8_C(0x19);
    machine->test_force_wait = true;
    pins = Z80_MAKE_PINS(Z80_MREQ | Z80_RD, UINT16_C(0x6000), 0);
    first = cv_bus_service(machine, pins);
    machine->ram[0] = UINT8_C(0x2B);
    held = cv_bus_service(machine, first);
    machine->test_force_wait = false;
    released = cv_bus_service(machine, held);
    REQUIRE(Z80_GET_DATA(first) == UINT8_C(0x19) &&
                Z80_GET_DATA(held) == UINT8_C(0x19) &&
                Z80_GET_DATA(released) == UINT8_C(0x19) &&
                machine->test_memory_read_dispatches == 1,
            "read data was not latched and delivered once throughout a held cycle");
    (void)cv_bus_service(machine, 0);

    machine->test_wait_io_write = true;
    cv_test_reset_observations(machine);
    REQUIRE(run_until_halt(machine, UINT64_C(5000)),
            "real CPU did not resume past its WAIT-stretched I/O write");
    REQUIRE(trace_has_request_and_wait(machine, true) &&
                machine->test_io_dispatches[CV_TEST_IO_A0_WRITE_DATA] == 1 &&
                ram_equals(machine, UINT16_C(0x6100), UINT8_C(0x33)),
            "real I/O write WAIT was missed, duplicated, or blocked continuation");
    for (index = 0; index < machine->test_bus_trace_count; ++index) {
        const uint64_t event = machine->test_bus_trace[index].pins;
        const bool opcode_read =
            (event & (Z80_M1 | Z80_MREQ | Z80_RD)) == (Z80_M1 | Z80_MREQ | Z80_RD);
        if (opcode_read) {
            ++m1_count;
            if ((event & Z80_WAIT) != 0) ++m1_wait_count;
        }
        if (!opcode_read && (event & (Z80_MREQ | Z80_IORQ | Z80_RD | Z80_WR)) != 0) {
            REQUIRE((event & Z80_WAIT) == 0 ||
                        (event & (Z80_IORQ | Z80_WR)) == (Z80_IORQ | Z80_WR),
                    "non-M1 cycle received an unexplained provisional wait");
        }
    }
    REQUIRE(m1_count > 0 && m1_wait_count == m1_count,
            "each opcode M1 must receive exactly one provisional wait (separate from injected I/O WAIT)");
    puts("EVIDENCE cpu.wait_once:passed");
    puts("EVIDENCE timing.provisional_m1:passed");

cleanup:
    cv_machine_destroy(machine);
    free(cart);
    return result;
}

static int test_halt_and_split_continuation(void) {
    int result = 1;
    cv_machine *whole = NULL;
    cv_machine *split = NULL;
    uint8_t *cart = (uint8_t *)calloc(CV_CARTRIDGE_SIZE_BYTES, 1);
    cv_advance_result whole_result;
    cv_advance_result split_result;
    size_t index;

    REQUIRE(cart != NULL, "could not allocate continuation test cartridge");
    cart[0] = UINT8_C(0x3E); /* LD A,$42 */
    cart[1] = UINT8_C(0x42);
    cart[2] = UINT8_C(0x32); /* LD ($6100),A */
    cart[3] = UINT8_C(0x00);
    cart[4] = UINT8_C(0x61);
    cart[5] = UINT8_C(0x76);
    REQUIRE(make_machine(&whole, cart) && make_machine(&split, cart),
            "could not create split-continuation machine pair");
    cv_test_reset_observations(whole);
    cv_test_reset_observations(split);
    REQUIRE(cv_machine_advance(whole, 2048, &whole_result) == CV_STATUS_OK &&
                cv_machine_advance(split, 123, &split_result) == CV_STATUS_OK &&
                cv_machine_advance(split, 777, &split_result) == CV_STATUS_OK &&
                cv_machine_advance(split, 1148, &split_result) == CV_STATUS_OK,
            "whole or split partial-instruction advance was refused");
    REQUIRE(whole_result.ticks_advanced == 2048 && whole_result.cpu_state == CV_CPU_HALTED &&
                split_result.ticks_advanced == 1148 && split_result.cpu_state == CV_CPU_HALTED &&
                same_cpu_and_session(whole, split),
            "split budget did not preserve the same HALT and CPU continuation state");
    REQUIRE(ram_equals(whole, UINT16_C(0x6100), UINT8_C(0x42)) &&
                ram_equals(split, UINT16_C(0x6100), UINT8_C(0x42)),
            "CPU did not write the continuation guest's literal result");
    REQUIRE(cv_machine_advance(whole, 1, &whole_result) == CV_STATUS_OK &&
                cv_machine_advance(split, 1, &split_result) == CV_STATUS_OK &&
                whole_result.cpu_state == CV_CPU_HALTED &&
                split_result.cpu_state == CV_CPU_HALTED &&
                same_cpu_and_session(whole, split),
            "HALT must remain separate from budget stop while ticks continue");
    for (index = 0; index < whole->test_bus_trace_count; ++index) {
        if (Z80_GET_ADDR(whole->test_bus_trace[index].pins) == UINT16_C(0x8000)) break;
    }
    REQUIRE(index < whole->test_bus_trace_count,
            "split continuation trace did not show production cartridge fetches");
    puts("EVIDENCE cpu.halt_continuation:passed");

cleanup:
    cv_machine_destroy(whole);
    cv_machine_destroy(split);
    free(cart);
    return result;
}

int main(void) {
    if (!test_real_nmi_round_trip()) return 1;
    if (!test_reset_fetch_order()) return 1;
    if (!test_memory_map_edges_and_ram_aliases()) return 1;
    if (!test_io_decode_and_acknowledge()) return 1;
    if (!test_vdp_read_address_prefetch()) return 1;
    if (!test_real_cpu_read_write_io()) return 1;
    if (!test_wait_hold_once_and_m1_policy()) return 1;
    if (!test_halt_and_split_continuation()) return 1;
    return 0;
}

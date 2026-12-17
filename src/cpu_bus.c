#define CHIPS_IMPL
#include "cv_z80.h"

#include "internal.h"

#include <stdint.h>

/* Keep the mirrored decoder step bound honest if the pinned decoder changes. */
_Static_assert(CV_Z80_MAX_DECODER_STEP == Z80_M1_T4,
               "CV_Z80_MAX_DECODER_STEP must match the decoder's maximum step");

enum {
    CV_IO_SELECT_NONE = 0,
    CV_IO_SELECT_80_WRITE,
    CV_IO_SELECT_A0_READ_DATA,
    CV_IO_SELECT_A0_READ_CONTROL,
    CV_IO_SELECT_A0_WRITE_DATA,
    CV_IO_SELECT_A0_WRITE_CONTROL,
    CV_IO_SELECT_C0_WRITE,
    CV_IO_SELECT_E0_READ,
    CV_IO_SELECT_E0_WRITE
};

uint64_t cv_cpu_reset(cv_machine *machine) {
    machine->m1_wait_issued = false;
    machine->non_psg_wait = false;
    machine->bus_cycle_active = false;
    machine->write_serviced = false;
    machine->read_serviced = false;
    machine->read_latch = 0;
    machine->bus_signature = 0;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    machine->test_input_pins = 0;
    machine->test_force_wait = false;
    machine->test_wait_io_write = false;
    cv_test_reset_observations(machine);
#endif
    return z80_reset(&machine->cpu);
}

/* MegaCart (MAME-derived, not hardware-measured): the last bank is fixed at
   $8000-$BFFF, the selected bank shows at $C000-$FFFF, and a read of
   $FFC0-$FFFF selects a bank before returning its byte. */
static uint8_t cv_bus_read_megacart(cv_machine *machine, uint16_t address) {
    const uint32_t banks = machine->cartridge_size / (uint32_t)CV_MEGACART_BANK_SIZE_BYTES;
    uint32_t bank = banks - 1u;

    if (address >= UINT16_C(0xFFC0)) {
        machine->cartridge_bank = (uint8_t)(address & (banks - 1u));
    }
    if (address >= UINT16_C(0xC000)) bank = machine->cartridge_bank;
    return machine->cartridge[bank * (uint32_t)CV_MEGACART_BANK_SIZE_BYTES +
                              (uint32_t)(address & UINT16_C(0x3FFF))];
}

uint8_t cv_bus_read_memory(cv_machine *machine, uint16_t address) {
    if (address <= UINT16_C(0x1FFF)) {
        return machine->firmware[address];
    }
    if (address >= UINT16_C(0x6000) && address <= UINT16_C(0x7FFF)) {
        return machine->ram[address & UINT16_C(0x03FF)];
    }
    if (address >= UINT16_C(0x8000) && machine->cartridge != NULL) {
        if (machine->cartridge_kind == CV_CARTRIDGE_MEGACART) {
            return cv_bus_read_megacart(machine, address);
        }
        const uint16_t offset = (uint16_t)(address - UINT16_C(0x8000));
        if ((uint32_t)offset < machine->cartridge_size) {
            return machine->cartridge[offset];
        }
    }
    return UINT8_C(0xFF);
}

void cv_bus_write_memory(cv_machine *machine, uint16_t address, uint8_t value) {
    if (address >= UINT16_C(0x6000) && address <= UINT16_C(0x7FFF)) {
        machine->ram[address & UINT16_C(0x03FF)] = value;
    }
}

uint8_t cv_bus_read_io(cv_machine *machine, uint16_t port) {
    if (((uint8_t)port & UINT8_C(0xE0)) == UINT8_C(0xE0)) {
        return cv_input_read_port(machine, port);
    }
    if (((uint8_t)port & UINT8_C(0xE0)) == UINT8_C(0xA0)) {
        return cv_vdp_read_port(machine, port);
    }
    return UINT8_C(0xFF);
}

void cv_bus_write_io(cv_machine *machine, uint16_t port, uint8_t value) {
    const uint8_t low = (uint8_t)port;
    if ((low & UINT8_C(0xE0)) == UINT8_C(0x80) ||
        (low & UINT8_C(0xE0)) == UINT8_C(0xC0)) {
        cv_input_write_port(machine, port, value);
        return;
    }
    if (((uint8_t)port & UINT8_C(0xE0)) == UINT8_C(0xA0)) {
        cv_vdp_write_port(machine, port, value);
        return;
    }
    if (((uint8_t)port & UINT8_C(0xE0)) == UINT8_C(0xE0)) {
        cv_psg_write(machine, value);
    }
}

static unsigned int cv_bus_io_select(uint16_t port, bool write) {
    const uint8_t low = (uint8_t)port;
    switch (low & UINT8_C(0xE0)) {
        case UINT8_C(0x80):
            return write ? CV_IO_SELECT_80_WRITE : CV_IO_SELECT_NONE;
        case UINT8_C(0xA0):
            if ((low & UINT8_C(0x01)) == 0) {
                return write ? CV_IO_SELECT_A0_WRITE_DATA : CV_IO_SELECT_A0_READ_DATA;
            }
            return write ? CV_IO_SELECT_A0_WRITE_CONTROL : CV_IO_SELECT_A0_READ_CONTROL;
        case UINT8_C(0xC0):
            return write ? CV_IO_SELECT_C0_WRITE : CV_IO_SELECT_NONE;
        case UINT8_C(0xE0):
            return write ? CV_IO_SELECT_E0_WRITE : CV_IO_SELECT_E0_READ;
        default:
            return CV_IO_SELECT_NONE;
    }
}

static bool cv_is_bus_request(uint64_t pins) {
    return (pins & (Z80_MREQ | Z80_IORQ)) != 0 && (pins & (Z80_RD | Z80_WR)) != 0;
}

static uint64_t cv_bus_signature(uint64_t pins) {
    /* Data is deliberately excluded: read data is written back into pins. */
    return pins & (UINT64_C(0xFFFF) | Z80_M1 | Z80_MREQ | Z80_IORQ | Z80_RD | Z80_WR);
}

static void cv_bus_trace(cv_machine *machine, uint64_t pins) {
#if defined(COLECO_ENABLE_TEST_SEAMS)
    const bool request = cv_is_bus_request(pins);
    const bool acknowledge = (pins & (Z80_IORQ | Z80_M1)) == (Z80_IORQ | Z80_M1);
    if (request || acknowledge) {
        if (machine->test_bus_trace_count < CV_TEST_BUS_TRACE_CAPACITY) {
            cv_test_bus_event *event = &machine->test_bus_trace[machine->test_bus_trace_count++];
            event->pins = pins;
            event->guest_tick = machine->guest_ticks + UINT64_C(1);
        } else {
            machine->test_bus_trace_overflow = true;
        }
    }
    if ((pins & Z80_WAIT) != 0) {
        if (machine->test_wait_trace_count < CV_TEST_WAIT_TRACE_CAPACITY) {
            cv_test_wait_event *event =
                &machine->test_wait_trace[machine->test_wait_trace_count++];
            event->pins = pins;
            event->guest_tick = machine->guest_ticks + UINT64_C(1);
            event->psg_busy_edges = machine->psg.ready_busy_edges;
            event->non_psg_wait = machine->non_psg_wait;
        } else {
            machine->test_wait_trace_overflow = true;
        }
    }
#else
    (void)machine;
    (void)pins;
#endif
}

uint64_t cv_bus_service(cv_machine *machine, uint64_t pins) {
    const bool request = cv_is_bus_request(pins);
    const bool write = (pins & Z80_WR) != 0;
    const bool memory = (pins & Z80_MREQ) != 0;
    const bool io = !memory && (pins & Z80_IORQ) != 0;
    const bool acknowledge = (pins & (Z80_IORQ | Z80_M1)) == (Z80_IORQ | Z80_M1);
    const uint64_t signature = request ? cv_bus_signature(pins) : 0;
    bool wait_requested = false;

    if (!request) {
        machine->bus_cycle_active = false;
        machine->write_serviced = false;
        machine->read_serviced = false;
    } else if (!machine->bus_cycle_active || signature != machine->bus_signature) {
        machine->bus_cycle_active = true;
        machine->write_serviced = false;
        machine->read_serviced = false;
        machine->bus_signature = signature;
    }

    if (request && acknowledge) {
        /* Interrupt acknowledge is not an ordinary mapped I/O operation. */
    } else if (request && !write) {
        if (!machine->read_serviced) {
            if (memory) {
                machine->read_latch = cv_bus_read_memory(machine, Z80_GET_ADDR(pins));
#if defined(COLECO_ENABLE_TEST_SEAMS)
                ++machine->test_memory_read_dispatches;
#endif
            } else if (io) {
                const unsigned int selector = cv_bus_io_select(Z80_GET_ADDR(pins), false);
                machine->read_latch = cv_bus_read_io(machine, Z80_GET_ADDR(pins));
#if defined(COLECO_ENABLE_TEST_SEAMS)
                if (selector != CV_IO_SELECT_NONE) {
                    ++machine->test_io_dispatches[selector];
                }
#else
                (void)selector;
#endif
            } else {
                machine->read_latch = UINT8_C(0xFF);
            }
            machine->read_serviced = true;
        }
        Z80_SET_DATA(pins, machine->read_latch);
    } else if (request && write && !acknowledge && !machine->write_serviced) {
        if (memory) {
            cv_bus_write_memory(machine, Z80_GET_ADDR(pins), Z80_GET_DATA(pins));
#if defined(COLECO_ENABLE_TEST_SEAMS)
            ++machine->test_memory_write_dispatches;
#endif
        } else if (io) {
            const unsigned int selector = cv_bus_io_select(Z80_GET_ADDR(pins), true);
            cv_bus_write_io(machine, Z80_GET_ADDR(pins), Z80_GET_DATA(pins));
#if defined(COLECO_ENABLE_TEST_SEAMS)
            if (selector != CV_IO_SELECT_NONE) {
                ++machine->test_io_dispatches[selector];
            }
#else
            (void)selector;
#endif
        }
        machine->write_serviced = true;
    }

    if ((pins & (Z80_M1 | Z80_MREQ | Z80_RD)) == (Z80_M1 | Z80_MREQ | Z80_RD)) {
        if (!machine->m1_wait_issued) {
            wait_requested = true;
            machine->m1_wait_issued = true;
        }
    } else {
        machine->m1_wait_issued = false;
    }
#if defined(COLECO_ENABLE_TEST_SEAMS)
    if (machine->test_force_wait || (machine->test_wait_io_write && io && write)) {
        wait_requested = true;
    }
#endif
    machine->non_psg_wait = wait_requested;
    if (wait_requested || cv_psg_busy(machine)) {
        pins |= Z80_WAIT;
    } else {
        pins &= ~Z80_WAIT;
    }
    cv_bus_trace(machine, pins);
    return pins;
}

uint64_t cv_cpu_tick(cv_machine *machine) {
    uint64_t input_pins = machine->pins & ~(Z80_NMI | Z80_WAIT);
    uint64_t pins;
    if (machine->non_psg_wait || cv_psg_busy(machine)) input_pins |= Z80_WAIT;
    if (cv_vdp_nmi_pending(machine)) input_pins |= Z80_NMI;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    input_pins |= machine->test_input_pins;
#endif
    pins = z80_tick(&machine->cpu, input_pins);
    pins &= ~Z80_NMI;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    /* Keep injected edge-triggered lines out of the saved bus output mask. */
    pins &= ~machine->test_input_pins;
#endif
    return cv_bus_service(machine, pins);
}

#ifndef COLECOLOCO_INTERNAL_H
#define COLECOLOCO_INTERNAL_H

#include "colecoloco.h"
#include "cv_z80.h"

#include <stdbool.h>

_Static_assert(sizeof(bool) == 1, "the state visitor encodes booleans as one byte");

enum {
    CV_VDP_STATE_MAGIC_SIZE = 8,
    CV_VDP_STATE_SCHEMA_VERSION = 1
};

/* Eight-byte state-file magic; sizeof includes the terminating NUL. */
#define CV_VDP_STATE_MAGIC "CVDPSA01"

_Static_assert(sizeof(CV_VDP_STATE_MAGIC) - 1 == CV_VDP_STATE_MAGIC_SIZE,
               "the state magic must be exactly eight bytes");

/* The single production machine envelope. The header is fixed width and
   little-endian: magic, schema, block count, payload length, flags, guest tick
   and CRC-32. The payload is the identity block plus six state blocks; MegaCart sessions
   (schemas 2 and 4) append the selected bank as a seventh. */
enum {
    CV_MACHINE_STATE_MAGIC_SIZE = 8,
    CV_MACHINE_STATE_SCHEMA_VERSION = CV_STATE_SCHEMA_VERSION,
    CV_MACHINE_STATE_BLOCK_COUNT = 6,
    CV_MACHINE_STATE_HEADER_SIZE = 8 + 4 + 4 + 4 + 4 + 8 + 4,
    CV_MACHINE_STATE_CRC_OFFSET = 8 + 4 + 4 + 4 + 4 + 8,
    CV_MACHINE_STATE_IDENTITY_SIZE = 4 + 4 + 4 + 4 + 8 + 8,
    CV_MACHINE_STATE_IDENTITY_OFFSET = CV_MACHINE_STATE_HEADER_SIZE,
    CV_MACHINE_STATE_FIELD_LENGTH_SIZE = 4
};

/* Eight-byte machine-state magic; sizeof includes the terminating NUL. */
#define CV_MACHINE_STATE_MAGIC "CVMSTA01"

_Static_assert(sizeof(CV_MACHINE_STATE_MAGIC) - 1 == CV_MACHINE_STATE_MAGIC_SIZE,
               "the machine state magic must be exactly eight bytes");

/* The pinned Z80 decoder switches on cpu.step and ends in
   __builtin_unreachable(); its reachable steps are exactly the contiguous
   range 0..Z80_M1_T4 (1708). z80.h only exposes Z80_M1_T4 to the CHIPS_IMPL
   translation unit, so mirror the bound here and let src/cpu_bus.c assert it
   against the decoder-owned constant. */
#define CV_Z80_MAX_DECODER_STEP 1708

enum {
    CV_BIOS_SIZE = CV_FIRMWARE_SIZE_BYTES,
    CV_CART_SIZE = CV_CARTRIDGE_SIZE_BYTES,
    CV_VDP_VRAM_SIZE = 16384,
    CV_VDP_DOTS_PER_LINE = 342,
    CV_VDP_LINES_PER_FIELD = 262,
    CV_VDP_SPRITE_BUFFER_ENTRIES = 320,
    CV_VDP_SPRITE_LEFT_MARGIN = 32
};

/* The public field length and sample maximum follow from the raster and clock. */
_Static_assert(CV_VDP_LINES_PER_FIELD * CV_VDP_DOTS_PER_LINE * 2 ==
                   CV_NTSC_FIELD_TICKS * 3,
               "a field is three master ticks per CPU tick and two per dot");
_Static_assert(((long long)CV_NTSC_FIELD_TICKS * CV_AUDIO_SAMPLE_RATE_HZ +
                CV_NTSC_CPU_CLOCK_HZ - 1) /
                       CV_NTSC_CPU_CLOCK_HZ ==
                   CV_NTSC_MAX_FIELD_AUDIO_SAMPLES,
               "the field sample maximum is the field length in samples, rounded up");

enum {
    CV_VDP_STATUS_F = 0x80,
    CV_VDP_STATUS_5S = 0x40,
    CV_VDP_STATUS_C = 0x20,
    CV_VDP_STATUS_FS = 0x1F
};

/* Mode identity comes only from R0 bit 1, R1 bit 3 and R1 bit 4. */
typedef enum cv_vdp_mode {
    CV_VDP_MODE_GRAPHICS_I = 0,
    CV_VDP_MODE_GRAPHICS_II,
    CV_VDP_MODE_MULTICOLOR,
    CV_VDP_MODE_TEXT,
    CV_VDP_MODE_ILLEGAL
} cv_vdp_mode;

/* The public cv_video_mode values are a published ABI surface; these assertions
   keep them aligned with the internal decoder's enum. */
_Static_assert((int)CV_VIDEO_MODE_GRAPHICS_I == (int)CV_VDP_MODE_GRAPHICS_I,
               "public and internal Graphics I mode values must agree");
_Static_assert((int)CV_VIDEO_MODE_GRAPHICS_II == (int)CV_VDP_MODE_GRAPHICS_II,
               "public and internal Graphics II mode values must agree");
_Static_assert((int)CV_VIDEO_MODE_MULTICOLOR == (int)CV_VDP_MODE_MULTICOLOR,
               "public and internal Multicolor mode values must agree");
_Static_assert((int)CV_VIDEO_MODE_TEXT == (int)CV_VDP_MODE_TEXT,
               "public and internal Text mode values must agree");
_Static_assert((int)CV_VIDEO_MODE_ILLEGAL == (int)CV_VDP_MODE_ILLEGAL,
               "public and internal Illegal mode values must agree");

#if defined(COLECO_ENABLE_TEST_SEAMS)
/* Deterministic renderer work accounting. This is test instrumentation, not
   guest state, so it is deliberately excluded from CV_VDP_STATE_FIELDS. */
typedef struct cv_vdp_work {
    uint64_t sat_scans;
    uint64_t sprite_pattern_bytes;
    uint64_t occupancy_tests;
    uint64_t background_samples;
    uint64_t composite_slots;
} cv_vdp_work;
#endif

typedef struct cv_vdp_state {
    uint8_t vram[CV_VDP_VRAM_SIZE];
    uint8_t registers[8];
    uint8_t control_latch;
    uint8_t read_buffer;
    uint8_t status;
    bool control_pending;
    uint16_t address;
    uint16_t raster_line;
    uint16_t raster_dot;
    uint8_t pixel_subphase;
    uint8_t draw_index;
    uint8_t completed_index;
    bool field_supported;
    bool has_completed_field;
    bool completed_supported;
    uint8_t frames[2][CV_VIDEO_PIXEL_BYTES];
    uint64_t completed_frame_number;
    uint64_t completed_at_tick;
    cv_vdp_mode mode_latched;
    uint16_t mode_latched_line;
    uint8_t sprite_color[CV_VDP_SPRITE_BUFFER_ENTRIES];
    uint8_t sprite_occ[CV_VDP_SPRITE_BUFFER_ENTRIES];
    bool sprite_line_valid;
    uint16_t sprite_line_number;
    uint8_t sprites_drawn_this_line;
    /* Diagnostic-only refusal attribution. The first unsupported cause in a
       field is captured in field_refused_mode/field_refused_reason and
       published to completed_mode/completed_refusal at field completion.
       These fields are outside the Phase 16 state schema: they are
       deliberately excluded from CV_VDP_STATE_FIELDS, so the query's mode and
       reason do not survive a state round-trip. Phase 17 must reconsider them
       when it freezes the save-state inventory. */
    cv_vdp_mode completed_mode;
    cv_video_refusal completed_refusal;
    bool field_refused;
    cv_vdp_mode field_refused_mode;
    cv_video_refusal field_refused_reason;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    /* Test instrumentation, deliberately excluded from CV_VDP_STATE_FIELDS. */
    cv_vdp_work work;
#endif
} cv_vdp_state;

/* The single state schema. One list drives export, import, comparison and the
   coverage/reset tests; there is no second serializer. Entry shape is
   X(type, name, count), where type is u8, u16, u64, b (bool) or mode
   (cv_vdp_mode). Adding, removing or reordering a field bumps
   CV_VDP_STATE_SCHEMA_VERSION. Test instrumentation, pointers and host clocks
   are deliberately absent. */
#define CV_VDP_STATE_FIELDS(X) \
    X(u8,   vram, CV_VDP_VRAM_SIZE) \
    X(u8,   registers, 8) \
    X(u8,   control_latch, 1) \
    X(u8,   read_buffer, 1) \
    X(u8,   status, 1) \
    X(b,    control_pending, 1) \
    X(u16,  address, 1) \
    X(u16,  raster_line, 1) \
    X(u16,  raster_dot, 1) \
    X(u8,   pixel_subphase, 1) \
    X(u8,   draw_index, 1) \
    X(u8,   completed_index, 1) \
    X(b,    field_supported, 1) \
    X(b,    has_completed_field, 1) \
    X(b,    completed_supported, 1) \
    X(u8,   frames, 2 * CV_VIDEO_PIXEL_BYTES) \
    X(u64,  completed_frame_number, 1) \
    X(u64,  completed_at_tick, 1) \
    X(mode, mode_latched, 1) \
    X(u16,  mode_latched_line, 1) \
    X(u8,   sprite_color, CV_VDP_SPRITE_BUFFER_ENTRIES) \
    X(u8,   sprite_occ, CV_VDP_SPRITE_BUFFER_ENTRIES) \
    X(b,    sprite_line_valid, 1) \
    X(u16,  sprite_line_number, 1) \
    X(u8,   sprites_drawn_this_line, 1)

typedef struct cv_psg_state {
    uint16_t tone_period[3];
    uint16_t tone_elapsed[3];
    uint8_t attenuation[4];
    uint8_t latched_register;
    uint8_t noise_control;
    uint16_t noise_lfsr;
    uint16_t noise_elapsed;
    uint8_t tone_output[3];
    uint8_t noise_output;
    uint8_t divider_phase;
    uint8_t ready_busy_edges;
    uint32_t sample_phase;
    uint64_t sample_index;
    /* Sum of the mix over the ticks of the unfinished sample interval. */
    int32_t sample_sum;
    int16_t audio_samples[CV_AUDIO_MAX_SAMPLES_PER_ADVANCE];
    uint32_t block_sample_count;
    uint64_t block_first_sample_index;
    uint64_t block_guest_tick_begin;
    uint64_t block_guest_tick_end;
    bool block_available;
} cv_psg_state;

/* The machine envelope field inventory. Each list drives export, validate,
   commit, measurement and coverage in one place. Entry shape is
   X(type, name, count); the VDP list reuses CV_VDP_STATE_FIELDS so there is no
   second VDP schema. Test instrumentation, pointers, host clocks and
   output-only bytes are deliberately absent. The PSG sample block is a single
   fixed-width `samples` entry over `audio_samples`: only the meaningful
   block_sample_count prefix is serialized and the unused tail is zero. */
#define CV_MACHINE_CPU_FIELDS(X) \
    X(u16, step, 1) \
    X(u16, addr, 1) \
    X(u8,  dlatch, 1) \
    X(u8,  opcode, 1) \
    X(u8,  hlx_idx, 1) \
    X(b,   prefix_active, 1) \
    X(u64, pins, 1) \
    X(u64, int_bits, 1) \
    X(u16, pc, 1) \
    X(u16, af, 1) \
    X(u16, bc, 1) \
    X(u16, de, 1) \
    X(u16, hl, 1) \
    X(u16, ix, 1) \
    X(u16, iy, 1) \
    X(u16, wz, 1) \
    X(u16, sp, 1) \
    X(u16, ir, 1) \
    X(u16, af2, 1) \
    X(u16, bc2, 1) \
    X(u16, de2, 1) \
    X(u16, hl2, 1) \
    X(u8,  im, 1) \
    X(b,   iff1, 1) \
    X(b,   iff2, 1)

#define CV_MACHINE_BUS_FIELDS(X) \
    X(u64, pins, 1) \
    X(b,   non_psg_wait, 1) \
    X(b,   m1_wait_issued, 1) \
    X(b,   bus_cycle_active, 1) \
    X(b,   write_serviced, 1) \
    X(b,   read_serviced, 1) \
    X(u8,  read_latch, 1) \
    X(u64, bus_signature, 1)

#define CV_MACHINE_PSG_FIELDS(X) \
    X(u16, tone_period, 3) \
    X(u16, tone_elapsed, 3) \
    X(u8,  attenuation, 4) \
    X(u8,  latched_register, 1) \
    X(u8,  noise_control, 1) \
    X(u16, noise_lfsr, 1) \
    X(u16, noise_elapsed, 1) \
    X(u8,  tone_output, 3) \
    X(u8,  noise_output, 1) \
    X(u8,  divider_phase, 1) \
    X(u8,  ready_busy_edges, 1) \
    X(u32, sample_phase, 1) \
    X(u64, sample_index, 1) \
    X(samples, audio_samples, 1) \
    X(u32, block_sample_count, 1) \
    X(u64, block_first_sample_index, 1) \
    X(u64, block_guest_tick_begin, 1) \
    X(u64, block_guest_tick_end, 1) \
    X(b,   block_available, 1)

/* Appended after every other field (and after the MegaCart bank), so the
   layout without it is a strict prefix of the current one. */
#define CV_MACHINE_SAMPLE_SUM_FIELDS(X) \
    X(u32, sample_sum, 1)

#define CV_MACHINE_INPUT_FIELDS(X) \
    X(u8,  controller_ports[0].directions, 1) \
    X(u8,  controller_ports[0].fire_buttons, 1) \
    X(u16, controller_ports[0].keypad_keys, 1) \
    X(u8,  controller_ports[1].directions, 1) \
    X(u8,  controller_ports[1].fire_buttons, 1) \
    X(u16, controller_ports[1].keypad_keys, 1) \
    X(b,   controller_keypad_selected, 1)

#define CV_MACHINE_VDP_FIELDS(X) CV_VDP_STATE_FIELDS(X)

#if defined(COLECO_ENABLE_TEST_SEAMS)
enum {
    CV_TEST_BUS_TRACE_CAPACITY = 4096,
    CV_TEST_WAIT_TRACE_CAPACITY = 4096,
    CV_TEST_IO_SELECTOR_COUNT = 9
};

typedef enum cv_test_io_selector {
    CV_TEST_IO_NONE = 0,
    CV_TEST_IO_80_WRITE,
    CV_TEST_IO_A0_READ_DATA,
    CV_TEST_IO_A0_READ_CONTROL,
    CV_TEST_IO_A0_WRITE_DATA,
    CV_TEST_IO_A0_WRITE_CONTROL,
    CV_TEST_IO_C0_WRITE,
    CV_TEST_IO_E0_READ,
    CV_TEST_IO_E0_WRITE
} cv_test_io_selector;

typedef struct cv_test_bus_event {
    uint64_t pins;
    uint64_t guest_tick;
} cv_test_bus_event;

typedef struct cv_test_wait_event {
    uint64_t pins;
    uint64_t guest_tick;
    uint8_t psg_busy_edges;
    bool non_psg_wait;
} cv_test_wait_event;

/* Defined only in the test build of the library. */
extern const unsigned char cv_test_seams_marker;
#endif

struct cv_machine {
    cv_profile_id profile;
    cv_boot_route boot_route;
    cv_cartridge_kind cartridge_kind;
    uint8_t firmware[CV_BIOS_SIZE];
    uint8_t ram[CV_RAM_SIZE_BYTES];
    uint8_t *cartridge;
    uint32_t cartridge_size;
    /* Selected MegaCart bank; zero for every other cartridge kind. */
    uint8_t cartridge_bank;
    /* Cached derived identity computed once at firmware/cartridge admission.
       Never serialized; the envelope carries the digest and compares it. */
    uint64_t firmware_digest;
    uint64_t cartridge_digest;
    uint64_t guest_ticks;
    cv_vdp_state vdp;
    cv_psg_state psg;
    cv_controller_state controller_ports[2];
    bool controller_keypad_selected;
    z80_t cpu;
    uint64_t pins;
    bool non_psg_wait;
    bool m1_wait_issued;
    bool bus_cycle_active;
    bool write_serviced;
    bool read_serviced;
    uint8_t read_latch;
    uint64_t bus_signature;
    /* Load scratch, too large for a host thread's stack. Not guest state, never
       serialized, and read only inside cv_machine_load_state. */
    cv_vdp_state staging_vdp;
    cv_psg_state staging_psg;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    uint64_t test_input_pins;
    bool test_force_wait;
    bool test_wait_io_write;
    bool test_naive_sprite_scan;
    cv_test_bus_event test_bus_trace[CV_TEST_BUS_TRACE_CAPACITY];
    size_t test_bus_trace_count;
    bool test_bus_trace_overflow;
    cv_test_wait_event test_wait_trace[CV_TEST_WAIT_TRACE_CAPACITY];
    size_t test_wait_trace_count;
    bool test_wait_trace_overflow;
    uint32_t test_io_dispatches[CV_TEST_IO_SELECTOR_COUNT];
    uint32_t test_memory_read_dispatches;
    uint32_t test_memory_write_dispatches;
#endif
};

uint64_t cv_cpu_reset(cv_machine *machine);
uint64_t cv_cpu_tick(cv_machine *machine);
uint8_t cv_bus_read_memory(cv_machine *machine, uint16_t address);
void cv_bus_write_memory(cv_machine *machine, uint16_t address, uint8_t value);
uint8_t cv_bus_read_io(cv_machine *machine, uint16_t port);
void cv_bus_write_io(cv_machine *machine, uint16_t port, uint8_t value);
void cv_input_reset(cv_machine *machine);
uint8_t cv_input_read_port(cv_machine *machine, uint16_t port);
void cv_input_write_port(cv_machine *machine, uint16_t port, uint8_t value);
void cv_psg_reset(cv_machine *machine);
void cv_psg_write(cv_machine *machine, uint8_t value);
void cv_psg_advance_tick(cv_machine *machine);
bool cv_psg_busy(const cv_machine *machine);
int16_t cv_psg_mix(const cv_machine *machine);
uint64_t cv_bus_service(cv_machine *machine, uint64_t pins);
void cv_vdp_reset(cv_machine *machine, bool clear_vram);
void cv_vdp_advance_tick(cv_machine *machine, uint64_t completed_tick);
bool cv_vdp_nmi_pending(const cv_machine *machine);
uint8_t cv_vdp_read_port(cv_machine *machine, uint16_t port);
void cv_vdp_write_port(cv_machine *machine, uint16_t port, uint8_t value);

#if defined(COLECO_ENABLE_TEST_SEAMS)
static inline void cv_test_reset_observations(cv_machine *machine) {
    size_t index;
    machine->test_bus_trace_count = 0;
    machine->test_bus_trace_overflow = false;
    machine->test_wait_trace_count = 0;
    machine->test_wait_trace_overflow = false;
    machine->test_memory_read_dispatches = 0;
    machine->test_memory_write_dispatches = 0;
    for (index = 0; index < CV_TEST_IO_SELECTOR_COUNT; ++index) {
        machine->test_io_dispatches[index] = 0;
    }
}

static inline void cv_test_pulse_nmi(cv_machine *machine) {
    machine->test_input_pins |= Z80_NMI;
}

static inline void cv_test_release_nmi(cv_machine *machine) {
    machine->test_input_pins &= ~Z80_NMI;
}

static inline void cv_test_set_guest_ticks(cv_machine *machine, uint64_t ticks) {
    machine->guest_ticks = ticks;
}

static inline void cv_test_set_naive_sprite_scan(cv_machine *machine, bool enabled) {
    machine->test_naive_sprite_scan = enabled;
}

uint64_t cv_vdp_work_total(const cv_vdp_work *work);
#endif

/* FNV-1a 64-bit identity digest over admitted firmware/cartridge bytes. */
uint64_t cv_state_fnv1a64(const uint8_t *data, size_t size);

#endif

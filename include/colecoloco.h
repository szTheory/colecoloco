#ifndef COLECOLOCO_H
#define COLECOLOCO_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Library version; the installed package accepts exactly this version. */
#define CV_VERSION_MAJOR 0
#define CV_VERSION_MINOR 8
#define CV_VERSION_PATCH 0
#define CV_VERSION_STRING "0.8.0"

typedef struct cv_machine cv_machine;

typedef struct cv_byte_span {
    const uint8_t *data;
    size_t size;
} cv_byte_span;

/* A borrowed mutable span. The pointer is owned by the machine and remains
   valid only until that machine is destroyed. */
typedef struct cv_mutable_byte_span {
    uint8_t *data;
    size_t size;
} cv_mutable_byte_span;

typedef enum cv_memory_region {
    CV_MEMORY_SYSTEM_RAM = 1
} cv_memory_region;

typedef enum cv_status {
    CV_STATUS_OK = 0,
    CV_STATUS_INVALID_ARGUMENT,
    CV_STATUS_UNSUPPORTED_PROFILE,
    CV_STATUS_FIRMWARE_REQUIRED,
    CV_STATUS_UNSUPPORTED_BOOT_ROUTE,
    CV_STATUS_CONTENT_INVALID,
    CV_STATUS_CONTENT_TOO_LARGE,
    CV_STATUS_CARTRIDGE_REQUIRED,
    CV_STATUS_NOT_RAM,
    CV_STATUS_TIME_OVERFLOW,
    CV_STATUS_NO_MEMORY,
    CV_STATUS_VIDEO_NOT_READY,
    CV_STATUS_BUFFER_TOO_SMALL,
    CV_STATUS_VIDEO_UNSUPPORTED,
    CV_STATUS_INPUT_INVALID,
    CV_STATUS_AUDIO_NOT_READY,
    CV_STATUS_AUDIO_BUFFER_TOO_SMALL,
    CV_STATUS_STATE_MISMATCH,
    CV_STATUS_STATE_INVALID
} cv_status;

typedef enum cv_profile_id {
    CV_PROFILE_BASE_NTSC = 1
} cv_profile_id;

typedef enum cv_boot_route {
    CV_BOOT_ORIGINAL_DIAGNOSTIC_SHIM = 1,
    CV_BOOT_NORMAL_FIRMWARE = 2
} cv_boot_route;

typedef enum cv_cartridge_kind {
    CV_CARTRIDGE_NONE = 0,
    CV_CARTRIDGE_FLAT_ROM = 1,
    CV_CARTRIDGE_MEGACART = 2
} cv_cartridge_kind;

typedef enum cv_guest_time_unit {
    CV_TIME_UNIT_CPU_T_STATE = 1
} cv_guest_time_unit;

enum cv_hardware_device_bit {
    CV_DEVICE_Z80A = 1u << 0,
    CV_DEVICE_BASE_RAM = 1u << 1,
    CV_DEVICE_VDP = 1u << 2,
    CV_DEVICE_PSG = 1u << 3,
    CV_DEVICE_CONTROLLER_PORT_1 = 1u << 4,
    CV_DEVICE_CONTROLLER_PORT_2 = 1u << 5
};

typedef struct cv_machine_config {
    cv_profile_id profile;
    cv_boot_route boot_route;
    /* Normal firmware requires exactly CV_FIRMWARE_SIZE_BYTES and is copied
       into the machine before cv_machine_create returns. The synthetic route
       requires an empty span. */
    cv_byte_span firmware;
} cv_machine_config;

typedef struct cv_profile_info {
    cv_profile_id profile;
    cv_boot_route boot_route;
    cv_cartridge_kind cartridge;
    cv_guest_time_unit guest_time_unit;
    uint64_t ticks_per_second_numerator;
    uint64_t ticks_per_second_denominator;
    uint64_t max_advance_ticks;
    uint32_t hardware_devices;
    /* Trailing additive field: the admitted cartridge image size (flat or
       MegaCart), or zero when no cartridge is loaded. Existing offsets are unchanged. */
    uint32_t cartridge_size_bytes;
} cv_profile_info;

typedef enum cv_cpu_state {
    CV_CPU_RUNNING = 0,
    CV_CPU_HALTED = 1
} cv_cpu_state;

typedef enum cv_advance_stop {
    CV_ADVANCE_BUDGET_EXHAUSTED = 0
} cv_advance_stop;

typedef struct cv_advance_result {
    uint64_t ticks_advanced;
    cv_advance_stop stop_reason;
    cv_cpu_state cpu_state;
} cv_advance_result;

typedef uint64_t cv_capability_mask;

enum cv_capability_bit {
    CV_CAP_FLAT_CARTRIDGE = UINT64_C(1) << 0,
    CV_CAP_RAM_PEEK = UINT64_C(1) << 1,
    CV_CAP_VIDEO_INDEXED_FRAME = UINT64_C(1) << 2,
    CV_CAP_STANDARD_CONTROLLER_INPUT = UINT64_C(1) << 3,
    CV_CAP_AUDIO_PCM_S16_MONO = UINT64_C(1) << 4,
    CV_CAP_VIDEO_SPRITES = UINT64_C(1) << 5,
    CV_CAP_VIDEO_COLLISION_STATUS = UINT64_C(1) << 6,
    CV_CAP_VIDEO_GRAPHICS_II = UINT64_C(1) << 7,
    CV_CAP_FLAT_CARTRIDGE_MULTI_SIZE = UINT64_C(1) << 8,
    CV_CAP_SAVE_STATE = UINT64_C(1) << 9,
    /* The borrowed mutable 1 KiB system-RAM span. */
    CV_CAP_RAM_WRITE = UINT64_C(1) << 10,
    /* 40x24 Text and 64x48 Multicolor indexed frames. */
    CV_CAP_VIDEO_TEXT = UINT64_C(1) << 11,
    CV_CAP_VIDEO_MULTICOLOR = UINT64_C(1) << 12,
    CV_CAP_MEGACART = UINT64_C(1) << 13
};

enum cv_controller_direction_bit {
    CV_DIRECTION_NORTH = 1u << 0,
    CV_DIRECTION_EAST = 1u << 1,
    CV_DIRECTION_SOUTH = 1u << 2,
    CV_DIRECTION_WEST = 1u << 3
};

enum cv_controller_fire_bit {
    CV_FIRE_LEFT = 1u << 0,
    CV_FIRE_RIGHT = 1u << 1,
    CV_FIRE_PURPLE = 1u << 2,
    CV_FIRE_BLUE = 1u << 3
};

enum cv_controller_key_bit {
    CV_KEYPAD_0 = 1u << 0,
    CV_KEYPAD_1 = 1u << 1,
    CV_KEYPAD_2 = 1u << 2,
    CV_KEYPAD_3 = 1u << 3,
    CV_KEYPAD_4 = 1u << 4,
    CV_KEYPAD_5 = 1u << 5,
    CV_KEYPAD_6 = 1u << 6,
    CV_KEYPAD_7 = 1u << 7,
    CV_KEYPAD_8 = 1u << 8,
    CV_KEYPAD_9 = 1u << 9,
    CV_KEYPAD_STAR = 1u << 10,
    CV_KEYPAD_HASH = 1u << 11
};

typedef struct cv_controller_state {
    uint8_t directions;
    uint8_t fire_buttons;
    uint16_t keypad_keys;
} cv_controller_state;

typedef struct cv_controller_inputs {
    cv_controller_state ports[2];
} cv_controller_inputs;

/* Normal-route firmware admission uses this exact extent. */
enum { CV_FIRMWARE_SIZE_BYTES = 8192 };

/* The flat loader takes 1 to CV_CARTRIDGE_SIZE_BYTES bytes. The 8K, 16K and 24K
   constants name common sizes and remain for source compatibility. */
enum {
    CV_CARTRIDGE_SIZE_8K_BYTES = 8192,
    CV_CARTRIDGE_SIZE_16K_BYTES = 16384,
    CV_CARTRIDGE_SIZE_24K_BYTES = 24576,
    CV_CARTRIDGE_SIZE_BYTES = 32768,
    CV_RAM_SIZE_BYTES = 1024,
    CV_MAX_ADVANCE_TICKS = 1000000,
    CV_VIDEO_WIDTH = 256,
    CV_VIDEO_HEIGHT = 192,
    CV_VIDEO_ROW_BYTES = 256,
    CV_VIDEO_PIXEL_BYTES = 49152,
    CV_VIDEO_FORMAT_PALETTE_INDEX8 = 1,
    CV_AUDIO_SAMPLE_RATE_HZ = 48000,
    CV_AUDIO_FORMAT_S16_MONO = 1,
    CV_AUDIO_MAX_SAMPLES_PER_ADVANCE = 13410
};

/* MegaCart admission uses exactly these five image sizes, in 16 KiB banks. */
enum {
    CV_MEGACART_BANK_SIZE_BYTES = 16384,
    CV_MEGACART_SIZE_64K_BYTES = 65536,
    CV_MEGACART_SIZE_128K_BYTES = 131072,
    CV_MEGACART_SIZE_256K_BYTES = 262144,
    CV_MEGACART_SIZE_512K_BYTES = 524288,
    CV_MEGACART_SIZE_1024K_BYTES = 1048576
};

/* Base NTSC values. The CPU clock is a model value, not a measurement. The
   sample maximum is per advance of one field, which yields 801 or 802 samples;
   CV_AUDIO_MAX_SAMPLES_PER_ADVANCE remains the bound for any accepted advance. */
enum {
    CV_NTSC_CPU_CLOCK_HZ = 3579545,
    CV_NTSC_FIELD_TICKS = 59736,
    CV_NTSC_MAX_FIELD_AUDIO_SAMPLES = 802
};

/* Schema written by cv_machine_save_state for a flat or empty session. It is
   schema 1 plus the unfinished audio sample's partial sum at the end. Schema 1
   states still load and are never written. */
#define CV_STATE_SCHEMA_VERSION 3
/* Schema written for a MegaCart session: the same plus the selected bank, which
   precedes the partial sum. Schema 2 states still load and are never written. */
#define CV_STATE_SCHEMA_VERSION_MEGACART 4
/* Rises when guest-visible output for the same content and inputs changes. */
#define CV_BEHAVIOR_REVISION 5

/* The nominal palette has one R, G, B triple per color index. */
enum {
    CV_PALETTE_ENTRY_COUNT = 16,
    CV_PALETTE_RGB888_BYTES = 48
};

typedef struct cv_video_frame_info {
    uint32_t width;
    uint32_t height;
    uint32_t row_bytes;
    uint32_t pixel_bytes;
    uint32_t format;
    uint64_t frame_number;
    uint64_t completed_at_tick;
} cv_video_frame_info;

typedef enum cv_video_mode {
    CV_VIDEO_MODE_GRAPHICS_I = 0,
    CV_VIDEO_MODE_GRAPHICS_II,
    CV_VIDEO_MODE_MULTICOLOR,
    CV_VIDEO_MODE_TEXT,
    CV_VIDEO_MODE_ILLEGAL
} cv_video_mode;

typedef enum cv_video_refusal {
    CV_VIDEO_REFUSAL_NONE = 0,
    CV_VIDEO_REFUSAL_TEXT,        /* reserved: no longer reported */
    CV_VIDEO_REFUSAL_MULTICOLOR,  /* reserved: no longer reported */
    CV_VIDEO_REFUSAL_EXTERNAL_VIDEO,
    CV_VIDEO_REFUSAL_ILLEGAL_MODE
} cv_video_refusal;

typedef struct cv_video_status_info {
    uint32_t supported;
    uint32_t latched_mode;
    uint32_t refusal_reason;
    uint64_t frame_number;
    uint64_t completed_at_tick;
} cv_video_status_info;

/* Sample k is the average of the PSG mix over the CPU ticks after boundary k up
   to and including boundary k+1 (74 or 75 ticks), truncated toward zero.
   Boundary n is tick ceil(n * 3579545 / 48000) after reset. */
typedef struct cv_audio_block_info {
    uint32_t sample_rate_hz;
    uint32_t format;
    uint32_t sample_count;
    uint32_t reserved;
    uint64_t first_sample_index;
    uint64_t guest_tick_begin;
    uint64_t guest_tick_end;
} cv_audio_block_info;

/* On refusal, a non-NULL out is cleared before config/span/profile/route checks. */
cv_status cv_machine_create(const cv_machine_config *config, cv_machine **out);
void cv_machine_destroy(cv_machine *machine);
cv_status cv_machine_reset(cv_machine *machine);
/* Copies a qualified two-port snapshot; refused updates leave machine state unchanged. */
cv_status cv_machine_set_controller_inputs(cv_machine *machine,
                                           const cv_controller_inputs *inputs);
/* Takes 1 to CV_CARTRIDGE_SIZE_BYTES non-NULL bytes. On success, copies exactly
   those bytes into a fresh session, stores that size, and returns $FF for every
   guest read at or above $8000 + size. */
cv_status cv_machine_load_flat_cartridge(cv_machine *machine, cv_byte_span image);
/* Loads a MegaCart image of exactly 65536, 131072, 262144, 524288 or 1048576
   bytes and starts a fresh session, like the flat loader. A refusal leaves the
   current session unchanged: a size above 1048576 is
   CV_STATUS_CONTENT_TOO_LARGE, any other size is CV_STATUS_CONTENT_INVALID.
   The last 16 KiB bank is fixed at $8000-$BFFF. $C000-$FFFF shows the selected
   bank, which is bank 0 after load and reset. A guest read or opcode fetch of
   $FFC0-$FFFF selects bank (address AND (bank count - 1)) and returns that
   bank's byte; writes do nothing. This mapping is derived from MAME and has not
   been measured on hardware. */
cv_status cv_machine_load_megacart(cv_machine *machine, cv_byte_span image);
/* Query outputs are written only on success. */
cv_status cv_machine_get_profile_info(const cv_machine *machine, cv_profile_info *out);
cv_status cv_machine_get_capabilities(const cv_machine *machine, cv_capability_mask *out);
/* Reports the latest completed field's mode, refusal reason, frame and tick.
   Writes the complete result only on success; before the first completed field
   it returns CV_STATUS_VIDEO_NOT_READY and leaves the output untouched. */
cv_status cv_machine_get_video_status(const cv_machine *machine, cv_video_status_info *out);
cv_status cv_machine_peek_ram(const cv_machine *machine, uint16_t guest_address,
                              uint8_t *out_byte);
/* Returns a borrowed mutable 1,024-byte system-RAM span for
   CV_MEMORY_SYSTEM_RAM only. The pointer is stable until destroy and is never
   reallocated by reset, cartridge replacement or state import. An unknown
   region or a NULL argument is refused without writing the output. */
cv_status cv_machine_get_memory_span(cv_machine *machine, cv_memory_region region,
                                     cv_mutable_byte_span *out);
/* Accepts 1..CV_MAX_ADVANCE_TICKS; a refusal leaves out and the machine unchanged. */
cv_status cv_machine_advance(cv_machine *machine, uint64_t tick_budget,
                             cv_advance_result *out);
/* Copies 49152 pixels; that written extent and sizeof(*out_info) must be
   disjoint. Address-range overflow is invalid. */
cv_status cv_machine_copy_video_frame(const cv_machine *machine, uint8_t *pixels,
                                      size_t capacity, cv_video_frame_info *out_info);
/* Copies the latest advance's PCM block without consuming it; overlap uses the
   sample_count * sizeof(*samples) bytes actually copied, not sample_capacity.
   Address-range overflow is invalid. */
cv_status cv_machine_copy_audio_block(const cv_machine *machine, int16_t *samples,
                                     size_t sample_capacity,
                                     cv_audio_block_info *out_info);
/* Copies the nominal palette of a profile: CV_PALETTE_RGB888_BYTES bytes in
   R, G, B order, entry 0 first, indexed like the frame pixels. No machine is
   needed. The values are nominal: they are derived from the VDP data manual and
   are not measured on any console or display. Entry 0 is transparent and given
   as black; the core resolves color 0 to the backdrop and a color 0 backdrop to
   black, so frames the core draws do not contain index 0. A loaded state can
   carry it, and the table then shows black; every frame index is below
   CV_PALETTE_ENTRY_COUNT. A refusal writes nothing; a NULL buffer is checked
   first, then the profile, then the capacity. */
cv_status cv_get_palette_rgb888(cv_profile_id profile, uint8_t *rgb, size_t capacity);
/* Exact machine-envelope size. It depends on the loaded cartridge kind, is
   fixed for a session, and must be queried after a cartridge load. */
cv_status cv_machine_get_state_size(const cv_machine *machine, size_t *out_size);
/* Writes exactly the reported size into caller-owned storage on success. Saving is
   a pure read: the machine is never mutated. */
cv_status cv_machine_save_state(const cv_machine *machine, uint8_t *buffer,
                                size_t capacity, size_t *out_len);
/* Validates the whole envelope and identity before committing. Refusal leaves the
   guest state and saved bytes unchanged; success clears stale output
   availability. */
cv_status cv_machine_load_state(cv_machine *machine, const uint8_t *buffer,
                                size_t length);

#ifdef __cplusplus
}
#endif

#endif

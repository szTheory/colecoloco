#include "internal.h"

#include <limits.h>
#include <string.h>

enum {
    CV_VDP_MASTER_TICKS_PER_CPU_TICK = 3,
    CV_VDP_MASTER_TICKS_PER_PIXEL = 2,
    CV_VDP_ACTIVE_LINES = CV_VIDEO_HEIGHT,
    CV_VDP_ACTIVE_DOTS = CV_VIDEO_WIDTH,
    CV_VDP_ACTIVE_END_LINE = CV_VIDEO_HEIGHT,
    CV_VDP_TEXT_LEFT = 6,
    CV_VDP_TEXT_CELL_WIDTH = 6,
    CV_VDP_TEXT_END = CV_VDP_TEXT_LEFT + 40 * CV_VDP_TEXT_CELL_WIDTH
};

static uint16_t cv_vdp_wrap_address(uint16_t address) {
    return (uint16_t)(address & UINT16_C(0x3FFF));
}

/* Model-derived rule (TI manual: a register write destroys the CPU address; MAME and
   openMSX agree on the value): the second control byte supplies address bits 13-8 and
   the stored first byte supplies bits 7-0. There is no read-ahead. */
static uint16_t cv_vdp_register_write_address(uint8_t second_byte, uint8_t first_byte) {
    return cv_vdp_wrap_address(
        (uint16_t)((((uint16_t)second_byte & UINT16_C(0x3F)) << 8) | first_byte));
}

static uint16_t cv_vdp_increment_address(uint16_t address) {
    return (uint16_t)((address + 1u) & UINT16_C(0x3FFF));
}

#if defined(COLECO_ENABLE_TEST_SEAMS)
#define CV_VDP_COUNT(vdp, counter, amount) ((vdp)->work.counter += (uint64_t)(amount))

uint64_t cv_vdp_work_total(const cv_vdp_work *work) {
    return work->sat_scans + work->sprite_pattern_bytes + work->occupancy_tests +
           work->background_samples + work->composite_slots;
}
#else
#define CV_VDP_COUNT(vdp, counter, amount) ((void)0)
#endif

static uint8_t cv_vdp_backdrop(const cv_vdp_state *vdp) {
    uint8_t color = (uint8_t)(vdp->registers[7] & UINT8_C(0x0F));
    return color == 0 ? UINT8_C(1) : color;
}

static cv_vdp_mode cv_vdp_decode_mode(const uint8_t registers[8]) {
    const bool r0_b1 = (registers[0] & UINT8_C(0x02)) != 0;
    const bool r1_b3 = (registers[1] & UINT8_C(0x08)) != 0;
    const bool r1_b4 = (registers[1] & UINT8_C(0x10)) != 0;
    if (!r1_b4 && !r1_b3 && !r0_b1) return CV_VDP_MODE_GRAPHICS_I;
    if (!r1_b4 && !r1_b3 &&  r0_b1) return CV_VDP_MODE_GRAPHICS_II;
    if (!r1_b4 &&  r1_b3 && !r0_b1) return CV_VDP_MODE_MULTICOLOR;
    if ( r1_b4 && !r1_b3 && !r0_b1) return CV_VDP_MODE_TEXT;
    return CV_VDP_MODE_ILLEGAL;
}

/* Graphics I, Graphics II, Text and Multicolor are the supported display modes.
   Mixed mode bits and external video are refused; the predicate is evaluated before the
   display-blank return so an unsupported configuration is refused even with
   display blank, while a supported display-off field publishes the backdrop.
   R1 bit 7 is the 4/16K VRAM selector, not a refusal: the stock BIOS sets it
   to 1 for the ColecoVision's 16 KiB VRAM, and the core always models 16 KiB.
   A 4 KiB guest that relies on 12-bit address wrap is not qualified. */
static bool cv_vdp_config_supported(const cv_vdp_state *vdp) {
    return vdp->mode_latched != CV_VDP_MODE_ILLEGAL &&
           (vdp->registers[0] & UINT8_C(0x01)) == 0;
}

/* Record only the first unsupported cause in a field. An illegal mode takes
   precedence over external video; any supported mode with R0 bit 0 set reports
   ExternalVideo. */
static void cv_vdp_note_refusal(cv_vdp_state *vdp, cv_vdp_mode mode) {
    if (vdp->field_refused) return;
    vdp->field_refused = true;
    vdp->field_refused_mode = mode;
    switch (mode) {
        case CV_VDP_MODE_ILLEGAL:
            vdp->field_refused_reason = CV_VIDEO_REFUSAL_ILLEGAL_MODE;
            break;
        case CV_VDP_MODE_GRAPHICS_I:
        case CV_VDP_MODE_GRAPHICS_II:
        case CV_VDP_MODE_TEXT:
        case CV_VDP_MODE_MULTICOLOR:
        default:
            vdp->field_refused_reason = CV_VIDEO_REFUSAL_EXTERNAL_VIDEO;
            break;
    }
}

/* Stored Y is the sprite top minus one. Y $00-$DF is a normal screen
   coordinate; Y $E0-$FF is a negative top bleed-in ($FF -> line 0,
   $F8 -> line -6). Only $D0 terminates the table; $C0-$DF are ordinary
   below-screen values. The earlier 0x80 mask wrongly hid every sprite in
   the lower half (Y $80-$DF), which real cartridges use. */
static int cv_vdp_sprite_top(uint8_t y) {
    const int signed_y = (y & UINT8_C(0xE0)) == UINT8_C(0xE0)
                             ? (int)y - 256
                             : (int)y;
    return signed_y + 1;
}

/* Draw one sprite line into the per-line color and occupancy buffers. */
static void cv_vdp_draw_sprite_line(cv_vdp_state *vdp, int line, int top,
                                    uint8_t x_byte, uint8_t name,
                                    uint8_t color_byte) {
    const int is_16 = (vdp->registers[1] & UINT8_C(0x02)) != 0;
    const int mag = (vdp->registers[1] & UINT8_C(0x01)) != 0 ? 2 : 1;
    const int row = (line - top) / mag;
    const int x0 = (int)x_byte - ((color_byte & UINT8_C(0x80)) != 0 ? 32 : 0);
    const uint8_t color = (uint8_t)(color_byte & UINT8_C(0x0F));
    const uint16_t base = (uint16_t)(
        ((uint16_t)(vdp->registers[6] & UINT8_C(0x07)) << 11) & UINT16_C(0x3FFF));
    const uint16_t pattern = (uint16_t)(
        (is_16 ? (uint16_t)(name & UINT8_C(0xFC)) : (uint16_t)name) * 8u);
    uint8_t bytes[2];
    int count = 0;
    int side;

    bytes[count++] = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(base + pattern + (uint16_t)row))];
    if (is_16) {
        bytes[count++] = vdp->vram[cv_vdp_wrap_address(
            (uint16_t)(base + pattern + 16u + (uint16_t)row))];
    }
    CV_VDP_COUNT(vdp, sprite_pattern_bytes, count);

    for (side = 0; side < count; ++side) {
        int bit;
        for (bit = 0; bit < 8; ++bit) {
            int mx;
            if ((bytes[side] & (uint8_t)(UINT8_C(0x80) >> bit)) == 0) continue;
            for (mx = 0; mx < mag; ++mx) {
                const int x = x0 + (side * 8 + bit) * mag + mx;
                size_t index;
                if (x < 0 || x >= CV_VIDEO_WIDTH) continue;
                index = (size_t)x + CV_VDP_SPRITE_LEFT_MARGIN;
                CV_VDP_COUNT(vdp, occupancy_tests, 1);
                if (vdp->sprite_occ[index] != 0) vdp->status |= CV_VDP_STATUS_C;
                vdp->sprite_occ[index] = 1;
                if (color != 0 && vdp->sprite_color[index] == 0) {
                    vdp->sprite_color[index] = color;
                }
            }
        }
    }
}

/* Latch the mode and structural sprite prepass once per active line. */
static void cv_vdp_begin_line(cv_machine *machine, uint16_t line) {
    cv_vdp_state *vdp = &machine->vdp;
    bool naive_scan = false;

#if defined(COLECO_ENABLE_TEST_SEAMS)
    naive_scan = machine->test_naive_sprite_scan;
#endif

    vdp->mode_latched = cv_vdp_decode_mode(vdp->registers);
    vdp->mode_latched_line = line;
    memset(vdp->sprite_color, 0, sizeof(vdp->sprite_color));
    memset(vdp->sprite_occ, 0, sizeof(vdp->sprite_occ));
    vdp->sprite_line_valid = false;
    vdp->sprite_line_number = 0;
    vdp->sprites_drawn_this_line = 0;

    if (!cv_vdp_config_supported(vdp)) {
        vdp->field_supported = false;
        cv_vdp_note_refusal(vdp, vdp->mode_latched);
        return;
    }

    if ((vdp->registers[1] & UINT8_C(0x40)) == 0) return;
    /* Text has no sprites: no prepass, and no new 5S or C. */
    if (vdp->mode_latched == CV_VDP_MODE_TEXT) return;

    vdp->sprite_line_valid = true;
    vdp->sprite_line_number = line;

    if (!naive_scan) {
        const uint16_t sat_base = (uint16_t)(
            ((uint16_t)(vdp->registers[5] & UINT8_C(0x7F)) << 7) & UINT16_C(0x3FFF));
        const int height = (vdp->registers[1] & UINT8_C(0x02)) != 0 ? 16 : 8;
        const int mag = (vdp->registers[1] & UINT8_C(0x01)) != 0 ? 2 : 1;
        unsigned int entry;
        /* FS tracking (model-derived: the TI manual documents FS only while 5S is set;
           MAME and the F18A description agree it otherwise holds the last visited
           sprite entry). No new state field: FS lives in the serialized status byte. */
        unsigned int last_visited = 31u;
        bool scan_stopped = false;
        for (entry = 0; entry < 32; ++entry) {
            const uint16_t sat_address = cv_vdp_wrap_address(
                (uint16_t)(sat_base + (uint16_t)entry * 4u));
            const uint8_t y = vdp->vram[sat_address];
            if (!scan_stopped) last_visited = entry;
            CV_VDP_COUNT(vdp, sat_scans, 1);
            if (y == UINT8_C(0xD0)) {
                scan_stopped = true;
                break;
            }
            {
                const int top = cv_vdp_sprite_top(y);
                if ((int)line >= top && (int)line < top + height * mag) {
                    if (vdp->sprites_drawn_this_line < 4) {
                        cv_vdp_draw_sprite_line(
                            vdp, (int)line, top,
                            vdp->vram[cv_vdp_wrap_address((uint16_t)(sat_address + 1u))],
                            vdp->vram[cv_vdp_wrap_address((uint16_t)(sat_address + 2u))],
                            vdp->vram[cv_vdp_wrap_address((uint16_t)(sat_address + 3u))]);
                        ++vdp->sprites_drawn_this_line;
                    } else {
                        scan_stopped = true;
                        if ((vdp->status & CV_VDP_STATUS_5S) == 0 &&
                            (vdp->status & CV_VDP_STATUS_F) == 0) {
                            vdp->status = (uint8_t)((vdp->status & ~CV_VDP_STATUS_FS) |
                                                    (entry & CV_VDP_STATUS_FS));
                            vdp->status |= CV_VDP_STATUS_5S;
                        }
                    }
                }
            }
        }
        if ((vdp->status & CV_VDP_STATUS_5S) == 0) {
            vdp->status = (uint8_t)((vdp->status & ~CV_VDP_STATUS_FS) |
                                    (last_visited & CV_VDP_STATUS_FS));
        }
    }
}

static uint8_t cv_vdp_sample_graphics_i(const cv_vdp_state *vdp,
                                       uint16_t x, uint16_t y) {
    const uint16_t name_base = (uint16_t)(((uint16_t)(vdp->registers[2] & UINT8_C(0x0F)) << 10) &
                                          UINT16_C(0x3FFF));
    const uint16_t pattern_base = (uint16_t)(((uint16_t)(vdp->registers[4] & UINT8_C(0x07)) << 11) &
                                             UINT16_C(0x3FFF));
    const uint16_t color_base = (uint16_t)(((uint16_t)vdp->registers[3] << 6) &
                                           UINT16_C(0x3FFF));
    const uint16_t name_offset = (uint16_t)((y >> 3) * 32u + (x >> 3));
    const uint8_t pattern = vdp->vram[cv_vdp_wrap_address((uint16_t)(name_base + name_offset))];
    const uint16_t pattern_address = cv_vdp_wrap_address(
        (uint16_t)(pattern_base + (uint16_t)pattern * 8u + (y & 7u)));
    const uint16_t color_address = cv_vdp_wrap_address(
        (uint16_t)(color_base + (pattern >> 3)));
    const uint8_t pattern_row = vdp->vram[pattern_address];
    const uint8_t color_byte = vdp->vram[color_address];
    const uint8_t bit = (uint8_t)(UINT8_C(0x80) >> (x & 7u));
    uint8_t color = (pattern_row & bit) != 0
                        ? (uint8_t)(color_byte >> 4)
                        : (uint8_t)(color_byte & UINT8_C(0x0F));

    if (color == 0) color = cv_vdp_backdrop(vdp);
    return color;
}

/* Graphics II: the screen third selects the block, R4 bit 2 and R3 bit 7 select
   the pattern and color bases, and R4 bits 1:0 / R3 bits 6:0 mask the character
   code. Each color byte colors one row: high nibble for set bits, low nibble for
   clear bits, and color zero resolves through the R7 backdrop. */
static uint8_t cv_vdp_sample_graphics_ii(const cv_vdp_state *vdp,
                                        uint16_t x, uint16_t y) {
    const uint16_t name_base = (uint16_t)(
        ((uint16_t)(vdp->registers[2] & UINT8_C(0x0F)) << 10) & UINT16_C(0x3FFF));
    const uint16_t pattern_base = (vdp->registers[4] & UINT8_C(0x04)) != 0
                                      ? UINT16_C(0x2000) : UINT16_C(0x0000);
    const uint16_t color_base = (vdp->registers[3] & UINT8_C(0x80)) != 0
                                    ? UINT16_C(0x2000) : UINT16_C(0x0000);
    const uint16_t name_index = (uint16_t)(
        (((y >> 3) * 32u) + (x >> 3)) % 768u);
    const uint8_t name = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(name_base + name_index))];
    const uint16_t charcode = (uint16_t)(((y >> 6) << 8) | name);
    const uint16_t pattern_char = (uint16_t)(
        charcode & (((uint16_t)(vdp->registers[4] & UINT8_C(0x03)) << 8) |
                    UINT16_C(0x00FF)));
    const uint16_t color_char = (uint16_t)(
        charcode & (((uint16_t)(vdp->registers[3] & UINT8_C(0x7F)) << 3) |
                    UINT16_C(0x0007)));
    const uint16_t pattern_address = cv_vdp_wrap_address((uint16_t)(
        pattern_base + (uint16_t)(pattern_char * 8u) + (y & 7u)));
    const uint16_t color_address = cv_vdp_wrap_address((uint16_t)(
        color_base + (uint16_t)(color_char * 8u) + (y & 7u)));
    const uint8_t pattern_row = vdp->vram[pattern_address];
    const uint8_t color_byte = vdp->vram[color_address];
    const uint8_t bit = (uint8_t)(UINT8_C(0x80) >> (x & 7u));
    uint8_t color = (pattern_row & bit) != 0
                        ? (uint8_t)(color_byte >> 4)
                        : (uint8_t)(color_byte & UINT8_C(0x0F));

    if (color == 0) color = cv_vdp_backdrop(vdp);
    return color;
}

/* Text: 40 cells of 6x8 between a 6 pixel left and a 10 pixel right border.
   Pattern bits 7..2 are the six pixels; R7 high colors set bits and R7 low
   colors clear bits. The caller passes only x inside the cell area. */
static uint8_t cv_vdp_sample_text(const cv_vdp_state *vdp,
                                  uint16_t x, uint16_t y) {
    const uint16_t name_base = (uint16_t)(
        ((uint16_t)(vdp->registers[2] & UINT8_C(0x0F)) << 10) & UINT16_C(0x3FFF));
    const uint16_t pattern_base = (uint16_t)(
        ((uint16_t)(vdp->registers[4] & UINT8_C(0x07)) << 11) & UINT16_C(0x3FFF));
    const uint16_t cell_x = (uint16_t)(x - CV_VDP_TEXT_LEFT);
    const uint16_t name_offset = (uint16_t)(
        (y >> 3) * 40u + cell_x / CV_VDP_TEXT_CELL_WIDTH);
    const uint8_t name = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(name_base + name_offset))];
    const uint8_t pattern_row = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(pattern_base + (uint16_t)name * 8u + (y & 7u)))];
    const uint8_t bit = (uint8_t)(UINT8_C(0x80) >> (cell_x % CV_VDP_TEXT_CELL_WIDTH));
    uint8_t color = (pattern_row & bit) != 0
                        ? (uint8_t)(vdp->registers[7] >> 4)
                        : (uint8_t)(vdp->registers[7] & UINT8_C(0x0F));

    if (color == 0) color = cv_vdp_backdrop(vdp);
    return color;
}

/* Multicolor: 4x4 blocks. Each name selects a pattern whose byte (y / 4) % 8
   colors two blocks, the high nibble on the left. R3 is not used. */
static uint8_t cv_vdp_sample_multicolor(const cv_vdp_state *vdp,
                                        uint16_t x, uint16_t y) {
    const uint16_t name_base = (uint16_t)(
        ((uint16_t)(vdp->registers[2] & UINT8_C(0x0F)) << 10) & UINT16_C(0x3FFF));
    const uint16_t pattern_base = (uint16_t)(
        ((uint16_t)(vdp->registers[4] & UINT8_C(0x07)) << 11) & UINT16_C(0x3FFF));
    const uint8_t name = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(name_base + (y >> 3) * 32u + (x >> 3)))];
    const uint8_t color_byte = vdp->vram[cv_vdp_wrap_address(
        (uint16_t)(pattern_base + (uint16_t)name * 8u + ((y >> 2) & 7u)))];
    uint8_t color = (x & 4u) != 0
                        ? (uint8_t)(color_byte & UINT8_C(0x0F))
                        : (uint8_t)(color_byte >> 4);

    if (color == 0) color = cv_vdp_backdrop(vdp);
    return color;
}

static void cv_vdp_sample_pixel(cv_machine *machine) {
    cv_vdp_state *vdp = &machine->vdp;
    const uint16_t x = vdp->raster_dot;
    const uint16_t y = vdp->raster_line;
    const bool display_enabled = (vdp->registers[1] & UINT8_C(0x40)) != 0;
    uint8_t color = cv_vdp_backdrop(vdp);

    if (y >= CV_VDP_ACTIVE_LINES || x >= CV_VDP_ACTIVE_DOTS) return;

    if (x == 0 && vdp->mode_latched_line != y) {
        cv_vdp_begin_line(machine, y);
    }

    /* External video (R0 bit 0) is a configuration refusal, not a per-line mode
       property. Evaluate it for every active pixel so a mid-line write after the
       line latch cannot publish a field the documented policy must refuse. The
       R1 bit 7 4/16K selector is accepted; the core models 16 KiB VRAM. */
    if ((vdp->registers[0] & UINT8_C(0x01)) != 0) {
        vdp->field_supported = false;
        cv_vdp_note_refusal(vdp, vdp->mode_latched);
    }

#if defined(COLECO_ENABLE_TEST_SEAMS)
    if (machine->test_naive_sprite_scan && display_enabled) {
        const uint16_t sat_base = (uint16_t)(
            ((uint16_t)(vdp->registers[5] & UINT8_C(0x7F)) << 7) & UINT16_C(0x3FFF));
        unsigned int entry;
        for (entry = 0; entry < 32; ++entry) {
            const uint16_t sat_address = cv_vdp_wrap_address(
                (uint16_t)(sat_base + (uint16_t)entry * 4u));
            CV_VDP_COUNT(vdp, sat_scans, 1);
            if (vdp->vram[sat_address] == UINT8_C(0xD0)) break;
        }
    }
#endif

    if (display_enabled) {
        CV_VDP_COUNT(vdp, composite_slots, 1);
        if (vdp->mode_latched == CV_VDP_MODE_GRAPHICS_I) {
            CV_VDP_COUNT(vdp, background_samples, 1);
            color = cv_vdp_sample_graphics_i(vdp, x, y);
        } else if (vdp->mode_latched == CV_VDP_MODE_GRAPHICS_II) {
            CV_VDP_COUNT(vdp, background_samples, 1);
            color = cv_vdp_sample_graphics_ii(vdp, x, y);
        } else if (vdp->mode_latched == CV_VDP_MODE_MULTICOLOR) {
            CV_VDP_COUNT(vdp, background_samples, 1);
            color = cv_vdp_sample_multicolor(vdp, x, y);
        } else if (vdp->mode_latched == CV_VDP_MODE_TEXT &&
                   x >= CV_VDP_TEXT_LEFT && x < CV_VDP_TEXT_END) {
            CV_VDP_COUNT(vdp, background_samples, 1);
            color = cv_vdp_sample_text(vdp, x, y);
        }
    }

    if (vdp->sprite_line_valid && vdp->sprite_line_number == y) {
        const uint8_t sprite = vdp->sprite_color[(size_t)x + CV_VDP_SPRITE_LEFT_MARGIN];
        if (sprite != 0) color = sprite;
    }

    vdp->frames[vdp->draw_index][(size_t)y * CV_VIDEO_ROW_BYTES + x] = color;
}

static void cv_vdp_complete_field(cv_machine *machine, uint64_t completed_tick) {
    cv_vdp_state *vdp = &machine->vdp;
    ++vdp->completed_frame_number;
    vdp->has_completed_field = true;
    vdp->completed_supported = vdp->field_supported;
    vdp->completed_mode = vdp->field_refused ? vdp->field_refused_mode : vdp->mode_latched;
    vdp->completed_refusal = vdp->field_refused
                                 ? vdp->field_refused_reason
                                 : CV_VIDEO_REFUSAL_NONE;
    vdp->completed_at_tick = completed_tick;
    if (vdp->field_supported) {
        vdp->completed_index = vdp->draw_index;
        vdp->draw_index = (uint8_t)(vdp->draw_index ^ UINT8_C(1));
    }
    vdp->field_refused = false;
    vdp->field_supported = true;
}

void cv_vdp_reset(cv_machine *machine, bool clear_vram) {
    cv_vdp_state *vdp;
    if (machine == NULL) return;
    vdp = &machine->vdp;
    if (clear_vram) memset(vdp->vram, 0, sizeof(vdp->vram));
    memset(vdp->registers, 0, sizeof(vdp->registers));
    memset(vdp->frames, 0, sizeof(vdp->frames));
    vdp->control_latch = 0;
    vdp->read_buffer = 0;
    vdp->status = 0;
    vdp->control_pending = false;
    vdp->address = 0;
    vdp->raster_line = 0;
    vdp->raster_dot = 0;
    vdp->pixel_subphase = 0;
    vdp->draw_index = 0;
    vdp->completed_index = 1;
    vdp->field_supported = true;
    vdp->has_completed_field = false;
    vdp->completed_supported = false;
    vdp->completed_frame_number = 0;
    vdp->completed_at_tick = 0;
    vdp->mode_latched = CV_VDP_MODE_GRAPHICS_I;
    vdp->mode_latched_line = UINT16_MAX;
    memset(vdp->sprite_color, 0, sizeof(vdp->sprite_color));
    memset(vdp->sprite_occ, 0, sizeof(vdp->sprite_occ));
    vdp->sprite_line_valid = false;
    vdp->sprite_line_number = 0;
    vdp->sprites_drawn_this_line = 0;
    vdp->completed_mode = CV_VDP_MODE_GRAPHICS_I;
    vdp->completed_refusal = CV_VIDEO_REFUSAL_NONE;
    vdp->field_refused = false;
    vdp->field_refused_mode = CV_VDP_MODE_GRAPHICS_I;
    vdp->field_refused_reason = CV_VIDEO_REFUSAL_NONE;
#if defined(COLECO_ENABLE_TEST_SEAMS)
    memset(&vdp->work, 0, sizeof(vdp->work));
#endif
}

bool cv_vdp_nmi_pending(const cv_machine *machine) {
    return machine != NULL && (machine->vdp.status & UINT8_C(0x80)) != 0 &&
           (machine->vdp.registers[1] & UINT8_C(0x20)) != 0;
}

uint8_t cv_vdp_read_port(cv_machine *machine, uint16_t port) {
    cv_vdp_state *vdp;
    const uint8_t low = (uint8_t)port;
    if (machine == NULL || (low & UINT8_C(0xE0)) != UINT8_C(0xA0)) return UINT8_C(0xFF);
    vdp = &machine->vdp;
    if ((low & UINT8_C(0x01)) != 0) {
        const uint8_t status = vdp->status;
        vdp->status &= (uint8_t)CV_VDP_STATUS_FS;
        vdp->control_pending = false;
        return status;
    }
    {
        const uint8_t value = vdp->read_buffer;
        vdp->read_buffer = vdp->vram[cv_vdp_wrap_address(vdp->address)];
        vdp->address = cv_vdp_increment_address(vdp->address);
        vdp->control_pending = false;
        return value;
    }
}

void cv_vdp_write_port(cv_machine *machine, uint16_t port, uint8_t value) {
    cv_vdp_state *vdp;
    const uint8_t low = (uint8_t)port;
    if (machine == NULL || (low & UINT8_C(0xE0)) != UINT8_C(0xA0)) return;
    vdp = &machine->vdp;
    if ((low & UINT8_C(0x01)) == 0) {
        vdp->vram[cv_vdp_wrap_address(vdp->address)] = value;
        vdp->address = cv_vdp_increment_address(vdp->address);
        vdp->read_buffer = value;
        vdp->control_pending = false;
        return;
    }
    if (!vdp->control_pending) {
        vdp->control_latch = value;
        vdp->control_pending = true;
        vdp->address = (uint16_t)((vdp->address & UINT16_C(0x3F00)) | value);
        return;
    }

    vdp->control_pending = false;
    if ((value & UINT8_C(0x80)) != 0) {
        vdp->registers[value & UINT8_C(0x07)] = vdp->control_latch;
        vdp->address = cv_vdp_register_write_address(value, vdp->control_latch);
        return;
    }

    vdp->address = (uint16_t)((((uint16_t)value & UINT16_C(0x3F)) << 8) |
                              vdp->control_latch);
    vdp->address = cv_vdp_wrap_address(vdp->address);
    if ((value & UINT8_C(0x40)) == 0) {
        vdp->read_buffer = vdp->vram[vdp->address];
        vdp->address = cv_vdp_increment_address(vdp->address);
    }
}

void cv_vdp_advance_tick(cv_machine *machine, uint64_t completed_tick) {
    cv_vdp_state *vdp;
    unsigned int master_tick;
    if (machine == NULL) return;
    vdp = &machine->vdp;
    for (master_tick = 0; master_tick < CV_VDP_MASTER_TICKS_PER_CPU_TICK; ++master_tick) {
        ++vdp->pixel_subphase;
        if (vdp->pixel_subphase < CV_VDP_MASTER_TICKS_PER_PIXEL) continue;
        vdp->pixel_subphase = 0;
        cv_vdp_sample_pixel(machine);
        ++vdp->raster_dot;
        if (vdp->raster_dot != CV_VDP_DOTS_PER_LINE) continue;
        vdp->raster_dot = 0;
        ++vdp->raster_line;
        if (vdp->raster_line == CV_VDP_ACTIVE_END_LINE) {
            vdp->status |= UINT8_C(0x80);
        }
        if (vdp->raster_line == CV_VDP_LINES_PER_FIELD) {
            vdp->raster_line = 0;
            cv_vdp_complete_field(machine, completed_tick);
        }
    }
}

static bool cv_video_output_regions_overlap(const uint8_t *pixels,
                                            const cv_video_frame_info *info) {
    const uintptr_t pixel_begin = (uintptr_t)(const void *)pixels;
    const uintptr_t info_begin = (uintptr_t)(const void *)info;
    const uintptr_t pixel_size = (uintptr_t)CV_VIDEO_PIXEL_BYTES;
    const uintptr_t info_size = (uintptr_t)sizeof(*info);
    uintptr_t pixel_end;
    uintptr_t info_end;

    if (pixel_begin > UINTPTR_MAX - pixel_size || info_begin > UINTPTR_MAX - info_size) {
        return true;
    }
    pixel_end = pixel_begin + pixel_size;
    info_end = info_begin + info_size;
    return pixel_begin < info_end && info_begin < pixel_end;
}

cv_status cv_machine_copy_video_frame(const cv_machine *machine, uint8_t *pixels,
                                      size_t capacity, cv_video_frame_info *out_info) {
    const cv_vdp_state *vdp;

    if (machine == NULL || pixels == NULL || out_info == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (cv_video_output_regions_overlap(pixels, out_info)) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (capacity < CV_VIDEO_PIXEL_BYTES) {
        return CV_STATUS_BUFFER_TOO_SMALL;
    }
    vdp = &machine->vdp;
    if (!vdp->has_completed_field) return CV_STATUS_VIDEO_NOT_READY;
    if (!vdp->completed_supported) return CV_STATUS_VIDEO_UNSUPPORTED;

    memset(out_info, 0, sizeof(*out_info));
    out_info->width = CV_VIDEO_WIDTH;
    out_info->height = CV_VIDEO_HEIGHT;
    out_info->row_bytes = CV_VIDEO_ROW_BYTES;
    out_info->pixel_bytes = CV_VIDEO_PIXEL_BYTES;
    out_info->format = CV_VIDEO_FORMAT_PALETTE_INDEX8;
    out_info->frame_number = vdp->completed_frame_number;
    out_info->completed_at_tick = vdp->completed_at_tick;
    memcpy(pixels, vdp->frames[vdp->completed_index], CV_VIDEO_PIXEL_BYTES);
    return CV_STATUS_OK;
}

/* Nominal RGB888, entry 0 first, computed from the data manual Y, R-Y and B-Y
   values. tests/test_bios.c repeats the derivation and compares every byte. */
static const uint8_t cv_vdp_palette_rgb888[CV_PALETTE_RGB888_BYTES] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x21, 0xC8, 0x42, 0x5E, 0xDC, 0x78,
    0x54, 0x55, 0xED, 0x7D, 0x76, 0xFC, 0xD4, 0x52, 0x4D, 0x42, 0xEC, 0xF5,
    0xFC, 0x55, 0x54, 0xFF, 0x79, 0x78, 0xD4, 0xC1, 0x54, 0xE6, 0xCE, 0x80,
    0x21, 0xB0, 0x3B, 0xC9, 0x5B, 0xBA, 0xCC, 0xCC, 0xCC, 0xFF, 0xFF, 0xFF
};

cv_status cv_get_palette_rgb888(cv_profile_id profile, uint8_t *rgb, size_t capacity) {
    if (rgb == NULL) {
        return CV_STATUS_INVALID_ARGUMENT;
    }
    if (profile != CV_PROFILE_BASE_NTSC) {
        return CV_STATUS_UNSUPPORTED_PROFILE;
    }
    if (capacity < (size_t)CV_PALETTE_RGB888_BYTES) {
        return CV_STATUS_BUFFER_TOO_SMALL;
    }
    memcpy(rgb, cv_vdp_palette_rgb888, sizeof(cv_vdp_palette_rgb888));
    return CV_STATUS_OK;
}

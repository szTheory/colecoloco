#!/usr/bin/env python3
"""Independent video-mode, status and work-count reference model for ColecoLoco.

The model is derived from the TI TMS9918A/TMS9928A/TMS9929A Video Display
Processors Data Manual (November 1982). It does not import or execute the C
renderer, and it does not use emulator captures as an oracle.

Four manifest kinds share this oracle. The Graphics I manifest freezes literal
pixels, rows and status facts, plus the Text and Multicolor scenes with pixels
copied by hand from the TI-derived vectors. The Graphics II manifest freezes literal Graphics
II pixels, refusal facts and display-off precedence. The sprite manifest freezes
independent sprite frames and placements over Graphics I. The sprite-stress
manifest freezes the named renderer work counters for a documented recipe; its
counts are derived from the counter rules and the recipe alone, never from the C
renderer.

Usage:
    python3 tools/vdp_oracle.py --emit tests/fixtures/vdp-oracle-v1.json
    python3 tools/vdp_oracle.py --emit tests/fixtures/sprite-oracle-v1.json --kind sprite-oracle
    python3 tools/vdp_oracle.py --emit tests/fixtures/sprite-stress-v1.json --kind sprite-stress-work
    python3 tools/vdp_oracle.py --emit tests/fixtures/graphics-ii-oracle-v1.json --kind graphics-ii-oracle
    python3 tools/vdp_oracle.py --check tests/fixtures/vdp-oracle-v1.json
    python3 tools/vdp_oracle.py --check tests/fixtures/sprite-oracle-v1.json
    python3 tools/vdp_oracle.py --check tests/fixtures/sprite-stress-v1.json
    python3 tools/vdp_oracle.py --check tests/fixtures/graphics-ii-oracle-v1.json
"""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import sys

SCHEMA = 1
GRAPHICS_I_KIND = "graphics-i-oracle"
GRAPHICS_II_KIND = "graphics-ii-oracle"
SPRITE_STRESS_KIND = "sprite-stress-work"
SPRITE_ORACLE_KIND = "sprite-oracle"
VRAM_SIZE = 16384
WIDTH = 256
HEIGHT = 192
ROW_BYTES = WIDTH
PIXEL_BYTES = WIDTH * HEIGHT
ADDRESS_MASK = 0x3FFF
NAME_BASE_MASK = 0x0F
PATTERN_BASE_MASK = 0x07
COLOR_BASE_MASK = 0xFF
SAT_BASE_MASK = 0x7F

ACTIVE_LINES = HEIGHT
ACTIVE_DOTS = WIDTH
SAT_ENTRIES = 32
SAT_TERMINATOR = 0xD0
NAIVE_MARGIN = 15
SPRITE_DRAW_LIMIT = 4
SPRITE_SMALL = 8
SPRITE_LARGE = 16
SPRITE_EARLY_CLOCK = 32
TEXT_COLUMNS = 40
TEXT_CELL_WIDTH = 6
TEXT_LEFT_BORDER = 6
TEXT_ACTIVE_DOTS = TEXT_COLUMNS * TEXT_CELL_WIDTH

F_SET_TICK = 43776
FIELD_PUBLISH_TICK = 59736


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def wrap(address: int) -> int:
    return address & ADDRESS_MASK


def backdrop(registers: dict[int, int]) -> int:
    color = registers.get(7, 0) & 0x0F
    return 1 if color == 0 else color


def graphics_i_pixel(registers: dict[int, int], vram: list[int], x: int, y: int) -> int:
    name_base = ((registers.get(2, 0) & NAME_BASE_MASK) << 10) & ADDRESS_MASK
    pattern_base = ((registers.get(4, 0) & PATTERN_BASE_MASK) << 11) & ADDRESS_MASK
    color_base = (registers.get(3, 0) << 6) & ADDRESS_MASK
    name_offset = (y >> 3) * 32 + (x >> 3)
    pattern = vram[wrap(name_base + name_offset)]
    pattern_address = wrap(pattern_base + pattern * 8 + (y & 7))
    color_address = wrap(color_base + (pattern >> 3))
    pattern_row = vram[pattern_address]
    color_byte = vram[color_address]
    bit = 0x80 >> (x & 7)
    color = (color_byte >> 4) if (pattern_row & bit) else (color_byte & 0x0F)
    if color == 0:
        color = backdrop(registers)
    return color


def render(registers: dict[int, int], vram: list[int]) -> list[list[int]]:
    return [
        [graphics_i_pixel(registers, vram, x, y) for x in range(WIDTH)]
        for y in range(HEIGHT)
    ]


def graphics_ii_pixel(registers: dict[int, int], vram: list[int], x: int,
                      y: int) -> int:
    """Documented Graphics II pixel: screen third, table selectors and masks."""
    name_base = ((registers.get(2, 0) & NAME_BASE_MASK) << 10) & ADDRESS_MASK
    pattern_base = 0x2000 if registers.get(4, 0) & 0x04 else 0x0000
    color_base = 0x2000 if registers.get(3, 0) & 0x80 else 0x0000
    name_index = (((y >> 3) * 32) + (x >> 3)) % 768
    name = vram[wrap(name_base + name_index)]
    charcode = ((y >> 6) << 8) | name
    pattern_char = charcode & (((registers.get(4, 0) & 0x03) << 8) | 0xFF)
    color_char = charcode & (((registers.get(3, 0) & 0x7F) << 3) | 0x07)
    pattern_row = vram[wrap(pattern_base + pattern_char * 8 + (y & 7))]
    color_byte = vram[wrap(color_base + color_char * 8 + (y & 7))]
    bit = 0x80 >> (x & 7)
    color = (color_byte >> 4) if (pattern_row & bit) else (color_byte & 0x0F)
    if color == 0:
        color = backdrop(registers)
    return color


def render_graphics_ii(registers: dict[int, int],
                       vram: list[int]) -> list[list[int]]:
    return [
        [graphics_ii_pixel(registers, vram, x, y) for x in range(WIDTH)]
        for y in range(HEIGHT)
    ]


def text_pixel(registers: dict[int, int], vram: list[int], x: int, y: int) -> int:
    """Documented Text pixel: 40 cells of 6 pixels between 6 and 10 pixel borders.

    Pattern bits 7..2 are the six pixels. R7 high colors a set bit, R7 low colors
    a clear bit and both borders.
    """
    if not TEXT_LEFT_BORDER <= x < TEXT_LEFT_BORDER + TEXT_ACTIVE_DOTS:
        return backdrop(registers)
    column, bit_index = divmod(x - TEXT_LEFT_BORDER, TEXT_CELL_WIDTH)
    name_base = (registers.get(2, 0) & NAME_BASE_MASK) << 10
    pattern_base = (registers.get(4, 0) & PATTERN_BASE_MASK) << 11
    name = vram[wrap(name_base + (y // 8) * TEXT_COLUMNS + column)]
    pattern_row = vram[wrap(pattern_base + name * 8 + y % 8)]
    register_7 = registers.get(7, 0)
    color = (register_7 >> 4) if pattern_row & (0x80 >> bit_index) else (register_7 & 0x0F)
    return color if color != 0 else backdrop(registers)


def render_text(registers: dict[int, int], vram: list[int]) -> list[list[int]]:
    """A Text frame. Sprites are not available in Text, so nothing composites."""
    return [
        [text_pixel(registers, vram, x, y) for x in range(WIDTH)]
        for y in range(HEIGHT)
    ]


def multicolor_pixel(registers: dict[int, int], vram: list[int], x: int,
                     y: int) -> int:
    """Documented Multicolor pixel: 4x4 blocks, high nibble on the left."""
    name_base = (registers.get(2, 0) & NAME_BASE_MASK) << 10
    pattern_base = (registers.get(4, 0) & PATTERN_BASE_MASK) << 11
    name = vram[wrap(name_base + (y // 8) * 32 + x // 8)]
    color_byte = vram[wrap(pattern_base + name * 8 + (y // 4) % 8)]
    color = (color_byte >> 4) if x % 8 < 4 else (color_byte & 0x0F)
    return color if color != 0 else backdrop(registers)


def render_multicolor(registers: dict[int, int],
                      vram: list[int]) -> list[list[int]]:
    """A Multicolor frame with the sprite layer composited over it."""
    return render_sprites_over(registers, vram, multicolor_pixel)


def mode_name(registers: dict[int, int]) -> str:
    """Mode identity comes only from R0 bit 1, R1 bit 3 and R1 bit 4."""
    r0_b1 = (registers.get(0, 0) & 0x02) != 0
    r1_b3 = (registers.get(1, 0) & 0x08) != 0
    r1_b4 = (registers.get(1, 0) & 0x10) != 0
    if not r1_b4 and not r1_b3 and not r0_b1:
        return "graphics_i"
    if not r1_b4 and not r1_b3 and r0_b1:
        return "graphics_ii"
    if not r1_b4 and r1_b3 and not r0_b1:
        return "multicolor"
    if r1_b4 and not r1_b3 and not r0_b1:
        return "text"
    return "illegal"


def config_supported(registers: dict[int, int]) -> bool:
    """Every documented mode is supported while external video is off.
    R1 bit 7 is the 4/16K VRAM selector and is accepted; the model uses 16 KiB."""
    return (
        mode_name(registers) != "illegal"
        and (registers.get(0, 0) & 0x01) == 0
    )


def config_fact(registers: dict[int, int]) -> dict:
    supported = config_supported(registers)
    fact = {
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "mode": mode_name(registers),
        "supported": supported,
        "status": "OK" if supported else "VIDEO_UNSUPPORTED",
        "publishes": supported,
    }
    if not supported:
        # An illegal mode combination takes precedence over external video.
        fact["reason"] = ("ILLEGAL_MODE" if fact["mode"] == "illegal"
                          else "EXTERNAL_VIDEO")
    return fact


def image_bytes(image: list[list[int]]) -> bytes:
    return bytes(pixel for row in image for pixel in row)


def sparse_vram_writes(vram: list[int]) -> dict[str, str]:
    return {
        f"{address:04x}": f"{value:02x}"
        for address, value in enumerate(vram)
        if value != 0
    }


def sprite_top(y: int) -> int:
    """Stored Y is the top minus one. Y $00-$DF is a normal coordinate;
    Y $E0-$FF is a negative top bleed-in ($FF -> 0, $F8 -> -6)."""
    signed_y = y - 256 if (y & 0xE0) == 0xE0 else y
    return signed_y + 1


def sat_base(registers: dict[int, int]) -> int:
    return ((registers.get(5, 0) & SAT_BASE_MASK) << 7) & ADDRESS_MASK


def sprite_entries(registers: dict[int, int],
                   vram: list[int]) -> list[tuple[int, int, int, int, int]]:
    """Scan the SAT to $D0 or 32 entries; $C0 is an ordinary hide value."""
    base = sat_base(registers)
    entries: list[tuple[int, int, int, int, int]] = []
    for entry in range(SAT_ENTRIES):
        address = wrap(base + entry * 4)
        y = vram[address]
        if y == SAT_TERMINATOR:
            break
        entries.append((entry, y, vram[wrap(address + 1)],
                        vram[wrap(address + 2)], vram[wrap(address + 3)]))
    return entries


def sprite_geometry(registers: dict[int, int]) -> tuple[bool, int]:
    r1 = registers.get(1, 0)
    return ((r1 & 0x02) != 0, 2 if (r1 & 0x01) else 1)


def sprite_line_colors(registers: dict[int, int], vram: list[int],
                       line: int) -> list[int]:
    """Per-pixel sprite colors for one line; 0 means transparent."""
    is_16, mag = sprite_geometry(registers)
    height = SPRITE_LARGE if is_16 else SPRITE_SMALL
    base = ((registers.get(6, 0) & PATTERN_BASE_MASK) << 11) & ADDRESS_MASK
    colors = [0] * WIDTH
    drawn = 0
    for _entry, y, x_byte, name, color_byte in sprite_entries(registers, vram):
        top = sprite_top(y)
        if not (top <= line < top + height * mag):
            continue
        if drawn >= SPRITE_DRAW_LIMIT:
            continue
        drawn += 1
        row = (line - top) // mag
        x0 = x_byte - (SPRITE_EARLY_CLOCK if color_byte & 0x80 else 0)
        color = color_byte & 0x0F
        pattern = (name & 0xFC) if is_16 else name
        pattern_bytes = [vram[wrap(base + pattern * 8 + row)]]
        if is_16:
            pattern_bytes.append(vram[wrap(base + pattern * 8 + 16 + row)])
        for side, pattern_byte in enumerate(pattern_bytes):
            for bit in range(8):
                if not (pattern_byte & (0x80 >> bit)):
                    continue
                for mx in range(mag):
                    x = x0 + (side * 8 + bit) * mag + mx
                    if 0 <= x < WIDTH and color != 0 and colors[x] == 0:
                        colors[x] = color
    return colors


def display_enabled(registers: dict[int, int]) -> bool:
    return (registers.get(1, 0) & 0x40) != 0


def nmi_level(status: int, ie: bool) -> bool:
    """NMI is the F && IE level; 5S and C never contribute."""
    return (status & 0x80) != 0 and ie


def sprite_fifth_facts(registers: dict[int, int], vram: list[int],
                       f_clear: bool = True) -> dict:
    """Derive the first fifth-sprite line, its index and draw status.

    A sprite qualifies on a line when its vertical span intersects the line,
    regardless of X or color. Only the four lowest-index qualifying sprites
    draw, so the fifth is suppressed on that line. fifth_not_drawn compares the
    actual line against the fifth sprite's own isolated pixels, so it can fail
    if the draw limit is ignored. 5S latches only while F is clear. NMI is
    F && IE, so 5S never asserts it.
    """
    empty = {
        "five_sprite_line": None,
        "fifth_sprite_index": 0,
        "fifth_not_drawn": True,
        "five_sprite_nmi": nmi_level(0x40, True),
    }
    if not display_enabled(registers) or not f_clear:
        return empty
    is_16, mag = sprite_geometry(registers)
    height = SPRITE_LARGE if is_16 else SPRITE_SMALL
    entries = sprite_entries(registers, vram)
    for line in range(ACTIVE_LINES):
        qualifying = [
            entry for entry in entries
            if sprite_top(entry[1]) <= line < sprite_top(entry[1]) + height * mag
        ]
        if len(qualifying) < SPRITE_DRAW_LIMIT + 1:
            continue
        fifth_index = qualifying[SPRITE_DRAW_LIMIT][0]
        # Render the fifth sprite in isolation by hiding every other entry, so
        # its own pixels are observable. The fact then fails if the draw limit
        # lets any of those pixels into the actual line; the old comparison
        # against a $C0 control was tautological because sprite_line_colors
        # already applies the limit to both inputs.
        solo = list(vram)
        base = sat_base(registers)
        for entry in range(SAT_ENTRIES):
            if entry != fifth_index:
                solo[wrap(base + entry * 4)] = 0xC0
        fifth_pixels = sprite_line_colors(registers, solo, line)
        drawn_pixels = sprite_line_colors(registers, vram, line)
        return {
            "five_sprite_line": line,
            "fifth_sprite_index": fifth_index,
            "fifth_not_drawn": all(
                drawn_pixels[x] != fifth_pixels[x]
                for x in range(WIDTH) if fifth_pixels[x] != 0
            ),
            "five_sprite_nmi": nmi_level(0x40 | (fifth_index & 0x1F), True),
        }
    return empty


def sprite_collision_line(registers: dict[int, int], vram: list[int]):
    """First line where two displayed sprites share a visible pattern 1-bit.

    Collision is tested on pattern bits, not rendered colors, so a color-zero
    sprite still participates. Only the four displayed sprites participate and
    only pixels inside the visible 256-pixel width set or read occupancy.
    """
    if not display_enabled(registers):
        return None
    is_16, mag = sprite_geometry(registers)
    height = SPRITE_LARGE if is_16 else SPRITE_SMALL
    base = ((registers.get(6, 0) & PATTERN_BASE_MASK) << 11) & ADDRESS_MASK
    for line in range(ACTIVE_LINES):
        occupied = [False] * WIDTH
        collision = False
        drawn = 0
        for _entry, y, x_byte, name, color_byte in sprite_entries(registers, vram):
            top = sprite_top(y)
            if not (top <= line < top + height * mag):
                continue
            if drawn >= SPRITE_DRAW_LIMIT:
                continue
            drawn += 1
            row = (line - top) // mag
            pattern = (name & 0xFC) if is_16 else name
            pattern_bytes = [vram[wrap(base + pattern * 8 + row)]]
            if is_16:
                pattern_bytes.append(vram[wrap(base + pattern * 8 + 16 + row)])
            x0 = x_byte - (SPRITE_EARLY_CLOCK if color_byte & 0x80 else 0)
            for side, pattern_byte in enumerate(pattern_bytes):
                for bit in range(8):
                    if not (pattern_byte & (0x80 >> bit)):
                        continue
                    for mx in range(mag):
                        x = x0 + (side * 8 + bit) * mag + mx
                        if not (0 <= x < WIDTH):
                            continue
                        if occupied[x]:
                            collision = True
                        occupied[x] = True
        if collision:
            return line
    return None


def render_sprites_over(registers: dict[int, int], vram: list[int],
                        background_pixel) -> list[list[int]]:
    """Composite the sprite layer over any independent background sampler."""
    image = []
    for y in range(HEIGHT):
        sprite_colors = sprite_line_colors(registers, vram, y)
        image.append([
            sprite_colors[x] if sprite_colors[x] != 0
            else background_pixel(registers, vram, x, y)
            for x in range(WIDTH)
        ])
    return image


def render_sprites(registers: dict[int, int], vram: list[int]) -> list[list[int]]:
    """Composite the sprite layer over the independent Graphics I model."""
    return render_sprites_over(registers, vram, graphics_i_pixel)


def render_display_off(registers: dict[int, int]) -> list[list[int]]:
    """A supported display-off field is a full image of the R7 backdrop."""
    return [[backdrop(registers)] * WIDTH for _ in range(HEIGHT)]


def sprite_scene_record(description: str, registers: dict[int, int],
                        vram: list[int], sample_rows: list[int]) -> dict:
    image = render_sprites(registers, vram)
    return {
        "description": description,
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "vram_writes": sparse_vram_writes(vram),
        "vram_unlisted_bytes": "zero",
        "row_samples": {
            f"row_{row}": {"y": row, "pixels": image[row]} for row in sample_rows
        },
        "image_sha256": digest(image_bytes(image)),
    }


def sprite_registers(r1: int = 0x40) -> dict[int, int]:
    """Graphics I with a transparent background and sprite patterns at $1000."""
    return {
        0: 0x00,  # Graphics I, external video off.
        1: r1,  # Display enable, size and magnification bits.
        2: 0x16,  # Name base $1800.
        3: 0xFF,  # Color base $3FC0.
        4: 0x08,  # Background pattern base $0000.
        5: 0xB6,  # SAT base $1B00.
        6: 0x02,  # Sprite pattern base $1000.
        7: 0x04,  # Backdrop index four.
    }


def sprite_vram() -> list[int]:
    vram = [0] * VRAM_SIZE
    vram[0x3FC0] = 0x00  # Background color byte: transparent -> backdrop four.
    return vram


def set_sat(vram: list[int], entry: int, y: int, x: int, name: int,
            color_byte: int) -> None:
    address = 0x1B00 + entry * 4
    vram[address] = y
    vram[address + 1] = x
    vram[address + 2] = name
    vram[address + 3] = color_byte


def set_pattern(vram: list[int], pattern: int, rows: dict[int, int]) -> None:
    for row, value in rows.items():
        vram[0x1000 + pattern * 8 + row] = value


def edge_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0] = 0xF0
    vram[1] = 0x80
    vram[8 * 8] = 0x00
    vram[0x1800] = 0
    vram[0x1801] = 8
    vram[0x1802] = 8
    vram[0x1808] = 0
    vram[0x3FC0] = 0x20
    vram[0x3FC1] = 0
    vram[0x1B00] = 0xD0
    registers = {0: 0x00, 1: 0x40, 2: 0x16, 3: 0xFF, 4: 0x08, 5: 0xB6, 7: 0x04}
    return registers, vram


def video_fixture_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    for index in range(8):
        vram[index] = 0xF0
    for index in range(768):
        vram[0x1800 + index] = 0
    vram[0x3FC0] = 0x24
    vram[0x1B00] = 0xD0
    registers = {0: 0x00, 1: 0x60, 2: 0x06, 3: 0xFF, 4: 0x00, 5: 0x36, 7: 0x00}
    return registers, vram


def scene_record(description: str, registers: dict[int, int],
                 vram: list[int]) -> dict:
    image = render(registers, vram)
    return {
        "description": description,
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "vram_writes": sparse_vram_writes(vram),
        "vram_unlisted_bytes": "zero",
        "row_samples": {
            "row_0": {"y": 0, "pixels": image[0]},
            "row_8": {"y": 8, "pixels": image[8]},
            "last_active_row": {"y": HEIGHT - 1, "pixels": image[HEIGHT - 1]},
        },
        "right_edge": {"x": WIDTH - 1, "y": 0, "value": image[0][WIDTH - 1]},
        "image_sha256": digest(image_bytes(image)),
    }


# Guest-observation constants from the Zilog Z80 T-state tables (never from emulator output).
POLL_IN_T = 11
POLL_STORE_T = 13
POLL_BIT_T = 8
POLL_JR_TAKEN_T = 12
POLL_PERIOD_TICKS = POLL_IN_T + POLL_STORE_T + POLL_BIT_T + POLL_JR_TAKEN_T
STORE_VISIBLE_MIN_TICKS = 11  # IN samples in T8..T11; store commits in T11..T13 of the 13 T store
STORE_VISIBLE_MAX_TICKS = 16
NMI_HANDLER_MIN_TICKS = 11 + 10 + 13 + 4 + 13
NMI_HANDLER_MAX_TICKS = 64
FS_FALLBACK = 31


def fs_scan(registers: dict[int, int], vram: list[int], line: int,
            f_pending: bool, fs_preload: int = 0,
            five_s_set: bool = False) -> tuple[int, bool]:
    """Model-derived FS/5S after one line's sprite-attribute scan (never the C code).

    The scan visits entries in order and stops at the $D0 terminator (FS is that
    entry) or at the fifth qualifying sprite (FS is that entry; 5S is set only
    while F is clear), else FS is 31. A display-off line does not scan, and a
    line scanned while 5S is already set leaves FS unchanged.
    """
    if not display_enabled(registers):
        return fs_preload, five_s_set
    if five_s_set:
        return fs_preload, True
    is_16, mag = sprite_geometry(registers)
    height = SPRITE_LARGE if is_16 else SPRITE_SMALL
    entries = sprite_entries(registers, vram)
    qualifying = 0
    for entry in entries:
        top = sprite_top(entry[1])
        if top <= line < top + height * mag:
            qualifying += 1
            if qualifying == SPRITE_DRAW_LIMIT + 1:
                return entry[0], not f_pending
    return (len(entries) if len(entries) < SAT_ENTRIES else FS_FALLBACK), False


def fs_scene(terminator: int | None, hidden_y: int = 0xC0,
             five_at_y: int | None = None, display_on: bool = True
             ) -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    for entry in range(SAT_ENTRIES):
        set_sat(vram, entry, hidden_y, 0, 0, 1)
    if five_at_y is not None:
        for entry in range(5):
            set_sat(vram, entry, five_at_y, entry * 16, 0, 1)
    if terminator is not None:
        vram[0x1B00 + terminator * 4] = SAT_TERMINATOR
    registers = {0: 0x00, 1: 0x40 if display_on else 0x00, 2: 0x06, 3: 0xFF,
                 4: 0x00, 5: 0x36, 7: 0x04}
    return registers, vram


def fs_case(description: str, scene: tuple[dict[int, int], list[int]], line: int,
            f_pending: bool, fs_preload: int = 0, five_s_set: bool = False) -> dict:
    registers, vram = scene
    fs, five_s = fs_scan(registers, vram, line, f_pending, fs_preload, five_s_set)
    return {
        "description": description,
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "vram_writes": sparse_vram_writes(vram),
        "scanned_line": line,
        "f_pending": f_pending,
        "fs_before": fs_preload,
        "expected_fs": fs,
        "expected_5s": five_s,
    }


def fs_tracking_cases() -> dict:
    five = fs_scene(5, five_at_y=0x1F)
    cases = {
        "terminator_at_3": fs_case("entries 0-2 hidden, terminator at entry 3", fs_scene(3), 100, False),
        "terminator_at_0": fs_case("terminator at entry 0", fs_scene(0), 100, False),
        "no_terminator_all_hidden": fs_case(
            "32 entries with Y $C0 and no terminator", fs_scene(None), 100, False),
        "five_sprites_f_clear": fs_case(
            "five sprites span lines 32-39, terminator at entry 5, F clear", five, 32, False),
        "five_sprites_held_on_following_line": fs_case(
            "line after the first fifth-sprite line while 5S stays set", five, 33, False,
            fs_preload=4, five_s_set=True),
        "five_sprites_before_band": fs_case(
            "same scene on line 1 before any sprite qualifies", five, 1, False),
        "five_sprites_f_pending": fs_case(
            "same scene with F set and unread on line 33", five, 33, True),
        "display_off_line_unchanged": fs_case(
            "display off leaves a preloaded FS unchanged (open unknown, policy)",
            fs_scene(5, five_at_y=0x1F, display_on=False), 33, False, fs_preload=0x0A),
    }
    expected = {"terminator_at_3": (3, False), "terminator_at_0": (0, False),
                "no_terminator_all_hidden": (31, False),
                "five_sprites_f_clear": (4, True),
                "five_sprites_held_on_following_line": (4, True),
                "five_sprites_before_band": (5, False),
                "five_sprites_f_pending": (4, False),
                "display_off_line_unchanged": (0x0A, False)}
    for name, (fs, five_s) in expected.items():
        assert (cases[name]["expected_fs"], cases[name]["expected_5s"]) == (fs, five_s), name
    return cases


def register_write_address(first: int, second: int) -> int:
    return ((second & 0x3F) << 8) | first


def register_write_address_facts() -> dict:
    cases = [(0x34, 0x87, 0x0734), (0xFF, 0x81, 0x01FF),
             (0x00, 0x82, 0x0200), (0xFF, 0xBB, 0x3BFF)]
    for first, second, address in cases:
        assert register_write_address(first, second) == address
    return {
        "rule": "address = ((second & 0x3F) << 8) | first",
        "read_ahead": False,
        "read_buffer_and_vram_unchanged": True,
        "first_byte_alone_changes_address": True,
        "first_byte_basis": (
            "TMS-family hardware investigation: the first control byte updates "
            "address bits 7–0 immediately (https://mametesters.org/view.php?id=2729)"
        ),
        "basis": (
            "model-derived: the TI manual states only that the CPU address is "
            "destroyed by writing to the VDP register; MAME and openMSX agree "
            "on the value"
        ),
        "cases": [{"first": f, "second": sec, "address": a} for f, sec, a in cases],
    }


def f_guest_observation() -> dict:
    first_min = F_SET_TICK + STORE_VISIBLE_MIN_TICKS
    first_max = F_SET_TICK + (POLL_PERIOD_TICKS - 1) + STORE_VISIBLE_MAX_TICKS
    assert (first_min, first_max) == (43787, 43835)
    return {
        "basis": (
            "Zilog Z80 T-state tables: IN A,($A1) 11 T, LD ($6100),A 13 T, "
            "BIT 7,A 8 T, JR Z taken 12 T"
        ),
        "poll_period_ticks": POLL_PERIOD_TICKS,
        "in_samples_status_in_last_m_cycle": "instruction T8 to T11",
        "store_commits_in_last_m_cycle": "T11 to T13 of the 13 T store",
        "store_visible_after_sample_ticks": [STORE_VISIBLE_MIN_TICKS, STORE_VISIBLE_MAX_TICKS],
        "first_observing_in_samples_at_or_after_f_set_within_ticks": POLL_PERIOD_TICKS - 1,
        "first_store_tick_min": first_min,
        "first_store_tick_max": first_max,
    }


def nmi_guest_observation() -> dict:
    return {
        "basis": (
            "CPU halted with IE set; Z80 NMI acknowledge 11 T, JP at $0066 10 T, "
            "LD 13 T, INC 4 T, store 13 T"
        ),
        "handler_store_min_ticks_after_f": NMI_HANDLER_MIN_TICKS,
        "handler_store_max_ticks_after_f": NMI_HANDLER_MAX_TICKS,
        "max_note": (
            "existing project bound; the derived worst case is 55 with a "
            "halt-boundary wait and one tick of CPU/VDP ordering"
        ),
    }


def open_unknowns() -> list[str]:
    return [
        "noise start-up phase: one shift between sources (SMS Power sample code vs MAME constants)",
        "F horizontal dot: no source read pins it inside line 192",
        "MAME sets F when y equals 193, one line later than the TI manual and Sean Young",
        "sprite Y $E0: the core treats $E0-$FF as negative, MAME keeps $E0 positive",
        "FS on display-off or Text lines is unchanged by policy",
        "FS when F is set during a fifth-sprite line is frozen as 4 with 5S clear",
    ]


def status_facts() -> dict:
    """Status and NMI policy shared by every display-mode manifest."""
    return {
        "f_set_tick": F_SET_TICK,
        "f_set_position": {
            "line": 192,
            "dot": 0,
            "tick": F_SET_TICK,
            "sources": [
                "TI data manual section 2.3.1: end of the raster scan of the last line of the active display",
                "Sean Young, The TMS9918A Video Display Processor: after vertical line 192",
            ],
            "note": (
                "MAME sets F when y equals 193; the horizontal dot is not "
                "pinned by any source read"
            ),
        },
        "f_guest_observation": f_guest_observation(),
        "nmi_guest_observation": nmi_guest_observation(),
        "field_publish_tick": FIELD_PUBLISH_TICK,
        "status_read_returns_pre_clear_byte": True,
        "status_read_clears": ["F", "5S", "C", "control_latch"],
        "status_read_preserves": ["FS"],
        "fs_policy": (
            "Model-derived: while 5S is clear, FS holds the index of the last "
            "sprite-attribute entry visited by the line's scan, which is the "
            "$D0 terminator entry, else the fifth qualifying sprite's entry, "
            "else 31; a status read preserves FS. TI documents FS only while "
            "5S is set, so this follows MAME and the F18A description."
        ),
        "fs_tracking_cases": fs_tracking_cases(),
        "register_write_address": register_write_address_facts(),
        "open_unknowns": open_unknowns(),
        "nmi_policy": (
            "NMI is edge-triggered from the F && IE level. 5S and C never "
            "generate NMI, and the level is not re-asserted while F stays set."
        ),
    }


def refusal_facts() -> dict:
    """Unsupported configurations derived from the documented register bits."""
    return {
        "status": "VIDEO_UNSUPPORTED",
        "publishes": False,
        "description": (
            "External video (R0 bit 0) and illegal mode combinations are refused "
            "with VIDEO_UNSUPPORTED and publish no frame, with display enabled or "
            "blank. An illegal combination is reported ahead of external video. "
            "Refusal takes precedence over the display-blank backdrop. R1 bit 7 is "
            "the 4/16K VRAM selector and is accepted; the model uses 16 KiB."
        ),
        "cases": {
            "external_video_display_on": config_fact({0: 0x01, 1: 0x40}),
            "external_video_display_off": config_fact({0: 0x01, 1: 0x00}),
            "text_external_video": config_fact({0: 0x01, 1: 0x50}),
            "illegal_external_video": config_fact({0: 0x01, 1: 0x58}),
            "illegal_text_multicolor": config_fact({0: 0x00, 1: 0x18}),
            "illegal_graphics_ii_multicolor": config_fact({0: 0x02, 1: 0x08}),
        },
    }


def display_off_facts() -> dict:
    """Supported display-off fields publish the backdrop; refused ones do not."""
    return {
        "description": (
            "A supported configuration in any of the four modes with R1 bit 6 "
            "clear publishes a field filled with the R7 backdrop color; external "
            "video and illegal combinations are still refused. This is the "
            "declared display-off precedence."
        ),
        "cases": {
            "graphics_i_display_off": config_fact({0: 0x00, 1: 0x00}),
            "graphics_i_16k_display_off": config_fact({0: 0x00, 1: 0x80}),
            "graphics_ii_display_off": config_fact({0: 0x02, 1: 0x00}),
            "text_display_off": config_fact({0: 0x00, 1: 0x10}),
            "multicolor_display_off": config_fact({0: 0x00, 1: 0x08}),
        },
    }


# (x, y, color) pixels typed by hand from the TI-derived vector table. Never
# compute these from the model: the builder fails when the model disagrees.
TEXT_SCENE_VECTORS = (
    # Text bits: pattern $AB, the low two bits do nothing.
    (6, 0, 4), (7, 0, 10), (8, 0, 4), (9, 0, 10), (10, 0, 4), (11, 0, 10),
    # Text stride: name entry 40 is the first cell of the second row.
    (6, 8, 4), (7, 8, 10), (8, 8, 4), (9, 8, 10), (10, 8, 4), (11, 8, 10),
    # Text last cell and both borders on one row.
    (5, 191, 10), (6, 191, 4), (240, 191, 4), (245, 191, 4), (246, 191, 10),
    (255, 191, 10),
)
TEXT_HIGH_BASE_VECTORS = ((6, 0, 4), (7, 0, 10))
TEXT_SPRITE_VECTORS = ((0, 0, 10), (5, 0, 10), (6, 0, 4), (7, 0, 10))
TEXT_NAME_BASE_VECTORS = ((6, 0, 4), (7, 0, 10))
# R7 $0A: a set bit has color zero and shows the backdrop, index ten.
TEXT_FOREGROUND_ZERO_VECTORS = ((6, 0, 10), (7, 0, 10))
MULTICOLOR_SCENE_VECTORS = (
    # Multi nibbles.
    (0, 0, 1), (4, 0, 2), (0, 4, 3), (4, 4, 4),
    # Multi row cycle.
    (0, 8, 5), (0, 32, 1),
)
MULTICOLOR_COLOUR_ZERO_VECTORS = ((0, 0, 4), (4, 0, 2))
MULTICOLOR_SPRITE_VECTORS = ((0, 0, 15), (1, 0, 1))
MULTICOLOR_BASES_VECTORS = (
    # Pattern bytes 0 and 1, then the next cell, which holds name zero.
    (0, 0, 2), (4, 0, 3), (0, 4, 4), (4, 4, 5), (8, 0, 14),
    # Name rows 2 and 3 read pattern bytes 4 to 7.
    (0, 16, 6), (4, 16, 7), (0, 20, 8), (4, 20, 9),
    (0, 24, 10), (4, 24, 11), (0, 28, 12), (4, 28, 13),
)


def vector_scene_record(name: str, description: str, registers: dict[int, int],
                        vram: list[int], image: list[list[int]],
                        sample_rows: list[int],
                        vectors: tuple[tuple[int, int, int], ...]) -> dict:
    for x, y, color in vectors:
        if image[y][x] != color:
            raise ValueError(
                f"hand vector disagrees with the model in case {name!r} at "
                f"({x}, {y}): expected {color}, model {image[y][x]}")
    record = image_scene_record(description, registers, vram, image, sample_rows)
    record["vector_pixels"] = [list(vector) for vector in vectors]
    return record


def text_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0x0008] = 0xAB  # Pattern 1 row 0.
    vram[0x000F] = 0x84  # Pattern 1 row 7: first and sixth pixel.
    vram[0x1800] = 1  # Name entry 0.
    vram[0x1800 + 40] = 1  # Name entry 40.
    vram[0x1800 + 920] = 1  # First cell of the last row.
    vram[0x1800 + 959] = 1  # Last cell.
    # Text mode with display on; name base $1800, pattern base $0000.
    return {0: 0x00, 1: 0x50, 2: 0x06, 4: 0x00, 7: 0x4A}, vram


def text_high_base_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0x1800] = 255
    vram[0x3FF8] = 0x80  # Pattern 255 row 0 at pattern base $3800.
    return {0: 0x00, 1: 0x50, 2: 0x06, 4: 0x07, 7: 0x4A}, vram


def text_sprite_scene() -> tuple[dict[int, int], list[int]]:
    """The Text scene plus five overlapping 8x8 sprites on line zero."""
    registers, vram = text_scene()
    registers[5] = 0x40  # SAT base $2000.
    registers[6] = 0x01  # Sprite pattern base $0800.
    vram[0x0800] = 0xFF
    for entry in range(5):
        address = 0x2000 + entry * 4
        vram[address] = 0xFF
        vram[address + 1] = entry * 2
        vram[address + 3] = entry + 1
    vram[0x2000 + 5 * 4] = SAT_TERMINATOR
    return registers, vram


def text_name_base_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0x0008] = 0x80  # Pattern 1 row 0.
    vram[0x1400] = 1  # Name entry 0 at name base $1400; $1800 stays zero.
    return {0: 0x00, 1: 0x50, 2: 0x05, 4: 0x00, 7: 0x4A}, vram


def text_foreground_zero_scene() -> tuple[dict[int, int], list[int]]:
    registers, vram = text_scene()
    registers[7] = 0x0A
    return registers, vram


def multicolor_bases_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    for row in (0, 2, 3):
        vram[0x1400 + row * 32] = 255
    # Pattern 255 at pattern base $3800; bytes 2 and 3 are not read.
    vram[0x3FF8:0x4000] = [0x23, 0x45, 0x00, 0x00, 0x67, 0x89, 0xAB, 0xCD]
    vram[0x1B00] = SAT_TERMINATOR
    return {0: 0x00, 1: 0x48, 2: 0x05, 4: 0x07, 5: 0x36, 7: 0x0E}, vram


def multicolor_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0x1800] = 2
    vram[0x1800 + 32] = 2  # Name row 1 reads pattern bytes 2 and 3.
    vram[0x1800 + 128] = 2  # Name row 4 reads pattern bytes 0 and 1 again.
    vram[0x0010] = 0x12
    vram[0x0011] = 0x34
    vram[0x0012] = 0x56
    vram[0x1B00] = SAT_TERMINATOR
    # Multicolor with display on; name base $1800, pattern base $0000.
    return {0: 0x00, 1: 0x48, 2: 0x06, 4: 0x00, 5: 0x36, 7: 0x0E}, vram


def multicolor_colour_zero_scene() -> tuple[dict[int, int], list[int]]:
    vram = [0] * VRAM_SIZE
    vram[0x1800] = 2
    vram[0x0010] = 0x02  # Left block color zero, right block color two.
    vram[0x1B00] = SAT_TERMINATOR
    return {0: 0x00, 1: 0x48, 2: 0x06, 4: 0x00, 5: 0x36, 7: 0x04}, vram


def multicolor_sprite_scene() -> tuple[dict[int, int], list[int]]:
    """The nibble scene plus one color-15 sprite pixel at the top left."""
    registers, vram = multicolor_scene()
    registers[6] = 0x01  # Sprite pattern base $0800.
    vram[0x0800] = 0x80
    set_sat(vram, 0, 0xFF, 0x00, 0x00, 0x0F)
    set_sat(vram, 1, SAT_TERMINATOR, 0, 0, 0)
    return registers, vram


def text_and_multicolor_cases() -> dict:
    plain_registers, plain_vram = text_scene()
    high_registers, high_vram = text_high_base_scene()
    sprites_registers, sprites_vram = text_sprite_scene()
    multi_registers, multi_vram = multicolor_scene()
    name_base_registers, name_base_vram = text_name_base_scene()
    fg_zero_registers, fg_zero_vram = text_foreground_zero_scene()
    bases_registers, bases_vram = multicolor_bases_scene()
    zero_registers, zero_vram = multicolor_colour_zero_scene()
    multi_sprite_registers, multi_sprite_vram = multicolor_sprite_scene()
    cases = {
        "text_mode_scene": vector_scene_record(
            "text_mode_scene",
            "Text bits, stride and last cell: pattern one rows $AB and $84 at name "
            "entries 0, 40, 920 and 959 with R7 $4A. Cells are six pixels from "
            "x 6, and x 0..5 and 246..255 are the backdrop.",
            plain_registers, plain_vram,
            render_text(plain_registers, plain_vram), [0, 8, 191],
            TEXT_SCENE_VECTORS),
        "text_mode_high_base": vector_scene_record(
            "text_mode_high_base",
            "Text high base: R4 $07 and name 255 read the pattern byte at $3FF8.",
            high_registers, high_vram,
            render_text(high_registers, high_vram), [0],
            TEXT_HIGH_BASE_VECTORS),
        "text_mode_sprites": vector_scene_record(
            "text_mode_sprites",
            "Text sprites: five overlapping 8x8 sprites on line zero leave the "
            "frame identical to the plain Text scene and set neither 5S nor C.",
            sprites_registers, sprites_vram,
            render_text(sprites_registers, sprites_vram), [0],
            TEXT_SPRITE_VECTORS),
        "text_mode_name_base": vector_scene_record(
            "text_mode_name_base",
            "Text name base: R2 $05 reads name entry 0 at $1400.",
            name_base_registers, name_base_vram,
            render_text(name_base_registers, name_base_vram), [0],
            TEXT_NAME_BASE_VECTORS),
        "text_mode_foreground_zero": vector_scene_record(
            "text_mode_foreground_zero",
            "Text foreground colour 0: the Text scene with R7 $0A shows backdrop "
            "10 on set bits.",
            fg_zero_registers, fg_zero_vram,
            render_text(fg_zero_registers, fg_zero_vram), [0],
            TEXT_FOREGROUND_ZERO_VECTORS),
        "multicolor_mode_bases": vector_scene_record(
            "multicolor_mode_bases",
            "Multi bases and rows: R2 $05 and R4 $07 with name 255 in name rows "
            "0, 2 and 3 read pattern bytes at $3FF8 to $3FFF, including bytes 4 "
            "to 7 on lines 16 to 31.",
            bases_registers, bases_vram,
            render_multicolor(bases_registers, bases_vram), [0, 4, 16, 20, 24, 28],
            MULTICOLOR_BASES_VECTORS),
        "multicolor_mode_scene": vector_scene_record(
            "multicolor_mode_scene",
            "Multi nibbles and row cycle: name 2 bytes $12 $34 $56 in name "
            "entries 0, 32 and 128; the high nibble is the left block and the "
            "byte is (y / 4) modulo 8.",
            multi_registers, multi_vram,
            render_multicolor(multi_registers, multi_vram), [0, 4, 8, 32],
            MULTICOLOR_SCENE_VECTORS),
        "multicolor_mode_colour_zero": vector_scene_record(
            "multicolor_mode_colour_zero",
            "Multi colour 0: byte $02 with R7 $04 shows backdrop 4 on the left "
            "block and color 2 on the right block.",
            zero_registers, zero_vram,
            render_multicolor(zero_registers, zero_vram), [0],
            MULTICOLOR_COLOUR_ZERO_VECTORS),
        "multicolor_mode_sprite": vector_scene_record(
            "multicolor_mode_sprite",
            "One 8x8 sprite at Y $FF and X 0 with color 15 and pattern row $80 "
            "composites over the Multicolor nibble scene.",
            multi_sprite_registers, multi_sprite_vram,
            render_multicolor(multi_sprite_registers, multi_sprite_vram), [0],
            MULTICOLOR_SPRITE_VECTORS),
    }
    # render_text never reads the sprite table, so this cannot detect a sprite
    # defect; it only guards against the two scenes' VRAM layouts colliding.
    # The renderer check is the memcmp in tests/test_vdp.c.
    if (cases["text_mode_sprites"]["image_sha256"] !=
            cases["text_mode_scene"]["image_sha256"]):
        raise ValueError("Text frame changed when sprites were added")
    return cases


def build_graphics_i_manifest() -> dict:
    edge_registers, edge_vram = edge_scene()
    video_registers, video_vram = video_fixture_scene()
    return {
        "schema": SCHEMA,
        "kind": GRAPHICS_I_KIND,
        "oracle": "tools/vdp_oracle.py",
        "source_sha256": digest(Path(__file__).read_bytes()),
        "source_citation": (
            "TI TMS9918A/TMS9928A/TMS9929A Video Display Processors Data Manual, "
            "November 1982: Graphics I name/pattern/color addressing, status bits "
            "and port protocol."
        ),
        "derivation": (
            "Pixels are computed by an independent Python model of the documented "
            "Graphics I addressing: the name base is R2 low four bits shifted ten, "
            "the pattern base is R4 low three bits shifted eleven, and the color "
            "base is R3 shifted six. Each name selects one of 32 by 24 tiles; each "
            "tile has eight pattern rows. A set pattern bit selects the color-byte "
            "high nibble and a clear bit selects the low nibble; color zero resolves "
            "through R7 low four bits, with backdrop zero mapped to palette index "
            "one. The C renderer and emulator captures are not inputs to this model."
        ),
        "status_facts": status_facts(),
        "frame": {
            "width": WIDTH,
            "height": HEIGHT,
            "row_bytes": ROW_BYTES,
            "pixel_bytes": PIXEL_BYTES,
            "frame_number": 1,
            "completed_at_tick": FIELD_PUBLISH_TICK,
        },
        "cases": {
            "edge_scene": scene_record(
                "Seeded Graphics I edge scene: pattern zero rows zero and one, "
                "name offsets zero through two and eight, color bytes at $3FC0 "
                "and $3FC1, SAT first Y $D0, backdrop index four.",
                edge_registers,
                edge_vram,
            ),
            "video_fixture": scene_record(
                "Existing original video fixture formula: 768 name bytes select "
                "pattern zero, eight $F0 pattern rows, color byte $24 and SAT "
                "first Y $D0, so every row is index 2 for x modulo 8 below 4 and "
                "index 4 otherwise.",
                video_registers,
                video_vram,
            ),
            **text_and_multicolor_cases(),
        },
    }


def graphics_ii_block_scene() -> tuple[dict[int, int], list[int]]:
    """Three screen thirds with distinct pattern and per-row color bytes.

    R2 low nibble six places the name table at $1800; R4 $03 selects pattern
    base $0000 with a full high mask; R3 $FF selects color base $2000 with a
    full color mask. Every name byte is zero, so the character codes are
    $000, $100 and $200 for the three blocks.
    """
    vram = [0] * VRAM_SIZE
    vram[0x0000] = 0xFF  # pattern $000 row 0: every bit set.
    vram[0x0800] = 0x0F  # pattern $100 row 0: right half set.
    vram[0x0807] = 0xFF  # pattern $100 row 7: every bit set.
    vram[0x1000] = 0xF0  # pattern $200 row 0: left half set.
    vram[0x2000] = 0x21  # color $000 row 0: 1 bits 2, 0 bits 1.
    vram[0x2007] = 0x0A  # color $000 row 7: 1 bits 0, 0 bits 10.
    vram[0x2800] = 0x43  # color $100 row 0: 1 bits 4, 0 bits 3.
    vram[0x2807] = 0x70  # color $100 row 7: 1 bits 7, 0 bits 0.
    vram[0x3000] = 0x65  # color $200 row 0: 1 bits 6, 0 bits 5.
    vram[0x3007] = 0x0B  # color $200 row 7: 1 bits 0, 0 bits 11.
    vram[0x1B00] = SAT_TERMINATOR  # Empty SAT at $1B00; this scene is background-only.
    registers = {
        0: 0x02,  # Graphics II, external video off.
        1: 0x40,  # Display enable.
        2: 0x06,  # Name base $1800.
        3: 0xFF,  # Color base $2000, full color mask.
        4: 0x03,  # Pattern base $0000, full high mask.
        5: 0xB6,  # SAT base $1B00.
        7: 0x04,  # Backdrop index four.
    }
    return registers, vram


def image_scene_record(description: str, registers: dict[int, int],
                       vram: list[int], image: list[list[int]],
                       sample_rows: list[int]) -> dict:
    return {
        "description": description,
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "vram_writes": sparse_vram_writes(vram),
        "vram_unlisted_bytes": "zero",
        "row_samples": {
            f"row_{row}": {"y": row, "pixels": image[row]} for row in sample_rows
        },
        "image_sha256": digest(image_bytes(image)),
    }


def graphics_ii_scene_record(description: str, registers: dict[int, int],
                             vram: list[int], sample_rows: list[int]) -> dict:
    return image_scene_record(description, registers, vram,
                              render_graphics_ii(registers, vram), sample_rows)


def graphics_ii_pattern_base_scene() -> tuple[dict[int, int], list[int]]:
    """R4 bit 2 selects pattern base $2000; R3 bit 7 clear keeps color at $0000."""
    vram = [0] * VRAM_SIZE
    vram[0x2000] = 0x80  # pattern $000 row 0 at the high pattern base.
    vram[0x0000] = 0x3C  # color $000 row 0 at the low color base.
    vram[0x1B00] = SAT_TERMINATOR  # Empty SAT at $1B00; this scene is background-only.
    registers = {
        0: 0x02,  # Graphics II, external video off.
        1: 0x40,  # Display enable.
        2: 0x06,  # Name base $1800.
        3: 0x7F,  # Color base $0000, full color mask.
        4: 0x07,  # Pattern base $2000, full high mask.
        5: 0xB6,  # SAT base $1B00.
        7: 0x04,  # Backdrop index four.
    }
    return registers, vram


def graphics_ii_color_base_scene() -> tuple[dict[int, int], list[int]]:
    """R3 bit 7 selects color base $2000; R4 bit 2 clear keeps patterns at $0000."""
    vram = [0] * VRAM_SIZE
    vram[0x0000] = 0x80  # pattern $000 row 0 at the low pattern base.
    vram[0x2000] = 0x4D  # color $000 row 0 at the high color base.
    vram[0x1B00] = SAT_TERMINATOR  # Empty SAT at $1B00; this scene is background-only.
    registers = {
        0: 0x02,
        1: 0x40,
        2: 0x06,
        3: 0xFF,  # Color base $2000, full color mask.
        4: 0x03,  # Pattern base $0000, full high mask.
        5: 0xB6,
        7: 0x04,
    }
    return registers, vram


def graphics_ii_char_mask_zero_scene() -> tuple[dict[int, int], list[int]]:
    """Zero R4 mask and R3 low mask fold the block-1/2 names onto chars 3 and 5."""
    vram = [0] * VRAM_SIZE
    vram[0x1900] = 0x05  # name index $100 -> charcode $105 -> pattern/color 5.
    vram[0x1A00] = 0x03  # name index $200 -> charcode $203 -> pattern/color 3.
    vram[0x0028] = 0x80  # pattern 5 row 0.
    vram[0x2028] = 0x67  # color 5 row 0.
    vram[0x0018] = 0x40  # pattern 3 row 0.
    vram[0x2018] = 0x89  # color 3 row 0.
    vram[0x1B00] = SAT_TERMINATOR  # Empty SAT at $1B00; this scene is background-only.
    registers = {
        0: 0x02,
        1: 0x40,
        2: 0x06,
        3: 0x80,  # Color base $2000, zero low mask.
        4: 0x00,  # Pattern base $0000, zero high mask.
        5: 0xB6,
        7: 0x04,
    }
    return registers, vram


def graphics_ii_name_extent_scene() -> tuple[dict[int, int], list[int]]:
    """R2 $0F places the name table at $3C00; the last entry is $3EFF."""
    vram = [0] * VRAM_SIZE
    vram[0x3EFF] = 0x01  # last name entry, read by x 248..255 on row 191.
    vram[0x100F] = 0x01  # pattern $201 row 7.
    vram[0x300F] = 0xCD  # color $201 row 7.
    vram[0x1B00] = SAT_TERMINATOR  # Empty SAT at $1B00; this scene is background-only.
    registers = {
        0: 0x02,
        1: 0x40,
        2: 0x0F,  # Name base $3C00.
        3: 0xFF,
        4: 0x03,
        5: 0xB6,
        7: 0x04,
    }
    return registers, vram


def graphics_ii_zeroed_scene() -> tuple[dict[int, int], list[int]]:
    """A zeroed Graphics II configuration renders only the R7 backdrop.

    R5 $B6 places an empty SAT at $1B00 terminated by $D0, so the scene stays
    background-only instead of exposing 32 zeroed present-sprite entries.
    """
    vram = [0] * VRAM_SIZE
    vram[0x1B00] = SAT_TERMINATOR
    return {0: 0x02, 1: 0x40, 5: 0xB6}, vram


def graphics_ii_display_off_scene() -> tuple[dict[int, int], list[int]]:
    """A supported Graphics II field with display blank publishes the backdrop."""
    return {0: 0x02, 1: 0x00, 2: 0x06, 3: 0xFF, 4: 0x03, 7: 0x04}, [0] * VRAM_SIZE


def graphics_ii_sprite_composite_scene() -> tuple[dict[int, int], list[int]]:
    """Two sprites composite over the block-boundary background on row zero."""
    registers, vram = graphics_ii_block_scene()
    registers[6] = 0x02  # Sprite pattern base $1000.
    vram[0x1000] = 0xF0  # sprite pattern 0 row 0: pixels x 0..3.
    vram[0x1008] = 0x0F  # sprite pattern 1 row 0: pixels x 12..15 at X 8.
    set_sat(vram, 0, 0xFF, 0x00, 0x00, 0x0A)
    set_sat(vram, 1, 0xFF, 0x08, 0x01, 0x0C)
    set_sat(vram, 2, SAT_TERMINATOR, 0, 0, 0)
    return registers, vram


def build_graphics_ii_manifest() -> dict:
    """Independent Graphics II frames, refusal facts and display-off precedence."""
    block_registers, block_vram = graphics_ii_block_scene()
    pattern_registers, pattern_vram = graphics_ii_pattern_base_scene()
    color_registers, color_vram = graphics_ii_color_base_scene()
    mask_registers, mask_vram = graphics_ii_char_mask_zero_scene()
    extent_registers, extent_vram = graphics_ii_name_extent_scene()
    zeroed_registers, zeroed_vram = graphics_ii_zeroed_scene()
    off_registers, off_vram = graphics_ii_display_off_scene()
    sprite_registers, sprite_vram_data = graphics_ii_sprite_composite_scene()
    return {
        "schema": SCHEMA,
        "kind": GRAPHICS_II_KIND,
        "oracle": "tools/vdp_oracle.py",
        "source_sha256": digest(Path(__file__).read_bytes()),
        "source_citation": (
            "TI TMS9918A/TMS9928A/TMS9929A Video Display Processors Data Manual, "
            "November 1982: Graphics II name/pattern/color addressing, the three "
            "screen thirds, the R3/R4 table selectors and masks, per-row color "
            "bytes, mode refusal and display-off precedence."
        ),
        "derivation": (
            "Pixels are computed by an independent Python model of the documented "
            "Graphics II addressing: the name base is R2 low four bits shifted "
            "ten, the name index is reduced modulo its 768-byte extent, and the "
            "screen third selects block zero, one or two through the character "
            "code high byte. R4 bit 2 selects the pattern base and "
            "R4 bits 1:0 mask character "
            "bits 9:8; R3 bit 7 selects the color base and R3 bits 6:0 mask the top "
            "seven character bits. Each color byte is one row: the high nibble "
            "colors set pattern bits, the low nibble colors clear bits, and color "
            "zero resolves through R7 low four bits with backdrop zero mapped to "
            "palette index one. The support predicate is derived from the same "
            "register bits: the four documented modes are supported while external "
            "video and illegal combinations are refused. "
            "R1 bit 7 is the 4/16K VRAM selector and is accepted; the model uses "
            "16 KiB. The C renderer and emulator captures are not inputs to this "
            "model."
        ),
        "status_facts": status_facts(),
        "refusal_facts": refusal_facts(),
        "display_off_facts": display_off_facts(),
        "frame": {
            "width": WIDTH,
            "height": HEIGHT,
            "row_bytes": ROW_BYTES,
            "pixel_bytes": PIXEL_BYTES,
            "frame_number": 1,
            "completed_at_tick": FIELD_PUBLISH_TICK,
        },
        "cases": {
            "block_boundaries": graphics_ii_scene_record(
                "Graphics II block boundaries: zero name bytes select character "
                "codes $000, $100 and $200 for the three screen thirds, with "
                "pattern rows $FF/$00, $0F/$FF and $F0/$00 and color bytes $21/$0A, "
                "$43/$70 and $65/$0B; sampled rows are the block edges and the "
                "last active row.",
                block_registers,
                block_vram,
                [0, 63, 64, 127, 128, 191],
            ),
            "pattern_base_high": graphics_ii_scene_record(
                "R4 bit 2 selects pattern base $2000 while R3 bit 7 clear keeps "
                "the color base at $0000; pattern row $80 and color byte $3C make "
                "pixel zero index 3 and pixel one index 12.",
                pattern_registers,
                pattern_vram,
                [0, 7],
            ),
            "color_base_high": graphics_ii_scene_record(
                "R3 bit 7 selects color base $2000 while R4 bit 2 clear keeps the "
                "pattern base at $0000; pattern row $80 and color byte $4D make "
                "pixel zero index 4 and pixel one index 13.",
                color_registers,
                color_vram,
                [0, 7],
            ),
            "char_mask_zero": graphics_ii_scene_record(
                "Zero R4 high mask and zero R3 low mask: block-1 name $05 and "
                "block-2 name $03 fold to character codes 5 and 3, so rows 64 and "
                "128 use their own pattern and color bytes.",
                mask_registers,
                mask_vram,
                [64, 128],
            ),
            "name_extent": graphics_ii_scene_record(
                "R2 $0F places the name table at $3C00; row 191 x 255 reads name "
                "entry 767 at $3EFF and selects pattern/color $201, so pixel 255 "
                "is index 12 and pixel 254 is index 13.",
                extent_registers,
                extent_vram,
                [191],
            ),
            "zeroed_config": graphics_ii_scene_record(
                "R0 $02, R1 $40 and R5 $B6 selecting an empty SAT at $1B00 "
                "terminated by $D0, with every other register zero and otherwise "
                "empty VRAM; every pixel resolves through the zero backdrop to "
                "index one.",
                zeroed_registers,
                zeroed_vram,
                [0],
            ),
            "display_off_graphics_ii": image_scene_record(
                "A supported Graphics II configuration with R1 bit 6 clear "
                "publishes a field filled with the R7 backdrop index four.",
                off_registers,
                off_vram,
                render_display_off(off_registers),
                [0],
            ),
            "sprites_over_graphics_ii": image_scene_record(
                "Two 8x8 sprites composite over the block-boundary Graphics II "
                "background on row zero: pattern $F0 at X 0 colors pixels 0..3 "
                "with index 10, and pattern $0F at X 8 colors pixels 12..15 with "
                "index 12 while the transparent sprite pixels leave index 2.",
                sprite_registers,
                sprite_vram_data,
                render_sprites_over(sprite_registers, sprite_vram_data,
                                    graphics_ii_pixel),
                [0],
            ),
        },
    }


def build_sprite_oracle_manifest() -> dict:
    """Independent sprite frames and placements, frozen before the C renderer."""
    single_vram = sprite_vram()
    set_pattern(single_vram, 0, {0: 0x80})
    set_sat(single_vram, 0, 0x10, 0x20, 0x00, 0x0A)
    set_sat(single_vram, 1, SAT_TERMINATOR, 0, 0, 0)

    empty_vram = sprite_vram()
    set_sat(empty_vram, 0, SAT_TERMINATOR, 0, 0, 0)

    # Y boundaries: one vertical bar per sprite at a distinct X. The four
    # qualifying sprites on lines 1..6 are exactly the draw limit.
    y_vram = sprite_vram()
    set_pattern(y_vram, 0, {row: 0x80 for row in range(8)})
    y_entries = (
        (0x00, 0x00, 0x08),
        (0x01, 0x0A, 0x09),
        (0xFF, 0x14, 0x0A),
        (0xFE, 0x1E, 0x0B),
        (0xF8, 0x28, 0x0C),
        (0xF7, 0x32, 0x0D),
        (0xC0, 0x3C, 0x0E),
        (0xD1, 0x46, 0x0F),
    )
    for entry, (y, x, color) in enumerate(y_entries):
        set_sat(y_vram, entry, y, x, 0x00, color)
    set_sat(y_vram, len(y_entries), SAT_TERMINATOR, 0, 0, 0)

    x_vram = sprite_vram()
    set_pattern(x_vram, 0, {0: 0x80})
    set_sat(x_vram, 0, 0x10, 0x00, 0x00, 0x0A)
    set_sat(x_vram, 1, 0x10, 0xFF, 0x00, 0x0C)
    set_sat(x_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    ec_vram = sprite_vram()
    set_pattern(ec_vram, 0, {0: 0x80})
    set_sat(ec_vram, 0, 0x20, 0x00, 0x00, 0x8A)  # EC X=0: off-screen left.
    set_sat(ec_vram, 1, 0x30, 0x20, 0x00, 0x8C)  # EC X=32: starts at x=0.
    set_sat(ec_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    s16_vram = sprite_vram()
    set_pattern(s16_vram, 4, {0: 0x80})  # TL row 0, bit 7.
    set_pattern(s16_vram, 5, {0: 0x40})  # BL row 8, bit 6.
    set_pattern(s16_vram, 6, {0: 0x08})  # TR row 0, bit 3.
    set_pattern(s16_vram, 7, {0: 0x01})  # BR row 8, bit 0.
    set_sat(s16_vram, 0, 0x10, 0x20, 0x05, 0x0A)  # Low two name bits ignored.
    set_sat(s16_vram, 1, SAT_TERMINATOR, 0, 0, 0)

    mag_vram = sprite_vram()
    set_pattern(mag_vram, 0, {row: 0x80 for row in range(8)})
    set_sat(mag_vram, 0, 0x10, 0x20, 0x00, 0x0A)
    set_sat(mag_vram, 1, SAT_TERMINATOR, 0, 0, 0)

    mag16_vram = sprite_vram()
    set_pattern(mag16_vram, 4, {0: 0x80})
    set_pattern(mag16_vram, 5, {0: 0x40})
    set_pattern(mag16_vram, 6, {0: 0x08})
    set_pattern(mag16_vram, 7, {0: 0x01})
    set_sat(mag16_vram, 0, 0x10, 0x20, 0x05, 0x0A)
    set_sat(mag16_vram, 1, SAT_TERMINATOR, 0, 0, 0)

    prio_vram = sprite_vram()
    set_pattern(prio_vram, 0, {row: 0xF0 for row in range(8)})
    set_sat(prio_vram, 0, 0x10, 0x20, 0x00, 0x0A)
    set_sat(prio_vram, 1, 0x10, 0x21, 0x00, 0x0C)
    set_sat(prio_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    edge_vram = sprite_vram()
    set_pattern(edge_vram, 0, {row: 0xFF for row in range(8)})
    set_sat(edge_vram, 0, 0x10, 0x00, 0x00, 0x0A)
    set_sat(edge_vram, 1, 0x10, 0x08, 0x00, 0x0C)
    set_sat(edge_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    c0_vram = sprite_vram()
    set_pattern(c0_vram, 0, {0: 0x80})
    set_sat(c0_vram, 0, 0xC0, 0x00, 0x00, 0x0E)
    set_sat(c0_vram, 1, 0x10, 0x20, 0x00, 0x0A)
    set_sat(c0_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    e31_vram = sprite_vram()
    set_pattern(e31_vram, 0, {0: 0x80})
    for entry in range(31):
        set_sat(e31_vram, entry, 0xC0, 0x00, 0x00, 0x0E)
    set_sat(e31_vram, 31, 0x10, 0x20, 0x00, 0x0A)

    # Five qualifying sprites on line zero; the fifth is suppressed. The first
    # four store colors 10 through 13 and draw. The fifth stores color 14, so
    # suppression is observable: if the renderer drew it, x 128 through 131
    # would show color 14 instead of the backdrop.
    five_vram = sprite_vram()
    set_pattern(five_vram, 0, {0: 0xF0})
    for entry, (x, color) in enumerate(
            ((0x00, 0x0A), (0x20, 0x0B), (0x40, 0x0C), (0x60, 0x0D))):
        set_sat(five_vram, entry, 0xFF, x, 0x00, color)
    set_sat(five_vram, 4, 0xFF, 0x80, 0x00, 0x0E)
    set_sat(five_vram, 5, SAT_TERMINATOR, 0, 0, 0)

    # Two displayed sprites overlap on the same visible pattern bits; one is
    # color zero, which still collides because collision uses pattern 1-bits.
    collision_zero_vram = sprite_vram()
    set_pattern(collision_zero_vram, 0, {row: 0xF0 for row in range(8)})
    set_sat(collision_zero_vram, 0, 0xFF, 0x00, 0x00, 0x00)
    set_sat(collision_zero_vram, 1, 0xFF, 0x00, 0x00, 0x05)
    set_sat(collision_zero_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    # Two 16x16 magnified sprites at X 255 share only right-half pattern bits
    # at x 271 and 272, outside the visible area, so C stays clear.
    collision_visible_vram = sprite_vram()
    collision_visible_vram[0x1010] = 0x80  # TR row zero, right-half bit.
    set_sat(collision_visible_vram, 0, 0xFF, 0xFF, 0x00, 0x05)
    set_sat(collision_visible_vram, 1, 0xFF, 0xFF, 0x00, 0x06)
    set_sat(collision_visible_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    # The terminated control moves the same pair to X 240, where the left-half
    # bits overlap at x 240 through 255 and set C.
    collision_visible_control_vram = sprite_vram()
    collision_visible_control_vram[0x1000] = 0xFF  # TL row zero, left half.
    set_sat(collision_visible_control_vram, 0, 0xFF, 0xF0, 0x00, 0x05)
    set_sat(collision_visible_control_vram, 1, 0xFF, 0xF0, 0x00, 0x06)
    set_sat(collision_visible_control_vram, 2, SAT_TERMINATOR, 0, 0, 0)

    # Four displayed sprites plus a suppressed fifth that overlaps entry zero:
    # the fifth never sets occupancy, so C stays clear.
    fifth_collide_vram = sprite_vram()
    set_pattern(fifth_collide_vram, 0, {row: 0xF0 for row in range(8)})
    set_sat(fifth_collide_vram, 0, 0xFF, 0x00, 0x00, 0x00)
    set_sat(fifth_collide_vram, 1, 0xFF, 0x20, 0x00, 0x05)
    set_sat(fifth_collide_vram, 2, 0xFF, 0x40, 0x00, 0x06)
    set_sat(fifth_collide_vram, 3, 0xFF, 0x60, 0x00, 0x07)
    set_sat(fifth_collide_vram, 4, 0xFF, 0x00, 0x00, 0x08)
    set_sat(fifth_collide_vram, 5, SAT_TERMINATOR, 0, 0, 0)

    # The terminated control makes the overlapping pair both displayed.
    fifth_collide_control_vram = sprite_vram()
    set_pattern(fifth_collide_control_vram, 0, {row: 0xF0 for row in range(8)})
    set_sat(fifth_collide_control_vram, 0, 0xFF, 0x00, 0x00, 0x00)
    set_sat(fifth_collide_control_vram, 1, 0xFF, 0x00, 0x00, 0x05)
    set_sat(fifth_collide_control_vram, 2, 0xFF, 0x40, 0x00, 0x06)
    set_sat(fifth_collide_control_vram, 3, 0xFF, 0x60, 0x00, 0x07)
    set_sat(fifth_collide_control_vram, 4, 0xFF, 0x80, 0x00, 0x08)
    set_sat(fifth_collide_control_vram, 5, SAT_TERMINATOR, 0, 0, 0)

    # Entry one terminates the scan, so entry two never participates.
    post_d0_vram = sprite_vram()
    set_pattern(post_d0_vram, 0, {row: 0xF0 for row in range(8)})
    set_sat(post_d0_vram, 0, 0xFF, 0x00, 0x00, 0x05)
    set_sat(post_d0_vram, 1, SAT_TERMINATOR, 0, 0, 0)
    set_sat(post_d0_vram, 2, 0xFF, 0x00, 0x00, 0x06)

    # Size counting: a 16x16 sprite and a magnified 8x8 sprite each count as
    # one qualifying sprite per covered line, so four leave 5S clear and five
    # set it with FS four.
    five16_vram = sprite_vram()
    set_pattern(five16_vram, 0, {0: 0xF0})
    for entry, x in enumerate((0x00, 0x20, 0x40, 0x60, 0x80)):
        set_sat(five16_vram, entry, 0xFF, x, 0x00, 0x00)
    set_sat(five16_vram, 5, SAT_TERMINATOR, 0, 0, 0)

    four16_vram = sprite_vram()
    set_pattern(four16_vram, 0, {0: 0xF0})
    for entry, x in enumerate((0x00, 0x20, 0x40, 0x60)):
        set_sat(four16_vram, entry, 0xFF, x, 0x00, 0x00)
    set_sat(four16_vram, 4, SAT_TERMINATOR, 0, 0, 0)

    four_vram = sprite_vram()
    set_pattern(four_vram, 0, {0: 0xF0})
    for entry, x in enumerate((0x00, 0x20, 0x40, 0x60)):
        set_sat(four_vram, entry, 0xFF, x, 0x00, 0x00)
    set_sat(four_vram, 4, SAT_TERMINATOR, 0, 0, 0)

    return {
        "schema": SCHEMA,
        "kind": SPRITE_ORACLE_KIND,
        "oracle": "tools/vdp_oracle.py",
        "source_sha256": digest(Path(__file__).read_bytes()),
        "source_citation": (
            "TI TMS9918A/TMS9928A/TMS9929A Video Display Processors Data Manual, "
            "November 1982: sprite attribute table layout, signed Y offset, X and "
            "early-clock placement, 8x8/16x16 and magnification geometry, $D0 "
            "termination and per-pixel sprite priority over Graphics I."
        ),
        "derivation": (
            "Pixels are computed by an independent Python model of the documented "
            "sprite rules composited over the independent Graphics I model. The "
            "SAT base is R5 low seven bits shifted seven; the sprite pattern base "
            "is R6 low three bits shifted eleven. Stored Y is signed plus one, so "
            "$FF places an 8x8 sprite on line zero and $FE hides its top row. X is "
            "raw with an early-clock left shift of 32 when the color byte high bit "
            "is set. A 16x16 sprite reads column-major quadrants (top-left, "
            "bottom-left, top-right, bottom-right) from the pattern name with its "
            "low two bits ignored. Magnification expands each set pattern bit to a "
            "2x2 block. Only $D0 terminates the scan; $C0 hides only its own "
            "sprite. The four lowest-index qualifying sprites draw on a line, and "
            "the lowest index wins where they overlap. A fifth qualifying sprite "
            "sets 5S with FS holding its index while F is clear, and it is not "
            "drawn. NMI is the F && IE level, so 5S never asserts it. A non-zero "
            "sprite color replaces the background pixel and a transparent sprite "
            "pixel leaves the background unchanged. The C renderer and emulator "
            "captures are not inputs to this model."
        ),
        "status_facts": {
            **sprite_fifth_facts(sprite_registers(), five_vram),
            "collision_line": sprite_collision_line(
                sprite_registers(), collision_zero_vram),
            "collision_visible_area_control_line": sprite_collision_line(
                sprite_registers(0x43), collision_visible_control_vram),
            "fifth_not_colliding_line": sprite_collision_line(
                sprite_registers(), fifth_collide_vram),
            "fifth_collide_control_line": sprite_collision_line(
                sprite_registers(), fifth_collide_control_vram),
            "post_d0_not_colliding_line": sprite_collision_line(
                sprite_registers(), post_d0_vram),
            "edge_touching_collision_line": sprite_collision_line(
                sprite_registers(), edge_vram),
            "collision_visible_area_policy": (
                "Collision occupancy is tested only for visible pixels x 0..255 "
                "inside the 256x192 active area; pattern bits outside it neither "
                "set nor read occupancy. This is a declared project policy that "
                "a hardware check can replace."
            ),
            "edge_cases": {
                "eight_by_eight_five_line": sprite_fifth_facts(
                    sprite_registers(), five_vram)["five_sprite_line"],
                "sixteen_by_sixteen_five_line": sprite_fifth_facts(
                    sprite_registers(0x42), five16_vram)["five_sprite_line"],
                "magnified_five_line": sprite_fifth_facts(
                    sprite_registers(0x41), five_vram)["five_sprite_line"],
                "four_eight_by_eight_line": sprite_fifth_facts(
                    sprite_registers(), four_vram)["five_sprite_line"],
                "four_sixteen_by_sixteen_line": sprite_fifth_facts(
                    sprite_registers(0x42), four16_vram)["five_sprite_line"],
                "four_magnified_line": sprite_fifth_facts(
                    sprite_registers(0x41), four_vram)["five_sprite_line"],
                "empty_table": {
                    "five_sprite_line": sprite_fifth_facts(
                        sprite_registers(), empty_vram)["five_sprite_line"],
                    "collision_line": sprite_collision_line(
                        sprite_registers(), empty_vram),
                },
                "display_off": {
                    "five_sprite_line": sprite_fifth_facts(
                        sprite_registers(0x00), five_vram)["five_sprite_line"],
                    "collision_line": sprite_collision_line(
                        sprite_registers(0x00), five_vram),
                },
                "f_clear_condition": {
                    "f_clear_five_sprite_line": sprite_fifth_facts(
                        sprite_registers(), five_vram, f_clear=True)["five_sprite_line"],
                    "f_set_five_sprite_line": sprite_fifth_facts(
                        sprite_registers(), five_vram, f_clear=False)["five_sprite_line"],
                },
                "five_sprite_nmi": sprite_fifth_facts(
                    sprite_registers(), five_vram)["five_sprite_nmi"],
            },
        },
        "cases": {
            "single_8x8": sprite_scene_record(
                "One 8x8 sprite at stored Y $10 and X $20 with pattern row zero "
                "$80 and color 10 over a transparent Graphics I background; entry "
                "one is the $D0 terminator.",
                sprite_registers(),
                single_vram,
                [0, 17, 24],
            ),
            "d0_terminator": sprite_scene_record(
                "An empty sprite table whose first Y byte is $D0; no sprite draws "
                "and every background pixel is the backdrop index four.",
                sprite_registers(),
                empty_vram,
                [0, 17],
            ),
            "y_boundaries": sprite_scene_record(
                "Nine SAT entries covering Y $00, $01, $FF, $FE, $F8, $F7, $C0 and "
                "$D1 before a $D0 terminator; each visible sprite is a one-pixel "
                "vertical bar at a distinct X, so Y $00 starts on line 1, Y $01 on "
                "line 2, Y $FF on line 0, Y $FE hides its top row and shows lines "
                "0-6, Y $F8 shows only line 0, and Y $F7, $C0 and $D1 draw nothing.",
                sprite_registers(),
                y_vram,
                [0, 1, 2, 7, 8, 9],
            ),
            "x_edges": sprite_scene_record(
                "Two 8x8 sprites on line 17 at X 0 and X 255; each draws its "
                "leftmost pattern bit at the exact left and right edge.",
                sprite_registers(),
                x_vram,
                [17],
            ),
            "early_clock": sprite_scene_record(
                "Early clock at X 0 shifts the sprite 32 pixels off-screen left; "
                "early clock at X 32 shifts it back to start at x 0.",
                sprite_registers(),
                ec_vram,
                [33, 49],
            ),
            "sixteen_by_sixteen": sprite_scene_record(
                "A 16x16 sprite with an asymmetric pattern and a name whose low "
                "two bits are ignored; TL, BL, TR and BR occupy the column-major "
                "quadrants at the documented offsets.",
                sprite_registers(0x42),
                s16_vram,
                [17, 25],
            ),
            "magnified": sprite_scene_record(
                "An 8x8 magnified sprite; each set pattern bit expands to an exact "
                "2x2 block over 16 screen lines.",
                sprite_registers(0x41),
                mag_vram,
                [17, 18, 19, 32, 33],
            ),
            "magnified_16x16": sprite_scene_record(
                "A 16x16 magnified sprite; each quadrant bit expands to a 2x2 "
                "block, so the sprite covers 32 by 32 pixels.",
                sprite_registers(0x43),
                mag16_vram,
                [17, 33, 48, 49],
            ),
            "priority_overlap": sprite_scene_record(
                "Two overlapping 8x8 sprites with colors 10 and 12; the lower SAT "
                "index wins every overlapping pixel and the higher index shows "
                "only where the first is transparent.",
                sprite_registers(),
                prio_vram,
                [17],
            ),
            "edge_touching": sprite_scene_record(
                "Two 8x8 sprites at X 0 and X 8 with full pattern rows; they touch "
                "at adjacent pixels 7 and 8 but do not merge.",
                sprite_registers(),
                edge_vram,
                [17],
            ),
            "c0_not_terminator": sprite_scene_record(
                "A $C0 first entry followed by a visible $10 entry and a $D0 "
                "terminator; $C0 hides only its own sprite, so the second entry "
                "still draws.",
                sprite_registers(),
                c0_vram,
                [17],
            ),
            "empty_table": sprite_scene_record(
                "A $D0 first entry with no visible sprite; every pixel is the "
                "backdrop index four.",
                sprite_registers(),
                empty_vram,
                [0, 17],
            ),
            "entry_31": sprite_scene_record(
                "Entries 0 through 30 are $C0 and entry 31 is a visible $10 sprite; "
                "the scan reaches entry 31 and draws it.",
                sprite_registers(),
                e31_vram,
                [17],
            ),
            "five_sprite": sprite_scene_record(
                "Five 8x8 sprites on line zero at X 0, 32, 64, 96 and 128 with "
                "pattern row $F0; the first four store colors 10 through 13 and "
                "draw, and the fifth stores color 14 but is suppressed, so 5S "
                "would set with FS four and x 128 through 131 stay backdrop.",
                sprite_registers(),
                five_vram,
                [0],
            ),
            "collision_color_zero": sprite_scene_record(
                "Two overlapping 8x8 sprites at Y $FF and X 0 with pattern row "
                "$F0; entry zero is color zero and entry one is color five, so "
                "collision sets C on line zero even though the color-zero sprite "
                "draws no pixels.",
                sprite_registers(),
                collision_zero_vram,
                [0],
            ),
            "collision_visible_area": sprite_scene_record(
                "Two 16x16 magnified sprites at X 255 share only right-half "
                "pattern bits at x 271 and 272, outside the visible area, so no "
                "sprite pixel draws and collision occupancy never reads them.",
                sprite_registers(0x43),
                collision_visible_vram,
                [0],
            ),
            "collision_visible_area_control": sprite_scene_record(
                "The visible-area positive control: the same two 16x16 magnified "
                "sprites moved to X 240, where their left-half pattern bits overlap "
                "at x 240 through 255, so collision sets C on line zero.",
                sprite_registers(0x43),
                collision_visible_control_vram,
                [0],
            ),
            "fifth_collide_excluded": sprite_scene_record(
                "Four displayed 8x8 sprites at X 0, 32, 64 and 96 plus a suppressed "
                "fifth at X 0 with a non-zero color that overlaps entry zero; the "
                "fifth is not drawn and never sets collision occupancy, so C stays "
                "clear on line zero.",
                sprite_registers(),
                fifth_collide_vram,
                [0],
            ),
            "fifth_collide_control": sprite_scene_record(
                "The fifth-exclusion control: the overlapping pair is both "
                "displayed, so their shared pattern bits set C on line zero.",
                sprite_registers(),
                fifth_collide_control_vram,
                [0],
            ),
            "post_d0_excluded": sprite_scene_record(
                "Entry one is the $D0 terminator and entry two is a visible sprite "
                "after it; the post-terminator entry never draws and never sets "
                "collision occupancy, so C stays clear.",
                sprite_registers(),
                post_d0_vram,
                [0],
            ),
        },
    }


def sprite_stress_scene(display_on: bool, terminator: bool,
                        mode_bits: int = 0x00) -> tuple[dict[int, int], list[int]]:
    """Documented Phase 9 workload: Graphics I tables with a fixed 32-entry SAT."""
    vram = [0] * VRAM_SIZE
    for index in range(8):
        vram[index] = 0xF0  # Pattern zero: foreground in the left four pixels.
    vram[0x3FC0] = 0x24  # Color byte: foreground 2, background 4.
    if terminator:
        vram[0x1B00] = SAT_TERMINATOR
    else:
        for entry in range(SAT_ENTRIES):
            vram[0x1B00 + entry * 4] = 0x10  # A present sprite Y with no $D0.
    registers = {
        0: 0x00,  # External video off.
        1: (0x40 if display_on else 0x00) | mode_bits,  # Display bit 6, mode bits.
        2: 0x16,  # Name base $1800.
        3: 0xFF,  # Color base $3FC0.
        4: 0x08,  # Pattern base $0000.
        5: 0xB6,  # SAT base $1B00.
        6: 0x00,
        7: 0x04,  # Backdrop index four.
    }
    return registers, vram


def sat_scan_entries(registers: dict[int, int], vram: list[int]) -> int:
    """SAT Y-byte reads in one per-line prepass, including the terminator read."""
    sat_base = ((registers.get(5, 0) & SAT_BASE_MASK) << 7) & ADDRESS_MASK
    entries = 0
    for entry in range(SAT_ENTRIES):
        entries += 1
        if vram[wrap(sat_base + entry * 4)] == SAT_TERMINATOR:
            break
    return entries


def empty_work_counters() -> dict[str, int]:
    return {
        "sat_scans": 0,
        "sprite_pattern_bytes": 0,
        "occupancy_tests": 0,
        "background_samples": 0,
        "composite_slots": 0,
    }


def sprite_work_counts(registers: dict[int, int],
                       vram: list[int]) -> tuple[int, int]:
    """Sprite pattern bytes and occupancy tests for one complete field."""
    if (registers.get(1, 0) & 0x40) == 0:
        return (0, 0)
    is_16, mag = sprite_geometry(registers)
    height = SPRITE_LARGE if is_16 else SPRITE_SMALL
    base = ((registers.get(6, 0) & PATTERN_BASE_MASK) << 11) & ADDRESS_MASK
    pattern_bytes = 0
    occupancy = 0
    for line in range(ACTIVE_LINES):
        drawn = 0
        for _entry, y, x_byte, name, color_byte in sprite_entries(registers, vram):
            top = sprite_top(y)
            if not (top <= line < top + height * mag):
                continue
            if drawn >= SPRITE_DRAW_LIMIT:
                continue
            drawn += 1
            row = (line - top) // mag
            pattern = (name & 0xFC) if is_16 else name
            bytes_read = [vram[wrap(base + pattern * 8 + row)]]
            if is_16:
                bytes_read.append(vram[wrap(base + pattern * 8 + 16 + row)])
            pattern_bytes += len(bytes_read)
            x0 = x_byte - (SPRITE_EARLY_CLOCK if color_byte & 0x80 else 0)
            for side, pattern_byte in enumerate(bytes_read):
                for bit in range(8):
                    if not (pattern_byte & (0x80 >> bit)):
                        continue
                    for mx in range(mag):
                        x = x0 + (side * 8 + bit) * mag + mx
                        if 0 <= x < WIDTH:
                            occupancy += 1
    return (pattern_bytes, occupancy)


def work_counts(registers: dict[int, int], vram: list[int]) -> dict[str, int]:
    """Normal per-line-prepass work for one complete field."""
    if (registers.get(1, 0) & 0x40) == 0:
        return empty_work_counters()
    if mode_name(registers) == "text":
        # Text has no sprite prepass and samples no pattern on its borders.
        return {
            **empty_work_counters(),
            "background_samples": ACTIVE_LINES * TEXT_ACTIVE_DOTS,
            "composite_slots": ACTIVE_LINES * ACTIVE_DOTS,
        }
    pattern_bytes, occupancy = sprite_work_counts(registers, vram)
    return {
        "sat_scans": sat_scan_entries(registers, vram) * ACTIVE_LINES,
        "sprite_pattern_bytes": pattern_bytes,
        "occupancy_tests": occupancy,
        "background_samples": ACTIVE_LINES * ACTIVE_DOTS,
        "composite_slots": ACTIVE_LINES * ACTIVE_DOTS,
    }


def naive_work_counts(registers: dict[int, int], vram: list[int]) -> dict[str, int]:
    """Must-fail per-pixel control: a SAT scan at every active display pixel."""
    if (registers.get(1, 0) & 0x40) == 0:
        return empty_work_counters()
    return {
        "sat_scans": sat_scan_entries(registers, vram) * ACTIVE_LINES * ACTIVE_DOTS,
        "sprite_pattern_bytes": 0,
        "occupancy_tests": 0,
        "background_samples": ACTIVE_LINES * ACTIVE_DOTS,
        "composite_slots": ACTIVE_LINES * ACTIVE_DOTS,
    }


def work_total(counters: dict[str, int]) -> int:
    return sum(counters.values())


def work_case_record(description: str, registers: dict[int, int], vram: list[int],
                     counters: dict[str, int]) -> dict:
    return {
        "description": description,
        "registers": {f"r{index}": registers.get(index, 0) for index in range(8)},
        "vram_writes": sparse_vram_writes(vram),
        "counters": counters,
        "total": work_total(counters),
    }


def build_sprite_stress_manifest() -> dict:
    normal_registers, normal_vram = sprite_stress_scene(True, False)
    off_registers, off_vram = sprite_stress_scene(False, False)
    terminator_registers, terminator_vram = sprite_stress_scene(True, True)
    normal = work_counts(normal_registers, normal_vram)
    display_off = work_counts(off_registers, off_vram)
    terminator = work_counts(terminator_registers, terminator_vram)
    naive = naive_work_counts(normal_registers, normal_vram)
    text_registers, text_vram = sprite_stress_scene(True, False, 0x10)
    multicolor_registers, multicolor_vram = sprite_stress_scene(True, False, 0x08)
    normal_total = work_total(normal)
    naive_total = work_total(naive)
    return {
        "schema": SCHEMA,
        "kind": SPRITE_STRESS_KIND,
        "oracle": "tools/vdp_oracle.py",
        "source_sha256": digest(Path(__file__).read_bytes()),
        "source_citation": (
            "TI TMS9918A/TMS9928A/TMS9929A Video Display Processors Data Manual, "
            "November 1982: SAT layout and $D0 terminator, active display geometry "
            "and the per-line sprite scan."
        ),
        "counter_schema": {
            "sat_scans": (
                "One per SAT Y-byte read in the per-active-line prepass, including "
                "the terminator read and every one of 32 reads when no $D0 appears."
            ),
            "sprite_pattern_bytes": (
                "One per sprite pattern byte read for each drawn sprite line: one "
                "for an 8x8 sprite and two for a 16x16 sprite."
            ),
            "occupancy_tests": (
                "One per visible set sprite pattern pixel tested for occupancy, "
                "including each magnified sub-pixel."
            ),
            "background_samples": (
                "One per active display pixel where the latched mode's sampler "
                "runs: every active pixel in Graphics I, Graphics II and "
                "Multicolor, and the 240 pattern pixels of each Text line, none "
                "on its borders."
            ),
            "composite_slots": (
                "One per active display pixel while display is enabled, independent "
                "of the latched mode."
            ),
            "total": "The sum of the five named counters.",
        },
        "counter_definitions": {
            "active_display": (
                f"{ACTIVE_LINES} active lines times {ACTIVE_DOTS} active dots per field."
            ),
            "terminator": (
                "The prepass counts the $D0 read itself and stops; a missing $D0 "
                "counts all 32 entries."
            ),
            "display_off": (
                "Every counter is zero when R1 bit 6 is clear; the field still "
                "publishes a supported backdrop frame."
            ),
            "composite": (
                "A composite slot is counted for every active display pixel while "
                "display is enabled; a non-zero sprite color replaces the sampled "
                "background pixel and a transparent sprite pixel leaves it unchanged."
            ),
        },
        "workload": {
            "active_lines": ACTIVE_LINES,
            "active_dots": ACTIVE_DOTS,
            "sat_entries": SAT_ENTRIES,
            "sat_terminator": "d0",
            "sat_base": "1b00",
            "display_enable_bit": "r1 bit 6",
        },
        "cases": {
            "normal": work_case_record(
                "Graphics I, display enabled, 32 SAT entries with no $D0 "
                "terminator; the first four entries draw on each of lines 17 "
                "through 24 and the field publishes.",
                normal_registers, normal_vram, normal),
            "display_off": work_case_record(
                "The normal tables with R1 bit 6 clear; every counter is zero and "
                "the backdrop field publishes.",
                off_registers, off_vram, display_off),
            "terminator": work_case_record(
                "Graphics I, display enabled, SAT first Y byte $D0; the prepass "
                "counts the terminator read and stops.",
                terminator_registers, terminator_vram, terminator),
            "text": work_case_record(
                "The normal tables in Text mode; no SAT is scanned, the borders "
                "sample no pattern and every active pixel takes a composite slot.",
                text_registers, text_vram,
                work_counts(text_registers, text_vram)),
            "multicolor": work_case_record(
                "The normal tables in Multicolor mode; the sprite work matches "
                "Graphics I.",
                multicolor_registers, multicolor_vram,
                work_counts(multicolor_registers, multicolor_vram)),
        },
        "naive": {
            "description": (
                "Test-only per-pixel control: skips the per-line SAT prepass and "
                "scans up to 32 SAT entries at every active display pixel, "
                "including the terminator read, without changing rendered pixels."
            ),
            "counters": naive,
            "total": naive_total,
        },
        "naive_margin": NAIVE_MARGIN,
        "phase10_delta": {
            "description": (
                "Phase 10 deliberately re-froze this manifest because Graphics I "
                "sprite drawing, fifth-sprite status and collision entered the "
                "counted path. The five-counter schema and the recipe are "
                "unchanged; only the two previously-zero sprite counters move. "
                "This delta is recorded, not loosened, widened or replaced."
            ),
            "sprite_pattern_bytes": {"before": 0, "after": 32},
            "occupancy_tests": {"before": 0, "after": 128},
            "total": {"before": 104448, "after": 104608},
            "delta": 160,
            "naive_total": 1671168,
            "naive_ratio": 15.975,
            "naive_margin": NAIVE_MARGIN,
        },
        "derivation": (
            "Counts are derived from the documented counter rules and this recipe "
            "alone, never from the C renderer. Each active field has "
            f"{ACTIVE_LINES} lines and {ACTIVE_DOTS} dots, so background_samples and "
            f"composite_slots are {ACTIVE_LINES * ACTIVE_DOTS} when display is "
            f"enabled. The normal SAT has no $D0, so each line reads all "
            f"{SAT_ENTRIES} entries: {SAT_ENTRIES} times {ACTIVE_LINES} equals "
            f"{SAT_ENTRIES * ACTIVE_LINES} sat_scans. Each of the {SAT_ENTRIES} "
            "entries stores Y $10 with a zero X, name and color byte, so the four "
            "lowest-index entries draw on each of lines 17 through 24: 4 sprites "
            "times 8 lines equals 32 sprite_pattern_bytes, and the pattern row $F0 "
            "sets four bits per sprite-line, so 4 bits times 4 sprites times 8 lines "
            "equals 128 occupancy_tests. The sprite delta is 32 plus 128 equals 160, "
            "so the normal total rises from 104448 to 104608. The terminator case "
            f"reads one entry per line: {ACTIVE_LINES} sat_scans. The display-off "
            "case reads no SAT and samples no pixels, so every counter is zero. The "
            "naive control scans all 32 entries at every active display pixel: "
            f"{SAT_ENTRIES} times {ACTIVE_LINES * ACTIVE_DOTS} equals "
            f"{SAT_ENTRIES * ACTIVE_LINES * ACTIVE_DOTS} sat_scans, which is exactly "
            "the naive total minus its background and composite counters. The frozen "
            f"margin is {NAIVE_MARGIN} times the normal total; the naive total is "
            f"{int(naive_total * 1000 / normal_total) / 1000:.3f} times the normal "
            f"total {normal_total}."
        ),
    }


def build_manifest_for_kind(kind: str) -> dict:
    if kind == GRAPHICS_I_KIND:
        return build_graphics_i_manifest()
    if kind == GRAPHICS_II_KIND:
        return build_graphics_ii_manifest()
    if kind == SPRITE_STRESS_KIND:
        return build_sprite_stress_manifest()
    if kind == SPRITE_ORACLE_KIND:
        return build_sprite_oracle_manifest()
    raise ValueError(f"unknown manifest kind: {kind!r}")


def canonical_bytes(manifest: dict) -> bytes:
    return (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode("utf-8")


def first_differing_case(existing: object, expected: dict) -> str:
    existing_cases = existing.get("cases", {}) if isinstance(existing, dict) else {}
    expected_cases = expected.get("cases", {})
    for name in expected_cases:
        if existing_cases.get(name) != expected_cases[name]:
            return name
    for key in expected:
        if key != "cases" and (not isinstance(existing, dict) or existing.get(key) != expected[key]):
            return key
    return "<unknown>"


def emit(path: Path, kind: str) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(canonical_bytes(build_manifest_for_kind(kind)))
    print(f"wrote {path}")
    return 0


def check(path: Path) -> int:
    try:
        actual = path.read_bytes()
    except OSError as error:
        print(f"vdp oracle manifest mismatch: could not read {path}: {error}",
              file=sys.stderr)
        return 1
    try:
        existing = json.loads(actual)
    except (ValueError, UnicodeDecodeError) as error:
        print(f"vdp oracle manifest mismatch: {path} is not valid JSON: {error}",
              file=sys.stderr)
        return 1
    kind = existing.get("kind", GRAPHICS_I_KIND) if isinstance(existing, dict) else GRAPHICS_I_KIND
    try:
        canonical = canonical_bytes(build_manifest_for_kind(kind))
    except ValueError as error:
        print(f"vdp oracle manifest mismatch: {path}: {error}", file=sys.stderr)
        return 1
    if actual == canonical:
        print(f"vdp oracle manifest verified: {path}")
        return 0
    name = first_differing_case(existing, json.loads(canonical))
    print(f"vdp oracle manifest mismatch in case {name!r}: {path}", file=sys.stderr)
    return 1


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--emit", type=Path, metavar="PATH",
                      help="write the canonical frozen manifest")
    mode.add_argument("--check", type=Path, metavar="PATH",
                      help="recompute the manifest and compare it byte-for-byte")
    parser.add_argument("--kind", choices=(GRAPHICS_I_KIND, GRAPHICS_II_KIND,
                                           SPRITE_STRESS_KIND, SPRITE_ORACLE_KIND),
                        default=GRAPHICS_I_KIND,
                        help="manifest kind to emit (--check dispatches on the file kind)")
    args = parser.parse_args()
    if args.emit is not None:
        return emit(args.emit, args.kind)
    return check(args.check)


if __name__ == "__main__":
    raise SystemExit(main())

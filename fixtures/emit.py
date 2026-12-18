#!/usr/bin/env python3
"""Emit original, deterministic ColecoLoco diagnostic boot fixtures."""

from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import platform


class Assembler:
    def __init__(self, origin: int, image: bytearray) -> None:
        self.origin = origin
        self.image = image
        self.pc = origin
        self.labels: dict[str, int] = {}
        self.fixups: list[tuple[int, str]] = []

    def label(self, name: str) -> None:
        if name in self.labels:
            raise ValueError(f"duplicate label: {name}")
        self.labels[name] = self.pc

    def emit(self, *values: int) -> None:
        for value in values:
            self.image[self.pc - self.origin] = value & 0xFF
            self.pc += 1

    def jp(self, label: str) -> None:
        self.emit(0xC3, 0, 0)
        self.fixups.append((self.pc - self.origin - 2, label))

    def jp_nz(self, label: str) -> None:
        self.emit(0xC2, 0, 0)
        self.fixups.append((self.pc - self.origin - 2, label))

    def jp_z(self, label: str) -> None:
        self.emit(0xCA, 0, 0)
        self.fixups.append((self.pc - self.origin - 2, label))

    def call(self, label: str) -> None:
        self.emit(0xCD, 0, 0)
        self.fixups.append((self.pc - self.origin - 2, label))

    def ld_hl_label(self, label: str) -> None:
        self.emit(0x21, 0, 0)
        self.fixups.append((self.pc - self.origin - 2, label))

    def resolve(self) -> None:
        for offset, name in self.fixups:
            target = self.labels[name]
            self.image[offset] = target & 0xFF
            self.image[offset + 1] = (target >> 8) & 0xFF


def digest(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def emit_fixtures() -> tuple[bytes, bytes]:
    shim = bytearray(8192)
    shim[:3] = bytes((0xC3, 0x00, 0x80))  # JP $8000 at the reset vector.
    shim[0x66:0x69] = bytes((0xC3, 0x00, 0x60))  # JP $6000 at the NMI vector.

    cart = bytearray(((index * 37 + 0x5A) & 0xFF) for index in range(32768))
    assembler = Assembler(0x8000, cart)
    assembler.pc = 0x8000
    assembler.jp("diagnostic_entry")
    assembler.pc = 0x8010
    assembler.label("diagnostic_entry")
    assembler.emit(0xF3)  # DI
    assembler.emit(0x3E, 0x37)  # LD A,$37
    assembler.emit(0x32, 0x80, 0x60)  # LD ($6080),A
    assembler.emit(0x3E, 0xC4)  # LD A,$C4
    assembler.emit(0x32, 0x81, 0x7C)  # LD ($7C81),A (mirrored RAM offset $081)
    assembler.emit(0x3A, 0x80, 0x64)  # LD A,($6480), reading the $6080 mirror
    assembler.emit(0xEE, 0x5A)  # XOR $5A => $6D
    assembler.emit(0x32, 0x82, 0x60)  # LD ($6082),A
    assembler.emit(0x3E, 0xA5)  # LD A,$A5
    assembler.emit(0x32, 0xFF, 0x60)  # LD ($60FF),A, host completion marker last
    assembler.emit(0x76)  # HALT
    assembler.resolve()
    return bytes(shim), bytes(cart)


def emit_boot_firmware(marker: int) -> bytes:
    """Emit an original reset image that validates a flat header and jumps through its entry."""
    image = bytearray(8192)
    assembler = Assembler(0, image)
    assembler.emit(0xF3)  # DI; this polling guest does not use maskable interrupts.
    assembler.emit(0x31, 0xF0, 0x73)  # LD SP,$73F0

    # Explicitly clear VDP register 1's interrupt-enable bit; DI does not mask NMI.
    assembler.emit(0x3E, 0x00, 0xD3, 0xA1)
    assembler.emit(0x3E, 0x81, 0xD3, 0xA1)
    assembler.emit(0x3E, marker, 0x32, 0x00, 0x60)  # Firmware identity at $6000.
    assembler.emit(0x3A, 0x01, 0x60, 0x3C, 0x32, 0x01, 0x60)  # Startup count.
    assembler.call("stack_probe")
    assembler.emit(0x21, 0xF0, 0x73, 0xE5)  # Push $73F0 after RET to verify the restored stack.
    assembler.emit(0x3A, 0xEE, 0x73, 0x32, 0x06, 0x60)  # Read low stack byte at $73EE.
    assembler.emit(0x3A, 0xEF, 0x73, 0x32, 0x07, 0x60)  # Read high stack byte at $73EF.
    assembler.emit(0xE1)  # POP HL restores SP to $73F0.
    assembler.emit(0x3E, 0xC3, 0x32, 0x03, 0x60)  # Post-return marker.

    assembler.emit(0x3A, 0x00, 0x80, 0xFE, 0x55)
    assembler.jp_nz("bad_signature")
    assembler.emit(0x3A, 0x01, 0x80, 0xFE, 0xAA)
    assembler.jp_nz("bad_signature")
    assembler.emit(0x2A, 0x0A, 0x80, 0xCB, 0x7C)  # LD HL,($800A); BIT 7,H.
    assembler.jp_z("bad_pointer")
    assembler.emit(0xE9)  # JP (HL): transfer only through a validated $8000-$FFFF pointer.

    assembler.label("stack_probe")
    assembler.emit(0xC9)  # RET; CALL/RET must restore the RAM stack to $73F0.
    assembler.label("bad_signature")
    assembler.emit(0x3E, 0xE1, 0x32, 0x04, 0x60)
    assembler.jp("failure_loop")
    assembler.label("bad_pointer")
    assembler.emit(0x3E, 0xE2, 0x32, 0x04, 0x60)
    assembler.label("failure_loop")
    assembler.jp("failure_loop")
    assembler.resolve()
    return bytes(image)


def emit_boot_cartridge(entry: int, marker: int, *, signature: bytes = b"\x55\xAA",
                        pointer: int | None = None, loop_entry: bool = False) -> bytes:
    """Emit a 32 KiB flat cart whose header alone selects its non-default entry."""
    image = bytearray(32768)
    target = entry if pointer is None else pointer
    image[0:3] = signature + b"\x76"  # Header bytes are data; direct $8000 entry halts.
    image[0x0A] = target & 0xFF
    image[0x0B] = (target >> 8) & 0xFF
    offset = entry - 0x8000
    if loop_entry:
        image[offset:offset + 3] = bytes((0xC3, entry & 0xFF, (entry >> 8) & 0xFF))
    else:
        image[offset:offset + 8] = bytes((
            0x3E, marker, 0x32, 0x02, 0x60,
            0x3E, 0xA5, 0x32,
        ))
        image[offset + 8:offset + 12] = bytes((0xFF, 0x60, 0x76, 0x00))
    return bytes(image)


def emit_sized_cartridge(size: int) -> bytes:
    """Emit an original guest of exactly one admitted non-maximum cartridge size."""
    if size not in (8192, 16384, 24576):
        raise ValueError("sized cartridge fixtures cover 8192, 16384 and 24576 bytes")
    image = bytearray((index * 37 + (size >> 8) + 0x5A) & 0xFF for index in range(size))
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8000
    assembler.jp("sized_entry")
    assembler.pc = 0x8010
    assembler.label("sized_entry")
    assembler.emit(0xF3)  # DI
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF

    def load_a(address: int) -> None:
        assembler.emit(0x3A, address & 0xFF, address >> 8)

    def store_a(address: int) -> None:
        assembler.emit(0x32, address & 0xFF, address >> 8)

    load_a(0x8000)  # First admitted byte, the JP opcode.
    store_a(0x6080)
    load_a(0x8000 + size - 1)  # Last byte inside the stored extent.
    store_a(0x6081)
    load_a(0x8000 + size)  # First address above the stored extent.
    store_a(0x6082)
    if size == 24576:
        load_a(0xDFFF)  # Last byte of the declared 24 KiB mapping.
        store_a(0x6083)
        load_a(0xE000)  # Start of the unmapped high half.
        store_a(0x6084)
        load_a(0xFFFF)  # Final address of the 16-bit window.
        store_a(0x6085)
    assembler.emit(0x3E, 0xA5)
    store_a(0x60FF)  # Host completion marker last.
    assembler.emit(0x76)  # HALT
    assembler.resolve()
    return bytes(image)


def emit_megacart_cartridge() -> bytes:
    """Emit an original 64 KiB MegaCart guest: three filled banks and a fixed code bank."""
    banks = [bytearray((value,)) * 16384 for value in (0xA0, 0xA1, 0xA2)]
    for number, bank in enumerate(banks):
        bank[0x3000] = 0xB0 + number  # Position marker: $F000 while this bank is selected.
    banked = b"".join(bytes(bank) for bank in banks)
    fixed = bytearray(b"\xFF" * 16384)
    fixed[0x3000] = 0xB3  # Position marker at $B000.
    fixed[0x3FFF] = 0xC3  # Last fixed byte, $BFFF, just below the switchable window.
    fixed[0:2] = b"\x55\xAA"  # Harmless LD D,L and XOR D when the shim enters at $8000.
    fixed[2:5] = bytes((0xC3, 0x10, 0x80))  # JP $8010
    fixed[0x0A:0x0C] = b"\x10\x80"  # Normal-firmware entry pointer.
    assembler = Assembler(0x8000, fixed)
    assembler.pc = 0x8010

    def load_a(address: int) -> None:
        assembler.emit(0x3A, address & 0xFF, address >> 8)

    def store_a(address: int) -> None:
        assembler.emit(0x32, address & 0xFF, address >> 8)

    assembler.emit(0xF3)  # DI
    for offset, address in enumerate((0xC000, 0xFFC1, 0xC000, 0xFFC2, 0xC000, 0xFFC5, 0xFFC0)):
        load_a(address)
        store_a(0x6080 + offset)
    assembler.emit(0x3E, 0xFF)  # LD A,$FF
    store_a(0xFFC2)  # A write must not select a bank.
    load_a(0xC000)
    store_a(0x6087)
    load_a(0xFFC3)  # Select the last bank; the returned byte is not stored.
    load_a(0xC000)
    store_a(0x6088)
    load_a(0xFFC2)  # Select bank 2 for the window-start and offset reads.
    for offset, address in enumerate((0xB000, 0xBFFF, 0xF000)):
        load_a(address)
        store_a(0x6089 + offset)
    load_a(0xFFC1)
    for offset, address in enumerate((0xF000, 0xB000)):
        load_a(address)
        store_a(0x608C + offset)
    load_a(0xFFC2)  # Leave bank 2 selected for the host's reset check.
    for value in (0x40, 0x81, 0x04, 0x87):  # R1=$40 (display on, IE off); R7=$04.
        assembler.emit(0x3E, value, 0xD3, 0xA1)
    assembler.emit(0x3E, 0xA5)
    store_a(0x60FF)  # Host completion marker last.
    assembler.emit(0x76)  # HALT
    assembler.resolve()
    return banked + bytes(fixed)


def emit_adapter_refused_fixture() -> bytes:
    """Build a header-bearing guest that selects external video for the adapter diagnostic.

    The image boots through the validated $55AA/$800A normal-firmware route, sets
    R0=$01 (external video) and R1=$40 (Graphics I, display on), then halts. A refused field is
    expected; the guest exists only to exercise the adapter's refusal log.
    """
    cart = bytearray(32768)
    cart[0:2] = b"\x55\xAA"
    cart[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, cart)
    assembler.pc = 0x8100

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    write_register(0, 0x01)  # External video on.
    write_register(1, 0x40)  # Graphics I plus display on; VDP interrupt disabled.
    assembler.emit(0x76)  # HALT
    assembler.resolve()
    return bytes(cart)


def emit_bios_like_firmware(identity: int, *, refused: bool = False) -> bytes:
    """Emit an original BIOS-like startup model firmware (model test, not stock BIOS).

    The positive and no-NMI images validate the $55AA/$800A header and jump
    through it. They install a read-status NMI handler at the $0066 vector. The
    refused control sets R0=$01 and R1=$40 (external video) and loops without
    validating or entering a cart.
    """
    image = bytearray(8192)
    assembler = Assembler(0, image)
    assembler.pc = 0
    assembler.jp("main")
    if not refused:
        assembler.pc = 0x66
        assembler.jp("nmi_handler")
        assembler.pc = 0x100
        assembler.label("nmi_handler")
        assembler.emit(0xDB, 0xA1)              # IN A,($A1): acknowledge status.
        assembler.emit(0x32, 0x80, 0x60)        # LD ($6080),A
        assembler.emit(0x21, 0x81, 0x60)        # LD HL,$6081
        assembler.emit(0x34)                    # INC (HL)
        assembler.emit(0x20, 0x02)              # JR NZ,+2: skip the high byte.
        assembler.emit(0x23)                    # INC HL
        assembler.emit(0x34)                    # INC (HL)
        assembler.emit(0xED, 0x45)              # RETN
    assembler.pc = 0x200
    assembler.label("main")
    assembler.emit(0xF3)                        # DI
    assembler.emit(0x31, 0xF0, 0x73)            # LD SP,$73F0

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    write_register(1, 0x00)  # Clear VDP interrupt enable explicitly.
    if refused:
        write_register(0, 0x01)  # External video on.
        write_register(1, 0x40)  # Graphics I plus display on; VDP IE off.
        assembler.emit(0x3E, identity, 0x32, 0x00, 0x60)  # Firmware identity.
        assembler.label("loop")
        assembler.jp("loop")
        assembler.resolve()
        return bytes(image)

    write_register(1, 0xC0)  # 16 KiB VRAM selector plus display on; VDP IE off.
    assembler.emit(0x3E, identity, 0x32, 0x00, 0x60)  # Firmware identity.
    write_register(0, 0x00)
    write_register(2, 0x06)  # Name base $1800.
    write_register(3, 0xFF)  # Color base $3FC0.
    write_register(4, 0x00)  # Pattern base $0000.
    write_register(5, 0x36)  # Sprite attribute base $1B00.
    write_register(7, 0x00)

    # Documented Graphics I title: pattern 0 rows $F0 with color byte $24.
    set_vram_write_address(0x0000)
    for _ in range(8):
        assembler.emit(0x3E, 0xF0, 0xD3, 0xA0)
    set_vram_write_address(0x3FC0)
    assembler.emit(0x3E, 0x24, 0xD3, 0xA0)

    # Validate the header signature and the little-endian entry pointer.
    assembler.emit(0x3A, 0x00, 0x80, 0xFE, 0x55)
    assembler.jp_nz("bad_signature")
    assembler.emit(0x3A, 0x01, 0x80, 0xFE, 0xAA)
    assembler.jp_nz("bad_signature")
    assembler.emit(0x2A, 0x0A, 0x80, 0xCB, 0x7C)  # LD HL,($800A); BIT 7,H
    assembler.jp_z("bad_pointer")
    assembler.emit(0xE9)  # JP (HL)
    assembler.label("bad_signature")
    assembler.emit(0x3E, 0xE1, 0x32, 0x04, 0x60)
    assembler.jp("failure_loop")
    assembler.label("bad_pointer")
    assembler.emit(0x3E, 0xE2, 0x32, 0x04, 0x60)
    assembler.label("failure_loop")
    assembler.jp("failure_loop")
    assembler.resolve()
    return bytes(image)


def emit_bios_like_cart(*, signature: bytes = b"\x55\xAA", marker: int = 0xC7,
                        enable_nmi: bool = True) -> bytes:
    """Emit an original 32 KiB BIOS-like model cartridge for the startup regression."""
    image = bytearray(32768)
    image[0:3] = signature + b"\x76"
    image[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8100
    assembler.emit(0x3E, marker, 0x32, 0x02, 0x60)  # Entry marker.
    if enable_nmi:
        assembler.emit(0x3E, 0xE0, 0xD3, 0xA1)  # R1=$E0: IE on, display on, 16K.
        assembler.emit(0x3E, 0x81, 0xD3, 0xA1)
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Completion marker.
    assembler.label("loop")
    assembler.jp("loop")
    assembler.resolve()
    return bytes(image)


def emit_boot_fixtures() -> dict[str, bytes]:
    boot_a = emit_boot_cartridge(0x8120, 0x31)
    return {
        "firmware.bin": emit_boot_firmware(0xA1),
        "firmware-alt.bin": emit_boot_firmware(0xB2),
        "boot-a.bin": boot_a,
        "boot-b.bin": emit_boot_cartridge(0x8350, 0x62),
        "firmware-loop.bin": bytes((0xC3, 0x00, 0x00)) + bytes(8192 - 3),
        "boot-bad-signature.bin": emit_boot_cartridge(
            0x8120, 0x31, signature=b"\x00\xAA"),
        "boot-bad-pointer.bin": emit_boot_cartridge(0x8120, 0x31, pointer=0x7FFF),
        "boot-loop-entry.bin": emit_boot_cartridge(0x8120, 0x31, loop_entry=True),
    }


def emit_gem_grid_fixture(poll_counter_seed: int = 0) -> bytes:
    """Emit Gem Grid with an optional startup poll-counter seed."""
    if not 0 <= poll_counter_seed <= 0xFFFF:
        raise ValueError("Gem Grid poll-counter seed must fit in 16 bits")
    image = bytearray(32768)
    image[0:2] = b"\x55\xAA"
    image[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8100
    assembler.label("game_entry")
    assembler.emit(0xF3, 0x31, 0xF0, 0x73)  # DI; LD SP,$73F0
    for value in (0x3F, 0x84, 0x03, 0x9F):
        assembler.emit(0x3E, value, 0xD3, 0xE0)  # Reset-origin tone 52, initially muted.

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    write_register(0, 0x00)
    write_register(1, 0x00)  # Keep the display disabled until visible data is ready.
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(7, 0x00)

    patterns = bytearray(57 * 8)
    pattern_rows = {
        8: (0xFF, 0x81, 0xBD, 0xA5, 0xA5, 0xBD, 0x81, 0xFF),
        16: (0x7E, 0x42, 0x5A, 0x5A, 0x5A, 0x42, 0x7E, 0x00),
        24: (0x18, 0x3C, 0x7E, 0xFF, 0x7E, 0x3C, 0x18, 0x00),
        32: (0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81),
        40: (0x3C, 0x42, 0x81, 0x81, 0x81, 0x42, 0x3C, 0x00),
        41: (0x3C, 0x7E, 0xFF, 0xFF, 0xFF, 0x7E, 0x3C, 0x00),
        48: (0x03, 0x06, 0x0C, 0x98, 0xF0, 0x60, 0x40, 0x00),
        49: (0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81),
        56: (0x3C, 0x42, 0x99, 0xA5, 0xA5, 0x99, 0x42, 0x3C),
    }
    for pattern, rows in pattern_rows.items():
        patterns[pattern * 8:(pattern + 1) * 8] = bytes(rows)
    colors = bytes((0x21, 0xF1, 0xA1, 0x61, 0x81, 0x51, 0xE1, 0xC1))
    sprite_y = bytes((0xD0,))
    names = bytearray(32 * 24)

    def name_at(column: int, row: int, pattern: int) -> None:
        names[row * 32 + column] = pattern

    for row in range(5, 15):
        name_at(9, row, 8)
        name_at(22, row, 8)
    for column in range(9, 23):
        name_at(column, 5, 8)
        name_at(column, 14, 8)
    for column, row in ((13, 7), (13, 9), (16, 11)):
        name_at(column, row, 24)
    for column, row in ((15, 7), (14, 10), (19, 8)):
        name_at(column, row, 32)
    for column, pattern in ((12, 16), (14, 24), (15, 24), (16, 24), (19, 56)):
        name_at(column, 2, pattern)
    for column in (2, 3, 4):
        name_at(column, 2, 40)

    def write_block(address: int, label: str, count: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)
        assembler.ld_hl_label(label)
        assembler.emit(0x11, count & 0xFF, (count >> 8) & 0xFF)
        assembler.call("write_data")

    write_block(0x0000, "pattern_data", len(patterns))
    write_block(0x3FC0, "color_data", len(colors))
    write_block(0x1800, "name_data", len(names))
    write_block(0x1B00, "sprite_y_data", len(sprite_y))
    assembler.emit(0xAF, 0x21, 0x00, 0x61, 0x06, 0x0A)
    assembler.label("clear_game_state")
    assembler.emit(0x77, 0x23, 0x10, 0xFC)  # Clear $6100..$6109.
    assembler.emit(0x3E, 1, 0x32, 0x01, 0x61, 0x32, 0x02, 0x61)
    if poll_counter_seed != 0:
        assembler.emit(0x3E, poll_counter_seed & 0xFF, 0x32, 0x08, 0x61)
        assembler.emit(0x3E, poll_counter_seed >> 8, 0x32, 0x09, 0x61)
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Original completion marker after setup.
    write_register(1, 0x40)  # Display on, VDP interrupt disabled.

    def load_a(address: int) -> None:
        assembler.emit(0x3A, address & 0xFF, address >> 8)

    def store_a(address: int) -> None:
        assembler.emit(0x32, address & 0xFF, address >> 8)

    def compare(value: int) -> None:
        assembler.emit(0xFE, value)

    def write_literal_name(address: int, pattern: int) -> None:
        assembler.emit(0x21, address & 0xFF, address >> 8, 0x3E, pattern)
        assembler.call("write_name_cell")

    assembler.label("title_poll")
    assembler.emit(0xDB, 0xA1, 0xE6, 0x80)
    assembler.jp_z("title_poll")
    load_a(0x6108)
    assembler.emit(0x3C)
    store_a(0x6108)
    assembler.jp_nz("poll_count_ready")
    load_a(0x6109)
    assembler.emit(0x3C)
    store_a(0x6109)
    assembler.label("poll_count_ready")
    assembler.emit(0xAF, 0xD3, 0xC0, 0xDB, 0xE0)
    store_a(0x6113)
    assembler.emit(0x2F, 0xE6, 0x0F)
    store_a(0x6114)
    load_a(0x6113)
    assembler.emit(0x2F, 0xE6, 0x40)
    assembler.jp_z("fire_released")
    assembler.emit(0x3E, 0x01)
    assembler.jp("fire_sampled")
    assembler.label("fire_released")
    assembler.emit(0xAF)
    assembler.label("fire_sampled")
    store_a(0x6115)
    load_a(0x6100)
    assembler.emit(0xB7)
    assembler.jp_z("title_input")
    compare(0x01)
    assembler.jp_z("play_input")
    assembler.jp("terminal_input")

    assembler.label("title_input")
    load_a(0x6115)
    assembler.emit(0xB7)
    assembler.jp_z("store_input_history")
    load_a(0x6106)
    assembler.emit(0xB7)
    assembler.jp_nz("store_input_history")
    assembler.emit(0x3E, 0x01)
    store_a(0x6100)
    store_a(0x6107)
    assembler.call("render_start")
    assembler.call("update_volume")
    assembler.jp("store_input_history")

    assembler.label("play_input")
    load_a(0x6101)
    store_a(0x611A)
    load_a(0x6102)
    store_a(0x611B)
    load_a(0x6114)
    assembler.emit(0x47)  # B=current directions.
    load_a(0x6105)
    assembler.emit(0x2F, 0xA0, 0xE6, 0x0F)
    store_a(0x6116)
    load_a(0x6101)
    store_a(0x6118)
    load_a(0x6102)
    store_a(0x6119)
    for mask, label in ((0x01, "move_north"), (0x02, "move_east"),
                        (0x04, "move_south"), (0x08, "move_west")):
        load_a(0x6116)
        assembler.emit(0xE6, mask)
        assembler.jp_nz(label)
    assembler.jp("store_input_history")
    assembler.label("move_north")
    load_a(0x6119)
    compare(0x00)
    assembler.jp_z("move_blocked")
    assembler.emit(0x3D)
    store_a(0x6119)
    assembler.jp("evaluate_move")
    assembler.label("move_east")
    load_a(0x6118)
    compare(0x0B)
    assembler.jp_z("move_blocked")
    assembler.emit(0x3C)
    store_a(0x6118)
    assembler.jp("evaluate_move")
    assembler.label("move_south")
    load_a(0x6119)
    compare(0x07)
    assembler.jp_z("move_blocked")
    assembler.emit(0x3C)
    store_a(0x6119)
    assembler.jp("evaluate_move")
    assembler.label("move_west")
    load_a(0x6118)
    compare(0x00)
    assembler.jp_z("move_blocked")
    assembler.emit(0x3D)
    store_a(0x6118)

    assembler.label("evaluate_move")
    load_a(0x6118)
    store_a(0x6110)
    load_a(0x6119)
    store_a(0x6111)
    assembler.call("check_hazard")
    assembler.emit(0xB7)
    assembler.jp_nz("move_hazard")
    assembler.call("check_collectible")
    assembler.emit(0xB7)
    assembler.jp_z("move_plain")
    store_a(0x611C)
    load_a(0x6118)
    store_a(0x6101)
    load_a(0x6119)
    store_a(0x6102)
    load_a(0x6104)
    assembler.emit(0x47)
    load_a(0x611C)
    assembler.emit(0xB0)
    store_a(0x6104)
    load_a(0x6103)
    assembler.emit(0x3C)
    store_a(0x6103)
    assembler.emit(0x3E, 0x03)
    store_a(0x6107)
    load_a(0x6103)
    compare(0x03)
    assembler.jp_nz("move_render")
    assembler.emit(0x3E, 0x02)
    store_a(0x6100)
    assembler.emit(0x3E, 0x04)
    store_a(0x6107)
    assembler.jp("move_render")

    assembler.label("move_plain")
    load_a(0x6118)
    store_a(0x6101)
    load_a(0x6119)
    store_a(0x6102)
    assembler.emit(0x3E, 0x02)
    store_a(0x6107)
    assembler.jp("move_render")

    assembler.label("move_hazard")
    load_a(0x6118)
    store_a(0x6101)
    load_a(0x6119)
    store_a(0x6102)
    assembler.emit(0x3E, 0x03)
    store_a(0x6100)
    assembler.emit(0x3E, 0x05)
    store_a(0x6107)
    assembler.jp("move_render")

    assembler.label("move_blocked")
    assembler.emit(0x3E, 0x07)
    store_a(0x6107)
    assembler.jp("store_input_history")

    assembler.label("move_render")
    load_a(0x611A)
    store_a(0x6110)
    load_a(0x611B)
    store_a(0x6111)
    assembler.call("write_world_underlay")
    load_a(0x6100)
    compare(0x03)
    assembler.jp_z("move_terminal_render")
    load_a(0x6101)
    store_a(0x6110)
    load_a(0x6102)
    store_a(0x6111)
    assembler.emit(0x3E, 0x10)
    store_a(0x6112)
    assembler.call("write_scratch_cell")
    assembler.label("move_terminal_render")
    load_a(0x6107)
    compare(0x03)
    assembler.jp_z("move_render_pip")
    compare(0x04)
    assembler.jp_nz("move_render_mark")
    assembler.label("move_render_pip")
    assembler.call("write_score_pip")
    assembler.label("move_render_mark")
    load_a(0x6100)
    compare(0x02)
    assembler.jp_z("move_render_terminal_mark")
    compare(0x03)
    assembler.jp_nz("move_render_audio")
    assembler.label("move_render_terminal_mark")
    assembler.call("write_terminal_mark")
    assembler.label("move_render_audio")
    assembler.call("update_volume")
    assembler.jp("store_input_history")

    assembler.label("terminal_input")
    load_a(0x6115)
    assembler.emit(0xB7)
    assembler.jp_z("store_input_history")
    load_a(0x6106)
    assembler.emit(0xB7)
    assembler.jp_nz("store_input_history")
    assembler.emit(0x3E, 0x01)
    store_a(0x6100)
    store_a(0x6101)
    store_a(0x6102)
    assembler.emit(0xAF)
    store_a(0x6103)
    store_a(0x6104)
    assembler.emit(0x3E, 0x06)
    store_a(0x6107)
    assembler.call("render_restart")
    assembler.call("update_volume")
    assembler.jp("store_input_history")

    assembler.label("store_input_history")
    load_a(0x6114)
    store_a(0x6105)
    load_a(0x6115)
    store_a(0x6106)
    assembler.jp("title_poll")

    assembler.label("render_start")
    for address in (0x184C, 0x184E, 0x184F, 0x1850, 0x1853):
        write_literal_name(address, 0)
    assembler.emit(0x3E, 0x01)
    store_a(0x6110)
    store_a(0x6111)
    assembler.emit(0x3E, 0x10)
    store_a(0x6112)
    assembler.call("write_scratch_cell")
    assembler.emit(0xC9)

    assembler.label("render_restart")
    for address in (0x18ED, 0x192D, 0x1970):
        write_literal_name(address, 24)
    for address in (0x1842, 0x1843, 0x1844):
        write_literal_name(address, 40)
    write_literal_name(0x1850, 0)
    assembler.emit(0x3E, 0x01)
    store_a(0x6110)
    store_a(0x6111)
    assembler.emit(0x3E, 0x10)
    store_a(0x6112)
    assembler.call("write_scratch_cell")
    assembler.emit(0xC9)

    assembler.label("check_hazard")
    for x, y, next_label in ((5, 1, "hazard_two"), (4, 4, "hazard_three"),
                             (9, 2, "not_hazard")):
        load_a(0x6110)
        compare(x)
        assembler.jp_nz(next_label)
        load_a(0x6111)
        compare(y)
        if next_label == "not_hazard":
            assembler.jp_z("is_hazard")
        else:
            assembler.jp_z("is_hazard")
            assembler.label(next_label)
    assembler.label("not_hazard")
    assembler.emit(0xAF, 0xC9)
    assembler.label("is_hazard")
    assembler.emit(0x3E, 0x01, 0xC9)

    assembler.label("check_collectible")
    assembler.emit(0xAF)
    store_a(0x611C)
    for x, y, bit, next_label in ((3, 1, 1, "collectible_two"),
                                  (3, 3, 2, "collectible_three"),
                                  (6, 5, 4, "not_collectible")):
        load_a(0x6110)
        compare(x)
        assembler.jp_nz(next_label)
        load_a(0x6111)
        compare(y)
        assembler.jp_nz(next_label)
        load_a(0x6104)
        assembler.emit(0xE6, bit)
        assembler.jp_nz("not_collectible")
        assembler.emit(0x3E, bit, 0xC9)
        if next_label != "not_collectible":
            assembler.label(next_label)
    assembler.label("not_collectible")
    assembler.emit(0xAF, 0xC9)

    assembler.label("write_world_underlay")
    assembler.call("check_hazard")
    assembler.emit(0xB7)
    assembler.jp_nz("underlay_hazard")
    assembler.call("check_collectible")
    assembler.emit(0xB7)
    assembler.jp_z("underlay_floor")
    assembler.emit(0x3E, 24)
    assembler.jp("underlay_write")
    assembler.label("underlay_hazard")
    assembler.emit(0x3E, 32)
    assembler.jp("underlay_write")
    assembler.label("underlay_floor")
    assembler.emit(0xAF)
    assembler.label("underlay_write")
    store_a(0x6112)
    assembler.call("write_scratch_cell")
    assembler.emit(0xC9)

    assembler.label("write_score_pip")
    load_a(0x6103)
    compare(0x01)
    assembler.jp_z("pip_one")
    compare(0x02)
    assembler.jp_z("pip_two")
    assembler.emit(0x21, 0x44, 0x18)
    assembler.jp("pip_write")
    assembler.label("pip_one")
    assembler.emit(0x21, 0x42, 0x18)
    assembler.jp("pip_write")
    assembler.label("pip_two")
    assembler.emit(0x21, 0x43, 0x18)
    assembler.label("pip_write")
    assembler.emit(0x3E, 41)
    assembler.call("write_name_cell")
    assembler.emit(0xC9)

    assembler.label("write_terminal_mark")
    load_a(0x6100)
    compare(0x02)
    assembler.jp_nz("loss_mark")
    assembler.emit(0x3E, 48)
    assembler.jp("terminal_mark_write")
    assembler.label("loss_mark")
    assembler.emit(0x3E, 49)
    assembler.label("terminal_mark_write")
    assembler.emit(0x21, 0x50, 0x18)
    assembler.call("write_name_cell")
    assembler.emit(0xC9)

    assembler.label("update_volume")
    load_a(0x6100)
    assembler.emit(0xB7)
    assembler.jp_z("volume_title")
    compare(0x02)
    assembler.jp_z("volume_win")
    compare(0x03)
    assembler.jp_z("volume_loss")
    load_a(0x6103)
    assembler.emit(0xB7)
    assembler.jp_z("volume_score_zero")
    compare(0x01)
    assembler.jp_z("volume_score_one")
    assembler.emit(0x3E, 0x96)
    assembler.jp("volume_write")
    assembler.label("volume_score_zero")
    assembler.emit(0x3E, 0x9C)
    assembler.jp("volume_write")
    assembler.label("volume_score_one")
    assembler.emit(0x3E, 0x99)
    assembler.jp("volume_write")
    assembler.label("volume_title")
    assembler.emit(0x3E, 0x9F)
    assembler.jp("volume_write")
    assembler.label("volume_win")
    assembler.emit(0x3E, 0x90)
    assembler.jp("volume_write")
    assembler.label("volume_loss")
    assembler.emit(0x3E, 0x93)
    assembler.label("volume_write")
    assembler.emit(0xD3, 0xE0, 0xC9)

    assembler.label("write_scratch_cell")
    load_a(0x6111)
    assembler.emit(0xC6, 0x06, 0x6F, 0x26, 0x00,
                   0x29, 0x29, 0x29, 0x29, 0x29,
                   0x11, 0x00, 0x18, 0x19)
    load_a(0x6110)
    assembler.emit(0xC6, 0x0A, 0x5F, 0x16, 0x00, 0x19)
    load_a(0x6112)
    assembler.call("write_name_cell")
    assembler.emit(0xC9)

    assembler.label("write_name_cell")
    assembler.emit(0x47, 0x7D, 0xD3, 0xA1, 0x7C, 0xF6, 0x40, 0xD3, 0xA1,
                   0x78, 0xD3, 0xA0, 0xC9)
    assembler.label("write_data")
    assembler.label("write_data_loop")
    assembler.emit(0x7E, 0xD3, 0xA0, 0x23, 0x1B, 0x7A, 0xB3)
    assembler.jp_nz("write_data_loop")
    assembler.emit(0xC9)
    assembler.label("pattern_data")
    assembler.emit(*patterns)
    assembler.label("color_data")
    assembler.emit(*colors)
    assembler.label("name_data")
    assembler.emit(*names)
    assembler.label("sprite_y_data")
    assembler.emit(*sprite_y)
    assembler.resolve()
    return bytes(image)


def emit_signal_relay() -> bytes:
    """Build an original two-player Text-mode arrow race."""
    image = bytearray(8192)
    image[:2] = b"\x55\xAA"
    image[0x0A:0x0C] = b"\x00\x81"
    asm = Assembler(0x8000, image)
    asm.pc = 0x8100
    mode, p1, p2, last1, last2, cue, changed = range(0x6100, 0x6107)

    def load(address: int) -> None:
        asm.emit(0x3A, address & 255, address >> 8)  # LD A,(nn)

    def store(address: int) -> None:
        asm.emit(0x32, address & 255, address >> 8)  # LD (nn),A

    def output(port: int, value: int) -> None:
        asm.emit(0x3E, value, 0xD3, port)  # LD A,n; OUT (n),A

    def register(index: int, value: int) -> None:
        output(0xA1, value)
        output(0xA1, 0x80 | index)

    def vram(address: int) -> None:
        output(0xA1, address & 255)
        output(0xA1, 0x40 | (address >> 8))

    def copy(address: int, label: str, size: int) -> None:
        vram(address)
        asm.ld_hl_label(label)
        asm.emit(0x01, size & 255, size >> 8)  # LD BC,nn
        asm.call("copy_cells")

    def cell(column: int, row: int) -> int:
        return 0x1800 + 40 * row + column

    # Original five-column glyphs, MSB-aligned when written to VRAM.
    glyphs = {
        "0": "0e11131519110e", "1": "040c040404040e", "2": "0e11010204081f",
        "3": "1e01010601011e", "A": "0e11111f111111", "C": "0f10101010100f",
        "D": "1e11111111111e", "E": "1f10101e10101f", "F": "1f10101e101010",
        "G": "0e11101711110e", "H": "1111111f111111", "I": "0e04040404040e", "L": "1010101010101f",
        "N": "11191915131311", "O": "0e11111111110e", "P": "1e11111e101010",
        "R": "1e11111e141211", "S": "0f10100e01011e", "T": "1f040404040404",
        "W": "1111111515150a", "Y": "11110a04040404", "-": "0000001f000000",
        "<": "00020408040200", ">": "00080402040800", "/": "01010204081010",
    }
    patterns = bytearray(96 * 8)
    for char, rows in glyphs.items():
        offset = ord(char) * 8
        patterns[offset:offset + 7] = bytes(value << 3 for value in bytes.fromhex(rows))
    names = bytearray(b" " * (40 * 24))
    for row, column, phrase in (
        (3, 14, "SIGNAL RELAY"), (6, 11, "FIRST TO 3 POINTS"),
        (9, 9, "P1  0/3  <"), (13, 9, "P2  0/3  >"),
        (17, 9, "FIRE TO START"), (20, 9, "FOLLOW THE ARROW"),
        (8, 8, "-" * 24), (14, 8, "-" * 24),
    ):
        offset = row * 40 + column
        names[offset:offset + len(phrase)] = phrase.encode("ascii")

    # Set period 128 before the first divider/period rollover; all voices start muted.
    output(0xE0, 0x80)
    output(0xE0, 0x08)
    register(1, 0x90)  # Text, 16 KiB, blanked, NMI disabled
    register(0, 0)
    register(2, 6)
    register(4, 0)
    register(7, 0xF4)
    copy(0, "patterns", len(patterns))
    copy(0x1800, "names", len(names))
    asm.emit(0xAF)  # XOR A
    for address in range(mode, changed + 1):
        store(address)
    output(0xC0, 0)  # Select joystick scan for both ports.
    register(1, 0xD0)  # Text, display on, NMI disabled.

    asm.label("poll")
    asm.emit(0xDB, 0xA1, 0xE6, 0x80)  # Read/clear VDP vblank status.
    asm.jp_z("poll")
    load(cue)
    asm.emit(0xB7)  # OR A
    asm.jp_z("scan")
    asm.emit(0x3D)  # DEC A
    store(cue)
    asm.jp_nz("scan")
    output(0xE0, 0x9F)

    asm.label("scan")
    for port, previous, current, old in ((0xE0, last1, 0x47, 0x4F),
                                         (0xE2, last2, 0x57, 0x5F)):
        # B/D hold current active-high fire + horizontal direction. C/E hold the prior sample.
        load(previous)
        asm.emit(old, 0xDB, port, 0x2F, 0xE6, 0x4A, current)
        store(previous)

    load(mode)
    asm.emit(0xFE, 1)
    asm.jp_z("play")
    # Fresh fire on either port starts (or restarts) a match.
    asm.emit(0x79, 0x2F, 0xA0, 0x4F, 0x7B, 0x2F, 0xA2, 0xB1, 0xE6, 0x40)
    asm.jp_z("poll")
    asm.emit(0xAF)
    for address in (p1, p2, cue):
        store(address)
    output(0xE0, 0x9F)
    asm.emit(0x3E, 1)
    store(mode)
    asm.jp("draw")

    asm.label("play")
    asm.emit(0xAF)
    store(changed)
    for player, score, current, old, first, second in (
        ("p1", p1, 0x78, 0xA9, 8, 2), ("p2", p2, 0x7A, 0xAB, 2, 8),
    ):
        # Match the requested bit on its rising edge; fire never scores.
        load(score)
        asm.emit(0xE6, 1)
        asm.jp_z(player + "_first")
        asm.emit(current, old, 0xE6, second, 0xA0 if player == "p1" else 0xA2)
        asm.jp(player + "_edge")
        asm.label(player + "_first")
        asm.emit(current, old, 0xE6, first, 0xA0 if player == "p1" else 0xA2)
        asm.label(player + "_edge")
        asm.jp_z(player + "_done")
        load(score)
        asm.emit(0x3C)
        store(score)
        asm.emit(0x3E, 1)
        store(changed)
        asm.label(player + "_done")

    load(changed)
    asm.emit(0xB7)
    asm.jp_z("poll")
    output(0xE0, 0x90)
    asm.emit(0x3E, 8)
    store(cue)
    load(p1)
    asm.emit(0xFE, 3)
    asm.jp_nz("check_p2")
    load(p2)
    asm.emit(0xFE, 3, 0x3E, 4)  # LD A,4 preserves the comparison flags.
    asm.jp_z("finish")
    asm.emit(0x3E, 2)
    asm.jp("finish")
    asm.label("check_p2")
    load(p2)
    asm.emit(0xFE, 3)
    asm.jp_nz("draw")
    asm.emit(0x3E, 3)
    asm.label("finish")
    store(mode)

    asm.label("draw")
    for row, score, first, second in ((9, p1, "<", ">"), (13, p2, ">", "<")):
        vram(cell(13, row))
        load(score)
        asm.emit(0xC6, ord("0"), 0xD3, 0xA0)
        vram(cell(18, row))
        load(score)
        asm.emit(0xE6, 1, 0x3E, ord(first))
        asm.jp_z(f"arrow_{row}")
        asm.emit(0x3E, ord(second))
        asm.label(f"arrow_{row}")
        asm.emit(0xD3, 0xA0)

    for state, label in ((2, "p1_wins"), (3, "p2_wins"), (4, "drawn")):
        load(mode)
        asm.emit(0xFE, state)
        asm.jp_z(label)
    copy(cell(9, 17), "active_msg", 22)
    asm.jp("poll")
    for label in ("p1_wins", "p2_wins", "drawn"):
        asm.label(label)
        copy(cell(9, 17), label + "_msg", 22)
        asm.jp("poll")

    asm.label("copy_cells")
    asm.emit(0x7E, 0xD3, 0xA0, 0x23, 0x0B, 0x78, 0xB1)
    asm.jp_nz("copy_cells")
    asm.emit(0xC9)
    for label, message in (("active", "RACE"), ("p1_wins", "P1 WINS  FIRE TO RACE"),
                           ("p2_wins", "P2 WINS  FIRE TO RACE"),
                           ("drawn", "DRAW  FIRE TO RACE")):
        asm.label(label + "_msg")
        asm.emit(*message.ljust(22).encode("ascii"))
    asm.label("patterns")
    asm.emit(*patterns)
    asm.label("names")
    asm.emit(*names)
    asm.resolve()
    return bytes(image)


def emit_video_fixture() -> bytes:
    """Build an original guest that writes one qualified Graphics I field and services VDP NMI."""
    cart = bytearray(32768)
    assembler = Assembler(0x8000, cart)
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF

    # The existing synthetic shim's NMI vector jumps to $6000. Install the
    # handler before enabling the VDP interrupt; it acknowledges status, then
    # increments a host-visible RAM counter and returns to the HALT loop.
    handler = bytes((
        0xDB, 0xA1,             # IN A,($A1) -- status read acknowledges F
        0x3A, 0x80, 0x60,       # LD A,($6080)
        0x3C,                   # INC A
        0x32, 0x80, 0x60,       # LD ($6080),A
        0xED, 0x45,              # RETN
    ))
    for index, value in enumerate(handler):
        assembler.emit(0x3E, value, 0x32, index & 0xFF, 0x60)  # LD A,n; LD ($6000+index),A

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram(address: int, data: bytes) -> None:
        set_vram_write_address(address)
        for value in data:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    # Graphics I: eight rows of pattern 0 contain 11110000b; its color byte
    # assigns foreground index 2 and background index 4. All 32x24 names select
    # pattern 0, and SAT[0].Y=$D0 disables sprites in the active image.
    write_vram(0x0000, bytes((0xF0,)) * 8)
    write_vram(0x3FC0, bytes((0x24,)))
    write_vram(0x1800, bytes(768))
    write_vram(0x1B00, bytes((0xD0,)))

    # R0=0, R2=6, R3=$FF, R4=0, R5=$36 select the tables above. Enable
    # display and frame interrupts last so setup is complete before NMI starts.
    write_register(0, 0x00)
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(1, 0x60)
    assembler.emit(0x76, 0x18, 0xFD)  # HALT; JR back to HALT after an NMI.
    return bytes(cart)


def emit_sprite_status_fixture() -> bytes:
    """Build an original Graphics I guest that polls sprite 5S/C status through the CPU."""
    cart = bytearray(32768)
    assembler = Assembler(0x8000, cart)
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram(address: int, data: bytes) -> None:
        set_vram_write_address(address)
        for value in data:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    # Blank background pattern 0, color byte $24, and five solid sprite
    # patterns at the R6 base. The fresh session already cleared every name.
    write_vram(0x0000, bytes(8))
    write_vram(0x3FC0, bytes((0x24,)))
    for pattern in range(5):
        write_vram(0x1000 + pattern * 8, bytes((0xFF,)) * 8)

    # Five sprites on line 32: entries 0 and 1 overlap at x=4..7, so the
    # first status read latches 5S, C and FS=4 together.
    sat = bytearray()
    sat.extend((0x1F, 0x00, 0x00, 0x0A))
    sat.extend((0x1F, 0x04, 0x01, 0x0C))
    sat.extend((0x1F, 0x10, 0x02, 0x0D))
    sat.extend((0x1F, 0x18, 0x03, 0x0E))
    sat.extend((0x1F, 0x20, 0x04, 0x0F))
    sat.append(0xD0)
    write_vram(0x1B00, bytes(sat))

    write_register(0, 0x00)
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(6, 0x02)  # Sprite pattern base $1000.
    write_register(7, 0x04)
    write_register(1, 0x40)  # Display on last, VDP IE off, 8x8, no magnification.

    # Poll until 5S or C latches, store that first status, then store a second
    # read that proves F/5S/C cleared while FS=4 survives.
    assembler.label("status_poll")
    assembler.emit(0xDB, 0xA1)        # IN A,($A1)
    assembler.emit(0x32, 0x81, 0x60)  # LD ($6081),A
    assembler.emit(0xE6, 0x60)        # AND $60
    assembler.emit(0x28, 0xF7)        # JR Z,status_poll
    assembler.emit(0xDB, 0xA1)        # IN A,($A1) second read
    assembler.emit(0x32, 0x82, 0x60)  # LD ($6082),A
    assembler.emit(0x3E, 0xA5)
    assembler.emit(0x32, 0xFF, 0x60)  # Completion marker last.
    assembler.emit(0x76)              # HALT
    assembler.resolve()
    return bytes(cart)


def emit_graphics_ii_fixture() -> bytes:
    """Build an original Graphics II guest that writes six block-boundary rows."""
    cart = bytearray(32768)
    assembler = Assembler(0x8000, cart)
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram(address: int, data: bytes) -> None:
        set_vram_write_address(address)
        for value in data:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    # SAT[0].Y=$D0 suppresses sprites. Each screen third selects one pattern
    # and color block; rows 0, 63, 64, 127, 128 and 191 exercise the boundaries.
    write_vram(0x1B00, bytes((0xD0,)))
    write_vram(0x0000, bytes((0xFF,)))  # First third pattern row 0.
    write_vram(0x0007, bytes((0x00,)))  # First third pattern row 7.
    write_vram(0x0800, bytes((0x0F,)))  # Second third pattern row 0.
    write_vram(0x0807, bytes((0xFF,)))  # Second third pattern row 7.
    write_vram(0x1000, bytes((0xF0,)))  # Third third pattern row 0.
    write_vram(0x1007, bytes((0x00,)))  # Third third pattern row 7.
    write_vram(0x2000, bytes((0x21,)))  # First third color row 0.
    write_vram(0x2007, bytes((0x0A,)))  # First third color row 7.
    write_vram(0x2800, bytes((0x43,)))  # Second third color row 0.
    write_vram(0x2807, bytes((0x70,)))  # Second third color row 7.
    write_vram(0x3000, bytes((0x65,)))  # Third third color row 0.
    write_vram(0x3007, bytes((0x0B,)))  # Third third color row 7.

    write_register(0, 0x02)  # Graphics II.
    write_register(2, 0x06)
    write_register(3, 0xFF)  # Color base $2000, 10-bit color mask.
    write_register(4, 0x03)  # Pattern base $0000, 10-bit pattern mask.
    write_register(5, 0x36)
    write_register(6, 0x00)
    write_register(7, 0x04)
    write_register(1, 0x40)  # Display on last, VDP IE off, 8x8, no magnification.
    assembler.emit(0x76)  # HALT
    assembler.resolve()
    return bytes(cart)


def emit_input_fixture(*, header: bool = False) -> bytes:
    """Build an original guest that scans both controller modes into RAM and VDP patterns.

    The default image is headerless for direct-entry consumers. With header=True
    the same scan loop is placed at $8100 behind the validated $55AA/$800A
    normal-firmware header so the adapter can boot it through firmware.bin.
    """
    cart = bytearray(32768)
    assembler = Assembler(0x8000, cart)
    if header:
        cart[0:2] = b"\x55\xAA"
        cart[0x0A:0x0C] = b"\x00\x81"
        assembler.pc = 0x8100
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF
    assembler.emit(0xF3)  # DI: this guest does not use interrupts.
    assembler.emit(0x3E, 0x00, 0x32, 0x84, 0x60)  # Clear scan counter $6084/$6085.
    assembler.emit(0x32, 0x85, 0x60)

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram_bytes(address: int, values: bytes) -> None:
        set_vram_write_address(address)
        for value in values:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    def write_vram_zeroes(address: int, count: int) -> None:
        set_vram_write_address(address)
        assembler.emit(0xAF)  # XOR A, so every port write carries zero.
        while count:
            block = min(count, 256)
            assembler.emit(0x06, block & 0xFF)  # LD B,0 means 256 iterations.
            assembler.emit(0xD3, 0xA0, 0x10, 0xFC)  # OUT (A0),A; DJNZ back four bytes.
            count -= block

    # Clear pattern 0 and all four indicators before enabling display.
    write_vram_zeroes(0x0000, 40)
    # The first four names select patterns 1..4. The remaining 764 names select
    # blank pattern 0, including every visible row after the indicators.
    write_vram_bytes(0x1800, bytes((1, 2, 3, 4)))
    write_vram_zeroes(0x1804, 764)
    write_vram_bytes(0x3FC0, bytes((0x24,)))  # Graphics I foreground 2/background 4.
    write_vram_bytes(0x1B00, bytes((0xD0,)))  # SAT[0].Y disables sprites.

    # Configure every register used by the fixed table layout. Enable display
    # last; external video and VDP interrupts remain disabled.
    write_register(0, 0x00)
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(7, 0x04)
    write_register(1, 0x40)
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Original setup marker.

    def input_read(port: int, address: int) -> None:
        assembler.emit(0xDB, port, 0x32, address & 0xFF, address >> 8)

    def write_scan_pattern(address: int, ram_slot: int) -> None:
        set_vram_write_address(address)
        assembler.emit(0x3A, ram_slot & 0xFF, ram_slot >> 8)  # LD A,(scan byte)
        assembler.emit(*((0xD3, 0xA0) * 8))  # Repeat the raw byte on all eight rows.

    assembler.label("scan_loop")
    # The delay is guest work: ten NOPs (40 T-states) follow each strobe write.
    assembler.emit(0x3E, 0x00, 0xD3, 0xC0)  # Joystick/left-fire strobe.
    assembler.emit(*((0x00,) * 10))
    input_read(0xE0, 0x6080)  # P1 joystick.
    input_read(0xE2, 0x6081)  # P2 joystick.
    assembler.emit(0x3E, 0x00, 0xD3, 0x80)  # Keypad/right-fire strobe.
    assembler.emit(*((0x00,) * 10))
    input_read(0xE0, 0x6082)  # P1 keypad.
    input_read(0xE2, 0x6083)  # P2 keypad.

    write_scan_pattern(0x0008, 0x6080)
    write_scan_pattern(0x0010, 0x6081)
    write_scan_pattern(0x0018, 0x6082)
    write_scan_pattern(0x0020, 0x6083)
    # Increment the 16-bit completed-scan count only after all four patterns
    # are updated; carry from the low byte increments the high byte.
    assembler.emit(0x21, 0x84, 0x60, 0x34, 0x20, 0x02, 0x23, 0x34)
    assembler.jp("scan_loop")
    assembler.resolve()
    return bytes(cart)


def _emit_probe_prologue(assembler: Assembler) -> None:
    """Emit the shared interrupt-free prologue for the original probe guests."""
    assembler.emit(0xF3)  # DI: the probe guests never use maskable interrupts.
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF


def _emit_probe_display_setup(assembler: Assembler, title_rows: bytes) -> None:
    """Emit the shared Graphics I tables, register order and semantic marker clear."""
    if len(title_rows) != 8:
        raise ValueError("a probe title pattern must be eight bytes")

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram_bytes(address: int, values: bytes) -> None:
        set_vram_write_address(address)
        for value in values:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    def write_vram_zeroes(address: int, count: int) -> None:
        set_vram_write_address(address)
        assembler.emit(0xAF)  # XOR A, so every port write carries zero.
        while count:
            block = min(count, 256)
            assembler.emit(0x06, block & 0xFF)  # LD B,0 means 256 iterations.
            assembler.emit(0xD3, 0xA0, 0x10, 0xFC)  # OUT (A0),A; DJNZ back four bytes.
            count -= block

    write_vram_bytes(0x0000, title_rows)
    write_vram_bytes(0x3FC0, bytes((0x24,)))  # Graphics I foreground 2/background 4.
    write_vram_zeroes(0x1800, 768)  # Every name selects pattern 0.
    write_vram_bytes(0x1B00, bytes((0xD0,)))  # SAT[0].Y disables sprites.

    # Configure every register used by the fixed table layout. Enable display
    # last; external video and VDP interrupts remain disabled.
    write_register(0, 0x00)
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(7, 0x04)
    write_register(1, 0x40)

    # Clear the semantic marker block before the guest publishes its setup marker.
    assembler.emit(0xAF, 0x21, 0x00, 0x61, 0x06, 0x0A)
    assembler.label("clear_probe_markers")
    assembler.emit(0x77, 0x23, 0x10, 0xFC)  # Clear $6100..$6109.


def emit_probe_static_fixture() -> bytes:
    """Build the original static-and-silent probe guest.

    The guest draws a uniform Graphics I title, writes no PSG register, reads no
    controller port and then loops forever, so its picture never changes and its
    audio stays at reset attenuation.
    """
    image = bytearray(32768)
    image[0:2] = b"\x55\xAA"
    image[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8100
    _emit_probe_prologue(assembler)
    _emit_probe_display_setup(assembler, bytes((0xFF,)) * 8)  # Every pixel index 2.
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Original setup marker.
    assembler.emit(0x18, 0xFE)  # JR $: stay silent and never touch input or PSG.
    assembler.resolve()
    return bytes(image)


def _emit_probe_toggle_subroutine(assembler: Assembler) -> None:
    """Emit the whole-field pattern toggle subroutine used by two probe guests."""
    assembler.label("toggle_pattern")
    assembler.emit(0x3A, 0x02, 0x61)  # LD A,($6102)
    assembler.emit(0xEE, 0x01)        # XOR 1: flip the pattern state.
    assembler.emit(0x32, 0x02, 0x61)  # LD ($6102),A
    assembler.emit(0x3D)              # DEC A: 0 -> $ff rows, 1 -> $00 rows.
    assembler.emit(0x57)              # LD D,A
    assembler.emit(0x3E, 0x00, 0xD3, 0xA1)  # VRAM address low byte.
    assembler.emit(0x3E, 0x40, 0xD3, 0xA1)  # VRAM address high byte, write mode.
    assembler.emit(0x7A)              # LD A,D
    assembler.emit(0x06, 0x08)        # LD B,8
    assembler.label("toggle_pattern_rows")
    assembler.emit(0xD3, 0xA0, 0x10, 0xFC)  # OUT (A0),A; DJNZ back four bytes.
    assembler.emit(0xC9)              # RET


def emit_probe_responsive_fixture() -> bytes:
    """Build the original responsive-and-audible probe guest.

    One tone-0 runs from setup. Each accepted left-fire or keypad-1 edge toggles
    the whole title in the vertical blank after an F read, so a held press
    changes the picture once. Keypad 2 is counted and ignored.
    """
    image = bytearray(32768)
    image[0:2] = b"\x55\xAA"
    image[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8100
    _emit_probe_prologue(assembler)
    for value in (0x3F, 0x84, 0x03, 0x90):
        assembler.emit(0x3E, value, 0xD3, 0xE0)  # Tone 0: period 52, volume on.
    _emit_probe_display_setup(assembler, bytes((0xFF,)) * 8)  # Every pixel index 2.
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Original setup marker.

    assembler.label("field_loop")
    assembler.label("field_poll")
    assembler.emit(0xDB, 0xA1, 0xE6, 0x80)  # IN A,($A1); AND $80
    assembler.jp_z("field_poll")
    assembler.emit(0x21, 0x00, 0x61, 0x34, 0x20, 0x02, 0x23, 0x34)  # 16-bit F count.

    # Read P1 in both controller modes with ten NOPs after each strobe.
    assembler.emit(0x3E, 0x00, 0xD3, 0xC0)  # Joystick/left-fire strobe.
    assembler.emit(*((0x00,) * 10))
    assembler.emit(0xDB, 0xE0, 0x32, 0x08, 0x61)  # IN A,($E0); LD ($6108),A
    assembler.emit(0x3E, 0x00, 0xD3, 0x80)  # Keypad/right-fire strobe.
    assembler.emit(*((0x00,) * 10))
    assembler.emit(0xDB, 0xE0, 0x32, 0x09, 0x61)  # IN A,($E0); LD ($6109),A

    # Left fire is pressed when (raw & $40) == 0.
    assembler.emit(0x3A, 0x08, 0x61, 0xE6, 0x40)  # LD A,($6108); AND $40
    assembler.jp_nz("fire_released")
    assembler.emit(0x3A, 0x06, 0x61, 0xB7)  # LD A,($6106); OR A
    assembler.jp_nz("fire_done")
    assembler.emit(0x3E, 0x01, 0x32, 0x06, 0x61)  # Latch the accepted edge.
    assembler.emit(0x21, 0x03, 0x61, 0x34)        # INC ($6103)
    assembler.call("toggle_pattern")
    assembler.jp("fire_done")
    assembler.label("fire_released")
    assembler.emit(0xAF, 0x32, 0x06, 0x61)  # Clear the latch.
    assembler.label("fire_done")

    # Keypad 1 is pressed when (keypad & $0f) == $0d.
    assembler.emit(0x3A, 0x09, 0x61, 0xE6, 0x0F, 0xFE, 0x0D)
    assembler.jp_nz("keypad1_released")
    assembler.emit(0x3A, 0x07, 0x61, 0xB7)
    assembler.jp_nz("keypad1_done")
    assembler.emit(0x3E, 0x01, 0x32, 0x07, 0x61)
    assembler.emit(0x21, 0x04, 0x61, 0x34)  # INC ($6104)
    assembler.call("toggle_pattern")
    assembler.jp("keypad1_done")
    assembler.label("keypad1_released")
    assembler.emit(0xAF, 0x32, 0x07, 0x61)
    assembler.label("keypad1_done")

    # Keypad 2 is counted and ignored; it never toggles or touches the latch.
    assembler.emit(0x3A, 0x09, 0x61, 0xE6, 0x0F, 0xFE, 0x07)
    assembler.jp_nz("keypad2_done")
    assembler.emit(0x21, 0x05, 0x61, 0x34)  # INC ($6105)
    assembler.label("keypad2_done")
    assembler.jp("field_loop")

    _emit_probe_toggle_subroutine(assembler)
    assembler.resolve()
    return bytes(image)


def emit_probe_animated_fixture() -> bytes:
    """Build the original animated-but-unresponsive probe guest.

    The title alternates between $00 and $ff rows on every observed F. The guest
    never reads a controller port and never writes the PSG, so an input trial
    and a no-input control produce identical pictures field by field.
    """
    image = bytearray(32768)
    image[0:2] = b"\x55\xAA"
    image[0x0A:0x0C] = b"\x00\x81"
    assembler = Assembler(0x8000, image)
    assembler.pc = 0x8100
    _emit_probe_prologue(assembler)
    _emit_probe_display_setup(assembler, bytes((0x00,)) * 8)  # Every pixel index 4.
    assembler.emit(0x3E, 0xA5, 0x32, 0xFF, 0x60)  # Original setup marker.
    assembler.emit(0x3E, 0x01, 0x32, 0x02, 0x61)  # $00 rows are in VRAM: state 1.

    assembler.label("field_loop")
    assembler.label("field_poll")
    assembler.emit(0xDB, 0xA1, 0xE6, 0x80)  # IN A,($A1); AND $80
    assembler.jp_z("field_poll")
    assembler.emit(0x21, 0x00, 0x61, 0x34, 0x20, 0x02, 0x23, 0x34)  # 16-bit F count.
    assembler.call("toggle_pattern")
    assembler.jp("field_loop")

    _emit_probe_toggle_subroutine(assembler)
    assembler.resolve()
    return bytes(image)


def emit_av_fixture() -> bytes:
    """Build one original guest that coordinates PSG sound, input, VDP and NMIs."""
    cart = bytearray(32768)
    assembler = Assembler(0x8000, cart)
    assembler.emit(0x31, 0xFF, 0x7F)  # LD SP,$7FFF

    # Program a stable tone immediately after the stack is ready. Starting
    # with the tone-0 continuation byte writes high bits 63 while reset's
    # latched register is tone 0; the latch byte then replaces the low nibble,
    # and the final continuation lowers the period to 52 without resetting
    # divider phase. Volume is enabled only after all period writes.
    for value in (0x3F, 0x84, 0x03, 0x90):
        assembler.emit(0x3E, value, 0xD3, 0xE0)  # LD A,n; OUT ($E0),A

    # Install an original NMI handler in RAM. It only uses AF, preserves it,
    # acknowledges the real VDP F status, saves that byte, and increments the
    # 16-bit field-NMI counter before returning to the halted main loop.
    handler_image = bytearray(0x2000)
    handler = Assembler(0x6000, handler_image)
    handler.emit(0xF5)  # PUSH AF
    handler.emit(0xDB, 0xA1)  # IN A,($A1): acknowledge the pending F flag
    handler.emit(0x32, 0x92, 0x60)  # LD ($6092),A
    handler.emit(0x21, 0x90, 0x60)  # LD HL,$6090
    handler.emit(0x34)  # INC (HL)
    handler.jp_nz("nmi_count_done")
    handler.emit(0x23, 0x34)  # INC HL; INC (HL), carrying into high byte
    handler.label("nmi_count_done")
    handler.emit(0xF1, 0xED, 0x45)  # POP AF; RETN
    handler.resolve()
    handler_bytes = bytes(handler_image[:handler.pc - 0x6000])

    def write_ram(address: int, value: int) -> None:
        assembler.emit(0x3E, value, 0x32, address & 0xFF, address >> 8)

    for offset, value in enumerate(handler_bytes):
        write_ram(0x6000 + offset, value)

    # Explicitly initialize every guest-visible output before VDP interrupts
    # are enabled. Sound setup completed above, so publish its marker only now.
    for address in (*range(0x6080, 0x6086), *range(0x6090, 0x6093)):
        write_ram(address, 0x00)
    write_ram(0x60F0, 0x34)
    write_ram(0x60FF, 0x00)

    def write_register(register: int, value: int) -> None:
        assembler.emit(0x3E, value, 0xD3, 0xA1)
        assembler.emit(0x3E, 0x80 | register, 0xD3, 0xA1)

    def set_vram_write_address(address: int) -> None:
        assembler.emit(0x3E, address & 0xFF, 0xD3, 0xA1)
        assembler.emit(0x3E, ((address >> 8) & 0x3F) | 0x40, 0xD3, 0xA1)

    def write_vram(address: int, data: bytes) -> None:
        set_vram_write_address(address)
        for value in data:
            assembler.emit(0x3E, value, 0xD3, 0xA0)

    def write_vram_zeroes(address: int, count: int) -> None:
        set_vram_write_address(address)
        assembler.emit(0xAF)  # XOR A
        while count:
            block = min(count, 256)
            assembler.emit(0x06, block & 0xFF)  # LD B,0 means 256
            assembler.emit(0xD3, 0xA0, 0x10, 0xFC)  # OUT (A0),A; DJNZ
            count -= block

    # Pattern 0 and four input indicator patterns are initially blank.
    write_vram_zeroes(0x0000, 40)
    # The first four names map to patterns 1..4; all remaining names stay on
    # blank pattern 0. Graphics I color and disabled sprites are explicit.
    write_vram(0x1800, bytes((1, 2, 3, 4)))
    write_vram_zeroes(0x1804, 764)
    write_vram(0x3FC0, bytes((0x24,)))
    write_vram(0x1B00, bytes((0xD0,)))

    # Configure all table registers with display and interrupts disabled. The
    # final R1 write below enables display and VDP NMI only after setup.
    write_register(0, 0x00)
    write_register(2, 0x06)
    write_register(3, 0xFF)
    write_register(4, 0x00)
    write_register(5, 0x36)
    write_register(7, 0x04)

    # Mark completed machine setup immediately before the final interrupt
    # enable. The first status event is expected at tick 43776.
    write_ram(0x60FF, 0xA5)
    write_register(1, 0x60)

    def input_read(port: int, address: int) -> None:
        assembler.emit(0xDB, port, 0x32, address & 0xFF, address >> 8)

    def write_scan_pattern(address: int, ram_slot: int) -> None:
        set_vram_write_address(address)
        assembler.emit(0x3A, ram_slot & 0xFF, ram_slot >> 8)
        assembler.emit(*((0xD3, 0xA0) * 8))  # Eight identical pattern rows.

    assembler.label("halt_loop")
    assembler.emit(0x76)  # NMI returns here, then the guest samples both ports.

    # Scan both modes after every active-end NMI, with ten NOPs after each
    # strobe. Store the four raw bytes in input phase order.
    assembler.emit(0x3E, 0x00, 0xD3, 0xC0)  # joystick/left-fire
    assembler.emit(*((0x00,) * 10))
    input_read(0xE0, 0x6080)
    input_read(0xE2, 0x6081)
    assembler.emit(0x3E, 0x00, 0xD3, 0x80)  # keypad/right-fire
    assembler.emit(*((0x00,) * 10))
    input_read(0xE0, 0x6082)
    input_read(0xE2, 0x6083)

    # Update all four eight-row indicator patterns, then count this completed
    # scan. The next iteration returns to HALT until another real VDP NMI.
    write_scan_pattern(0x0008, 0x6080)
    write_scan_pattern(0x0010, 0x6081)
    write_scan_pattern(0x0018, 0x6082)
    write_scan_pattern(0x0020, 0x6083)
    assembler.emit(0x21, 0x84, 0x60, 0x34)  # LD HL,$6084; INC (HL)
    assembler.jp_nz("scan_count_done")
    assembler.emit(0x23, 0x34)  # Carry into the high byte.
    assembler.label("scan_count_done")
    assembler.jp("halt_loop")

    assembler.resolve()
    return bytes(cart)


def c_array(name: str, data: bytes) -> str:
    rows = []
    for start in range(0, len(data), 16):
        rows.append("    " + ", ".join(f"0x{value:02X}" for value in data[start:start + 16]))
    return f"static const unsigned char {name}[{len(data)}] = {{\n" + ",\n".join(rows) + "\n};\n"


def emit_sound_probe_cartridge(writes: list[int]) -> bytes:
    """Recreate the installed consumer's small CPU-driven PSG probe image."""
    cartridge = bytearray(32768)
    program = bytearray((0x31, 0xFF, 0x7F))  # LD SP,$7FFF
    for value in writes:
        program.extend((0x3E, value, 0xD3, 0xE0))  # LD A,n; OUT ($E0),A
    program.append(0x76)  # HALT
    cartridge[:len(program)] = program
    return bytes(cartridge)


def av_test_evidence(av_fixture: bytes) -> dict[str, object]:
    """Return checked provenance for the installed consumer's probes and replay."""
    consumer_path = Path(__file__).resolve().parents[1] / "tests/consumer/av.c"
    consumer_digest = digest(consumer_path.read_bytes())
    acceptance_ticks = [40, 91, 142, 193, 244]
    specs = (
        (
            "reset_silence", [], 16600,
            {"formula": "Every sample is zero.",
             "anchor_ticks": [75, 150, 224, 299],
             "anchor_samples": [0, 0, 0, 0]},
        ),
        (
            "continuation_tone", [0x3F, 0x84, 0x03, 0x02, 0x90], 16600,
            {"formula": "Level at tick t: 0 before t=244; then -4096 while floor(t/576) is even and +4096 while odd. Sample k averages the level over the ticks after ceil((k-1)*3579545/48000) through ceil(k*3579545/48000), truncated toward zero. The 0x02 continuation precedes the 0x90 volume latch, producing period 36 without resetting the /16 divider phase.",
             "anchor_ticks": [75, 150, 224, 299, 373, 448, 523, 597, 672],
             "anchor_samples": [0, 0, 0, -3058, -4096, -4096, -4096, -1660, 4096]},
        ),
        (
            "periodic_noise", [0xE0, 0xF0], 16600,
            {"formula": "Level at tick t: zero before accepted volume write 91; then +4096 when the newest 512-clock LFSR output bit is 1, otherwise -4096. Count shifts from accepted control write 40 using floor((t-40+1)/512). Each sample averages the level over its interval, truncated toward zero.",
             "shift_period_clocks": 512,
             "first_32_output_bits": "00000000000000100000000000000100"},
        ),
        (
            "white_noise", [0xE4, 0xF0], 16600,
            {"formula": "Level at tick t: zero before accepted volume write 91; then +4096 when the newest 512-clock LFSR output bit is 1, otherwise -4096. Count shifts from accepted control write 40 using floor((t-40+1)/512). Each sample averages the level over its interval, truncated toward zero.",
             "shift_period_clocks": 512,
             "first_32_output_bits": "00000000000000100000000000001100"},
        ),
        (
            "tone_mute", [0x3F, 0x84, 0x03, 0x90, 0x9F], 2000,
            {"formula": "Level at tick t: -4096 when 193<=t<244, zero otherwise. Each sample averages the level over its interval, truncated toward zero. The tone's first period-52 toggle is at 832, after the mute write.",
             "anchor_ticks": [75, 150, 224, 299, 373],
             "anchor_samples": [0, 0, -1771, -1037, 0]},
        ),
    )
    probes: dict[str, object] = {
        "boot_tone": {
            "image": {"artifact": "av.bin", "size": len(av_fixture),
                      "sha256": digest(av_fixture)},
            "program_source": "fixtures/emit.py:emit_av_fixture",
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
            "write_values": ["3f", "84", "03", "90"],
            "accepted_guest_ticks": acceptance_ticks[:4],
            "expected_sample_ticks": [75, 150, 224, 299, 373, 448, 523, 597,
                                      672, 746, 821, 895, 970],
            "expected_samples": [0, 0, -1771, -4096, -4096, -4096, -4096,
                                 -4096, -4096, -4096, -4096, 2988, 4096],
            "formula": "Level at tick t: zero before 193; afterward -4096 while floor(t/832) is even and +4096 while odd. Each sample averages the level over its interval, truncated toward zero.",
        }
    }
    for name, writes, ticks, expected_pcm in specs:
        image = emit_sound_probe_cartridge(writes)
        probes[name] = {
            "image": {"size": len(image), "sha256": digest(image)},
            "program_recipe": {
                "stack_setup": ["31", "ff", "7f"],
                "per_write": ["3e", "value", "d3", "e0"],
                "write_values": [f"{value:02x}" for value in writes],
                "terminal_opcode": "76",
                "remaining_image_bytes": "zero-filled to 32768 bytes",
            },
            "accepted_guest_ticks": acceptance_ticks[:len(writes)],
            "advance_ticks": ticks,
            "sample_count": (ticks * 48000) // 3579545,
            "expected_pcm": expected_pcm,
            "rights": "Original project-authored test guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        }

    raw_vectors = (
        ["7f", "7f", "7f", "7f"],
        ["3e", "73", "7d", "36"],
        ["3c", "36", "3a", "31"],
        ["7f", "7f", "7f", "7f"],
    )
    inputs = (
        {"p1": {"directions": [], "fire": [], "keypad": []},
         "p2": {"directions": [], "fire": [], "keypad": []}},
        {"p1": {"directions": ["north"], "fire": ["left"], "keypad": ["1"]},
         "p2": {"directions": ["south", "west"], "fire": ["right"], "keypad": ["hash"]}},
        {"p1": {"directions": ["north", "east"], "fire": ["left", "right"], "keypad": ["0"]},
         "p2": {"directions": ["north", "west"], "fire": ["left", "right"], "keypad": ["8"]}},
        {"p1": {"directions": [], "fire": [], "keypad": []},
         "p2": {"directions": [], "fire": [], "keypad": []}},
    )
    replay_epochs = []
    for index, (logical_inputs, raw) in enumerate(zip(inputs, raw_vectors, strict=True)):
        tick_end = (index + 1) * 119472
        progress = (index + 1) * 2
        replay_epochs.append({
            "epoch": index + 1,
            "logical_inputs": logical_inputs,
            "tick_end": tick_end,
            "raw_ram_6080_to_6083": raw,
            "completed_scans": progress,
            "acknowledged_nmis": progress,
            "last_acknowledged_status": "80",
            "sound_ready_marker": "34",
            "setup_marker": "a5",
            "frame_number": progress,
            "frame_completed_at_tick": tick_end,
            "pixel_rule": "For y<8 and x<32, select raw_ram_6080_to_6083[x/8] MSB-first; set bits are palette index 2, clear bits are index 4. All other pixels are index 4.",
        })
    replay = {
        "source_path": "tests/consumer/av.c",
        "fixture": {"artifact": "av.bin", "size": len(av_fixture),
                    "sha256": digest(av_fixture)},
        "ancestry": "Logical input vectors are applied at each epoch boundary. Expected raw bytes follow the named active-low controller and fire tables; expected pixels follow the emitted Graphics I pattern/name/color writes. Audio values follow the accepted boot writes and the integer period-52, /16, Q12 model. Expectations are computed independently of emulator output.",
        "runs": ["fresh-1", "fresh-2", "split-at-sample-field-ready-boundaries",
                 "interleaved-handle-1", "interleaved-handle-2"],
        "epochs": replay_epochs,
        "audio": {
            "rate_hz": 48000,
            "clock_hz": 3579545,
            "sample_interval": "sample k is observed at ceil(k*3579545/48000) guest T-states",
            "first_sample_index": 0,
            "sample_count": 6408,
            "tick_end": 477888,
            "accepted_boot_writes": ["3f", "84", "03", "90"],
            "accepted_guest_ticks": [40, 91, 142, 193],
            "period": 52,
            "divider": 16,
            "first_toggle_tick": 832,
            "amplitude": [-4096, 4096],
            "formula": "Level at tick t: zero before 193; afterward -4096 while floor(t/832) is even and +4096 while odd. Sample k averages the level over the ticks after ceil((k-1)*3579545/48000) through ceil(k*3579545/48000), truncated toward zero.",
            "expectation_use": "Compare each indexed sample in every run; hashes or cross-run agreement supplement, but do not replace, this literal formula.",
        },
        "rights": "Replay code and vectors are original project-authored Apache-2.0 work; no external assets or protected firmware/game bytes.",
    }
    return {
        "consumer_source": {
            "path": "tests/consumer/av.c",
            "sha256": consumer_digest,
            "rights": "Original project-authored test code; no external assets or protected firmware/game bytes; Apache-2.0.",
        },
        "probes": probes,
        "replay": replay,
    }


PROBE_ORACLE_RIGHTS = (
    "Original project-authored guest and generated bytes; no external assets or "
    "protected firmware/game bytes; Apache-2.0."
)


def count_opcode_pairs(image: bytes, opcode: int, port: int) -> int:
    """Count adjacent opcode, port byte pairs in an emitted image."""
    return sum(
        1 for index in range(len(image) - 1)
        if image[index] == opcode and image[index + 1] == port
    )


def _probe_header() -> dict[str, object]:
    return {
        "size": 32768,
        "signature": "55aa",
        "entry_pointer_address": "800a",
        "entry": "8100",
        "route": "normal firmware.bin",
    }


def _probe_registers() -> dict[str, object]:
    return {"r0": "00", "r1": "40", "r2": "06", "r3": "ff",
            "r4": "00", "r5": "36", "r7": "04"}


def _probe_vram(title_rows: list[str] | None = None) -> dict[str, object]:
    return {
        "pattern_base": "0000",
        "title_pattern_rows": title_rows if title_rows is not None else ["ff"] * 8,
        "color_base": "3fc0",
        "color_byte": "24",
        "name_base": "1800",
        "name_count": 768,
        "name_value": "00",
        "sat_base": "1b00",
        "first_sat_y": "d0",
    }


def _probe_timing() -> dict[str, object]:
    return {
        "first_f_tick": 43776,
        "field_ticks": 59736,
        "first_completed_field_tick": 59736,
        "settled_from_field": 2,
    }


def probe_static_oracle(image: bytes) -> dict[str, object]:
    return {
        "ancestry": "Expected properties are derived from the original literal Z80 program in emit_probe_static_fixture and the frozen nominal device rules; no emulator output is used as an oracle.",
        "purpose": "Static-and-silent: a uniform Graphics I title, no controller-port read and no PSG write.",
        "header": _probe_header(),
        "registers": _probe_registers(),
        "vram": _probe_vram(),
        "expected_picture": {
            "title": "every visible pixel is palette index 2",
            "drawn_rule": "index > 1",
        },
        "ram": {
            "setup_marker": "60ff",
            "setup_marker_value": "a5",
            "cleared_markers": "6100-6109",
        },
        "silence": {
            "psg_writes": [],
            "expected_nonzero_samples": 0,
            "reset_attenuation": 15,
        },
        "input": {"controller_reads": [], "input_read_opcodes_absent": True},
        "opcode_scan": {
            "db_e0_count": count_opcode_pairs(image, 0xDB, 0xE0),
            "d3_e0_count": count_opcode_pairs(image, 0xD3, 0xE0),
        },
        "timing": _probe_timing(),
        "harness_scenario": {
            "fields": 8,
            "trials": ["fire", "keypad1", "keypad2"],
            "changed": 0,
            "nonzero_samples": 0,
        },
        "rights": PROBE_ORACLE_RIGHTS,
    }


def probe_responsive_oracle(image: bytes) -> dict[str, object]:
    return {
        "ancestry": "Expected properties are derived from the original literal Z80 program in emit_probe_responsive_fixture and the frozen nominal device rules; no emulator output is used as an oracle.",
        "purpose": "Responsive-and-audible: a uniform Graphics I title, one running PSG tone, left fire and keypad 1 toggle the pattern once per accepted edge, keypad 2 is read and ignored.",
        "header": _probe_header(),
        "registers": _probe_registers(),
        "vram": _probe_vram(),
        "expected_picture": {
            "title": "every visible pixel is palette index 2",
            "alternate": "every visible pixel is palette index 4",
            "drawn_rule": "index > 1",
        },
        "ram": {
            "setup_marker": "60ff",
            "setup_marker_value": "a5",
            "observed_f_count_low": "6100",
            "observed_f_count_high": "6101",
            "pattern_state_next_field": "6102",
            "left_fire_edges": "6103",
            "keypad1_edges": "6104",
            "keypad2_observed": "6105",
            "left_fire_latch": "6106",
            "keypad1_latch": "6107",
            "last_joystick_raw": "6108",
            "last_keypad_raw": "6109",
        },
        "psg": {
            "port_low_byte": "e0",
            "boot_writes_in_order": ["3f", "84", "03", "90"],
            "tone0_period": 52,
            "tone0_attenuation": 0,
            "first_nonzero_field": 1,
            "nonzero_claim": "at least one non-zero sample in field 1 and in the eight-field run",
            "exact_samples_pinned": False,
        },
        "input": {
            "joystick_strobe": "c0",
            "keypad_strobe": "80",
            "port_reads": ["e0"],
            "nops_after_each_strobe": 10,
            "neutral_joystick": "7f",
            "left_fire": "3f",
            "neutral_keypad": "7f",
            "keypad1": "7d",
            "keypad2": "77",
            "left_fire_mask": "40",
            "keypad_nibble_mask": "0f",
            "keypad1_nibble": "0d",
            "keypad2_nibble": "07",
        },
        "response_rule": "A held press applied after field k completes is first observed at field k+1's F event (tick 43776 + k*59736) and first changes the published picture in field k+2; first_changed = press_after + 2 and changed = frames - first_changed + 1 while the press is held.",
        "short_run_limit": "frames=2 with press_after=1 has no later field to change; changed=0 is an accepted short-run limit, not a false negative.",
        "opcode_scan": {
            "db_e0_count": count_opcode_pairs(image, 0xDB, 0xE0),
            "d3_e0_count": count_opcode_pairs(image, 0xD3, 0xE0),
        },
        "timing": _probe_timing(),
        "harness_scenario": {
            "fields": 8,
            "press_after": 3,
            "fire": {"first_changed": 5, "changed": 4},
            "keypad1": {"first_changed": 5, "changed": 4},
            "keypad2": {"first_changed": None, "changed": 0, "keypad2_observed": 5},
            "no_input_control": {"changed": 0},
            "samples_per_field": 801,
            "total_samples": 6408,
        },
        "rights": PROBE_ORACLE_RIGHTS,
    }


def probe_animated_oracle(image: bytes) -> dict[str, object]:
    return {
        "ancestry": "Expected properties are derived from the original literal Z80 program in emit_probe_animated_fixture and the frozen nominal device rules; no emulator output is used as an oracle.",
        "purpose": "Animated-but-unresponsive: alternates the pattern every observed F, never reads a controller port and is silent.",
        "header": _probe_header(),
        "registers": _probe_registers(),
        "vram": _probe_vram(["00"] * 8),
        "expected_picture": {
            "even_field": "every visible pixel is palette index 2",
            "odd_field": "every visible pixel is palette index 4",
            "drawn_rule": "index > 1",
        },
        "ram": {
            "setup_marker": "60ff",
            "setup_marker_value": "a5",
            "observed_f_count_low": "6100",
            "observed_f_count_high": "6101",
            "pattern_state_next_field": "6102",
            "pattern_state_encoding": "0 = eight ff rows are in VRAM (index 2), 1 = eight 00 rows are in VRAM (index 4)",
        },
        "silence": {"psg_writes": [], "expected_nonzero_samples": 0},
        "input": {"controller_reads": [], "input_read_opcodes_absent": True},
        "opcode_scan": {
            "db_e0_count": count_opcode_pairs(image, 0xDB, 0xE0),
            "d3_e0_count": count_opcode_pairs(image, 0xD3, 0xE0),
        },
        "timing": _probe_timing(),
        "parity": {
            "initial_pattern": "00",
            "settled_field_parity": "even field = ff (index 2), odd field = 00 (index 4)",
            "field_marker_offset": "6102 holds the pattern state currently in VRAM; it is 1 after setup and 1 after eight observed F events",
        },
        "harness_scenario": {
            "fields": 8,
            "trials": ["fire", "keypad1", "keypad2"],
            "control_vs_trial_changed": 0,
            "self_changed": 6,
            "nonzero_samples": 0,
        },
        "rights": PROBE_ORACLE_RIGHTS,
    }


def av_oracle() -> dict[str, object]:
    return {
        "ancestry": "Expected RAM, PCM and pixels are derived from original emitted Z80 instructions, the frozen nominal device rules, and Graphics I tables; no emulator output is used as an oracle.",
        "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        "ram": {
            "nmi_handler": "6000",
            "p1_joystick": "6080",
            "p2_joystick": "6081",
            "p1_keypad": "6082",
            "p2_keypad": "6083",
            "completed_scans_low": "6084",
            "completed_scans_high": "6085",
            "nmi_count_low": "6090",
            "nmi_count_high": "6091",
            "last_acknowledged_status": "6092",
            "sound_ready_marker": "60f0",
            "sound_ready_value": "34",
            "setup_marker": "60ff",
            "setup_marker_value": "a5",
            "stack_top": "7fff",
        },
        "audio": {
            "port_low_byte": "e0",
            "boot_writes_in_order": ["3f", "84", "03", "90"],
            "accepted_guest_ticks": [40, 91, 142, 193],
            "schedule_basis": "Reset JP is 11 T-states including the established one-M1 wait; LD SP,nn and LD A,n are 11 and 8; OUT (n),A raises its I/O write request on its 10th T-state (a 5 T-state opcode fetch with its wait, a 3 T-state operand read, then the second I/O clock). The acceptance T is busy edge 1, leaving 31 held samples, then 2 remaining I/O T-states, before the next instruction. Thus the four write acceptances are 40, 91, 142 and 193. An earlier schedule of 38, 87, 136 and 185 did not agree with the bus trace; these figures were checked against it.",
            "tone0_period": 52,
            "tone0_attenuation": 0,
            "first_period52_toggle_tick": 832,
            "sample_rate_hz": 48000,
            "sample_ticks": [75, 150, 224, 299, 373, 448, 523, 597, 672, 746, 821, 895, 970],
            "samples_at_sample_ticks": [0, 0, -1771, -4096, -4096, -4096, -4096, -4096, -4096, -4096, -4096, 2988, 4096],
            "expectation_basis": "Each sample averages the mix over its ticks. Volume is disabled at sample ticks 75 and 150, enabled at 193, and tone output first toggles at 832. Expected integers follow the declared model mixer and are not analog or physical-board measurements.",
        },
        "nmi": {
            "status_port": "a1",
            "acknowledged_status_value": "80",
            "handler": "Reads real VDP status, stores the F flag byte, increments the 16-bit NMI count, preserves AF and returns with RETN.",
            "first_active_end_tick": 43776,
            "second_active_end_tick": 103512,
            "first_completed_field_tick": 59736,
            "second_completed_field_tick": 119472,
            "nmi_and_scan_counts_at_second_field": 2,
        },
        "scan": {
            "joystick_strobe": "c0",
            "keypad_strobe": "80",
            "port_reads": ["e0", "e2"],
            "guest_nops_after_each_strobe": 10,
            "nominal_t_states_per_nop": 4,
            "neutral_raw_bytes_in_ram_order": ["7f", "7f", "7f", "7f"],
            "counter_increment": "After all four RAM bytes and all four eight-row indicators are updated.",
        },
        "vram": {
            "pattern_base": "0000",
            "blank_rows": 8,
            "indicator_patterns": ["0008", "0010", "0018", "0020"],
            "first_names": ["01", "02", "03", "04"],
            "remaining_names": 764,
            "remaining_name_value": "00",
            "color_base": "3fc0",
            "color_byte": "24",
            "sat_base": "1b00",
            "first_sat_y": "d0",
            "registers": {"r0": "00", "r1": "60", "r2": "06", "r3": "ff", "r4": "00", "r5": "36", "r7": "04"},
        },
        "expected_pixel": "After two fields with neutral input, the four first-row tiles repeat 7f MSB first: x=0 within each tile is palette index 4, x=1..7 is index 2, and every other pixel is index 4. Other input vectors substitute their four RAM bytes under the same Graphics I rule.",
        "scope": "One coordinated original guest exercises CPU PSG writes, copied PCM, controller RAM, full indexed pixels and real VDP NMI acknowledgement; no physical-board, ordinary BIOS or retail-software claim.",
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--out-dir", type=Path, required=True)
    parser.add_argument("--include", type=Path, required=True)
    args = parser.parse_args()
    args.out_dir.mkdir(parents=True, exist_ok=True)
    args.include.parent.mkdir(parents=True, exist_ok=True)

    shim, cartridge = emit_fixtures()
    video = emit_video_fixture()
    input_fixture = emit_input_fixture()
    adapter_input_fixture = emit_input_fixture(header=True)
    adapter_refused_fixture = emit_adapter_refused_fixture()
    av_fixture = emit_av_fixture()
    game_fixture = emit_gem_grid_fixture()
    relay = emit_signal_relay()
    probe_static = emit_probe_static_fixture()
    probe_responsive = emit_probe_responsive_fixture()
    probe_animated = emit_probe_animated_fixture()
    (args.out_dir / "signal-relay.bin").write_bytes(relay)
    game_counter_wrap_fixture = emit_gem_grid_fixture(0xFFFC)
    boot_fixtures = emit_boot_fixtures()
    bios_like_fixtures = {
        "bios-like-firmware.bin": emit_bios_like_firmware(0xB0),
        "bios-like-cart.bin": emit_bios_like_cart(marker=0xC7, enable_nmi=True),
        "bios-like-refused-firmware.bin": emit_bios_like_firmware(0xD3, refused=True),
        "bios-like-bad-header-cart.bin": emit_bios_like_cart(
            signature=b"\x00\xAA", marker=0x5D, enable_nmi=True),
        "bios-like-no-nmi-firmware.bin": emit_bios_like_firmware(0xB1),
        "bios-like-no-nmi-cart.bin": emit_bios_like_cart(marker=0xC8, enable_nmi=False),
    }
    sized_fixtures = {
        "cartridge-8k.bin": emit_sized_cartridge(8192),
        "cartridge-16k.bin": emit_sized_cartridge(16384),
        "cartridge-24k.bin": emit_sized_cartridge(24576),
    }
    megacart_fixture = emit_megacart_cartridge()
    sprite_fixture = emit_sprite_status_fixture()
    graphics_ii_fixture = emit_graphics_ii_fixture()
    av_evidence = av_test_evidence(av_fixture)
    shim_path = args.out_dir / "shim.bin"
    cartridge_path = args.out_dir / "cartridge.bin"
    video_path = args.out_dir / "video.bin"
    input_path = args.out_dir / "input.bin"
    adapter_input_path = args.out_dir / "adapter-input.bin"
    adapter_refused_path = args.out_dir / "adapter-refused.bin"
    av_path = args.out_dir / "av.bin"
    game_path = args.out_dir / "gem-grid.bin"
    game_counter_wrap_path = args.out_dir / "gem-grid-counter-wrap.bin"
    probe_static_path = args.out_dir / "probe-static.bin"
    probe_responsive_path = args.out_dir / "probe-responsive.bin"
    probe_animated_path = args.out_dir / "probe-animated.bin"
    generated_manifest = args.out_dir / "manifest.generated.json"
    shim_path.write_bytes(shim)
    cartridge_path.write_bytes(cartridge)
    video_path.write_bytes(video)
    input_path.write_bytes(input_fixture)
    adapter_input_path.write_bytes(adapter_input_fixture)
    adapter_refused_path.write_bytes(adapter_refused_fixture)
    av_path.write_bytes(av_fixture)
    game_path.write_bytes(game_fixture)
    game_counter_wrap_path.write_bytes(game_counter_wrap_fixture)
    probe_static_path.write_bytes(probe_static)
    probe_responsive_path.write_bytes(probe_responsive)
    probe_animated_path.write_bytes(probe_animated)
    for name, image in boot_fixtures.items():
        (args.out_dir / name).write_bytes(image)
    for name, image in bios_like_fixtures.items():
        (args.out_dir / name).write_bytes(image)
    for name, image in sized_fixtures.items():
        (args.out_dir / name).write_bytes(image)
    (args.out_dir / "cartridge-megacart-64k.bin").write_bytes(megacart_fixture)
    (args.out_dir / "video-sprites.bin").write_bytes(sprite_fixture)
    (args.out_dir / "video-graphics-ii.bin").write_bytes(graphics_ii_fixture)
    args.include.write_text(c_array("cv_original_synthetic_shim", shim), encoding="ascii")

    script_bytes = Path(__file__).read_bytes()
    boot_source = Path(__file__).resolve().parents[1] / "tests/consumer/boot.c"
    boot_source_sha256 = digest(boot_source.read_bytes())
    manifest = {
        "schema": 1,
        "emitter": "fixtures/emit.py",
        "runtime": f"{platform.python_implementation()} {platform.python_version()}",
        "invocation": "python3 fixtures/emit.py --out-dir <output-dir> --include <build-dir>/shim.inc",
        "source_sha256": digest(script_bytes),
        "artifacts": {
            "shim.bin": {"size": len(shim), "sha256": digest(shim)},
            "cartridge.bin": {"size": len(cartridge), "sha256": digest(cartridge)},
            "video.bin": {"size": len(video), "sha256": digest(video)},
            "input.bin": {"size": len(input_fixture), "sha256": digest(input_fixture)},
            "adapter-input.bin": {"size": len(adapter_input_fixture),
                                  "sha256": digest(adapter_input_fixture)},
            "adapter-refused.bin": {"size": len(adapter_refused_fixture),
                                    "sha256": digest(adapter_refused_fixture)},
            "av.bin": {"size": len(av_fixture), "sha256": digest(av_fixture)},
            "signal-relay.bin": {"size": len(relay), "sha256": digest(relay)},
            "gem-grid.bin": {"size": len(game_fixture), "sha256": digest(game_fixture)},
            "gem-grid-counter-wrap.bin": {
                "size": len(game_counter_wrap_fixture),
                "sha256": digest(game_counter_wrap_fixture),
            },
            **{name: {"size": len(image), "sha256": digest(image)}
               for name, image in boot_fixtures.items()},
            **{name: {"size": len(image), "sha256": digest(image)}
               for name, image in bios_like_fixtures.items()},
            **{name: {"size": len(image), "sha256": digest(image)}
               for name, image in sized_fixtures.items()},
            "cartridge-megacart-64k.bin": {"size": len(megacart_fixture),
                                           "sha256": digest(megacart_fixture)},
            "video-sprites.bin": {"size": len(sprite_fixture), "sha256": digest(sprite_fixture)},
            "video-graphics-ii.bin": {"size": len(graphics_ii_fixture),
                                      "sha256": digest(graphics_ii_fixture)},
            "probe-static.bin": {"size": len(probe_static), "sha256": digest(probe_static)},
            "probe-responsive.bin": {"size": len(probe_responsive),
                                     "sha256": digest(probe_responsive)},
            "probe-animated.bin": {"size": len(probe_animated),
                                   "sha256": digest(probe_animated)},
        },
        "oracle": {
            "source": "documented Z80 instruction encodings and semantics in emit.py",
            "ram_literals": {"080": "37", "081": "c4", "082": "6d", "0ff": "a5"},
        },
        "cartridge_oracle": {
            "source": "Literal Z80 instructions in emit_sized_cartridge plus the deterministic filler formula.",
            "fill_formula": "(index * 37 + (size >> 8) + 0x5a) & 0xff",
            "entry": "8010",
            "ram": {
                "first_read": "6080",
                "last_read": "6081",
                "above_extent_read": "6082",
                "dfff_read": "6083",
                "e000_read": "6084",
                "ffff_read": "6085",
                "completion": "60ff",
                "completion_value": "a5",
            },
            "sizes": {
                "8192": {
                    "last_address": "9fff",
                    "last_byte": "55",
                    "above_extent_address": "a000",
                    "above_extent_byte": "ff",
                },
                "16384": {
                    "last_address": "bfff",
                    "last_byte": "75",
                    "above_extent_address": "c000",
                    "above_extent_byte": "ff",
                },
                "24576": {
                    "last_address": "dfff",
                    "last_byte": "95",
                    "above_extent_address": "e000",
                    "above_extent_byte": "ff",
                    "unmapped_e000": "ff",
                    "unmapped_ffff": "ff",
                },
            },
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        },
        "megacart_oracle": {
            "source": "Literal Z80 instructions in emit_megacart_cartridge plus the declared MegaCart mapping; not computed by the core.",
            "bank_size": 16384,
            "bank_fill": "banks 0, 1 and 2 are filled with $a0, $a1 and $a2 with $b0, $b1 and $b2 at bank offset $3000; bank 3 is the fixed code bank, $ff outside its header, code, $b3 at offset $3000 and $c3 at offset $3fff",
            "ram": {"6080": "a0", "6081": "a1", "6082": "a1", "6083": "a2", "6084": "a2",
                    "6085": "a1", "6086": "a0", "6087": "a0", "6088": "55", "6089": "b3",
                    "608a": "c3", "608b": "b2", "608c": "b1", "608d": "b3"},
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        },
        "video_sprites_oracle": {
            "source": "Literal Z80 instructions in emit_sprite_status_fixture plus documented Graphics I sprite/status rules.",
            "registers": {"r0": "00", "r1": "40", "r2": "06", "r3": "ff",
                          "r4": "00", "r5": "36", "r6": "02", "r7": "04"},
            "vram": {
                "pattern_0_rows": ["00"] * 8,
                "sprite_pattern_base": "1000",
                "sprite_patterns": ["00", "01", "02", "03", "04"],
                "sprite_pattern_rows": ["ff"] * 8,
                "color_base": "3fc0",
                "color_byte": "24",
                "sat_base": "1b00",
            },
            "sprite_entries": [
                {"entry": 0, "y": "1f", "x": "00", "name": "00", "color": "0a"},
                {"entry": 1, "y": "1f", "x": "04", "name": "01", "color": "0c"},
                {"entry": 2, "y": "1f", "x": "10", "name": "02", "color": "0d"},
                {"entry": 3, "y": "1f", "x": "18", "name": "03", "color": "0e"},
                {"entry": 4, "y": "1f", "x": "20", "name": "04", "color": "0f"},
                {"entry": 5, "y": "d0", "terminator": True},
            ],
            "ram": {"first_status": "6081", "second_status": "6082", "completion": "60ff"},
            "expected_first_status": "64",
            "expected_second_status": "04",
            "sprite_row": 32,
            "row_32_pixels": {
                "x_0_7": 10,
                "x_8_11": 12,
                "x_12_15": 4,
                "x_16_23": 13,
                "x_24_31": 14,
                "x_32_39": 4,
                "remaining": 4,
            },
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        },
        "video_graphics_ii_oracle": {
            "source": "Literal Z80 instructions in emit_graphics_ii_fixture plus documented Graphics II block/color addressing.",
            "registers": {"r0": "02", "r1": "40", "r2": "06", "r3": "ff",
                          "r4": "03", "r5": "36", "r6": "00", "r7": "04"},
            "vram": {
                "sat_base": "1b00",
                "first_sat_y": "d0",
                "pattern_rows": {
                    "0000": "ff", "0007": "00",
                    "0800": "0f", "0807": "ff",
                    "1000": "f0", "1007": "00",
                },
                "color_rows": {
                    "2000": "21", "2007": "0a",
                    "2800": "43", "2807": "70",
                    "3000": "65", "3007": "0b",
                },
            },
            "rows": {
                "0": "all 2",
                "63": "all 10",
                "64": "(x&7)<4 ? 3 : 4",
                "127": "all 7",
                "128": "(x&7)<4 ? 6 : 5",
                "191": "all 11",
            },
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
        },
        "video_oracle": {
            "source": "Literal Z80 writes in emit_video_fixture plus documented Graphics I pattern/color/name addressing.",
            "vram": {"pattern_base": "0000", "pattern_0_rows": ["f0"] * 8,
                     "color_base": "3fc0", "color_byte": "24", "name_base": "1800",
                     "name_bytes": 768, "name_value": "00", "sat_base": "1b00",
                     "first_sat_y": "d0"},
            "registers": {"r0": "00", "r1": "60", "r2": "06", "r3": "ff",
                          "r4": "00", "r5": "36"},
            "expected_pixel": "For every y in [0,192), index 2 when x modulo 8 is below 4, otherwise index 4.",
            "nmi": {"handler_address": "6000", "status_port": "a1", "counter_address": "6080",
                    "expected_counter_at_second_field": "02"},
            "timing": {"first_completed_field_tick": 59736, "second_completed_field_tick": 119472,
                       "first_nmi_tick": 43776, "second_nmi_tick": 103512},
        },
        "input_oracle": {
            "source": "Literal instructions in emit_input_fixture scan ports E0/E2 after joystick/keypad strobes, store the four raw bytes, and copy each to eight rows of its named Graphics I pattern.",
            "rights": "Original project-authored guest and generated bytes; no external assets or protected firmware/game bytes; Apache-2.0.",
            "ram": {"p1_joystick": "6080", "p2_joystick": "6081", "p1_keypad": "6082", "p2_keypad": "6083", "completed_scans_low": "6084", "completed_scans_high": "6085", "setup_marker": "60ff", "setup_marker_value": "a5"},
            "scan": {"joystick_strobe": "c0", "keypad_strobe": "80", "port_reads": ["e0", "e2"], "guest_nops_after_each_strobe": 10, "nominal_t_states_per_nop": 4, "counter_increment": "After all four RAM bytes and their four eight-row patterns are written."},
            "registers": {"r0": "00", "r1": "40", "r2": "06", "r3": "ff", "r4": "00", "r5": "36", "r7": "04"},
            "vram": {"pattern_base": "0000", "blank_pattern_bytes": 8, "indicator_pattern_addresses": ["0008", "0010", "0018", "0020"], "rows_per_indicator": 8, "name_base": "1800", "first_names": ["01", "02", "03", "04"], "remaining_names": 764, "remaining_name_value": "00", "color_base": "3fc0", "color_byte": "24", "sat_base": "1b00", "first_sat_y": "d0"},
            "acceptance_vector_raw": ["3e", "73", "7d", "36"],
            "expected_pixel": "For y<8 and x<32, select raw byte [3e,73,7d,36][x/8], MSB first within its tile; a set bit is palette index 2 and a clear bit is index 4. Every other pixel is palette index 4.",
            "oracle_ancestry": "Raw bytes are independently derived from the frozen active-low direction/keypad table and selected-fire policy; the image rule follows the fixed Graphics I pattern/name/color layout, not guest-observed output.",
        },
        "av_oracle": av_oracle(),
        "probe_static_oracle": probe_static_oracle(probe_static),
        "probe_responsive_oracle": probe_responsive_oracle(probe_responsive),
        "probe_animated_oracle": probe_animated_oracle(probe_animated),
        "av_test_evidence": av_evidence,
        "game_oracle": {
            "source": "Original authored Graphics I geometric tiles, board literals, and normal-firmware header guest in emit.py; independent C state/frame/audio expectations are sourced from docs/gem-grid.md.",
            "consumer_source": {
                "path": "tests/consumer/game.c",
                "sha256": digest((Path(__file__).resolve().parents[1] / "tests/consumer/game.c").read_bytes()),
                "role": "Installed-only public normal-firmware game consumer and independent TITLE/play oracle.",
            },
            "rules": {
                "path": "docs/gem-grid.md",
                "sha256": digest((Path(__file__).resolve().parents[1] / "docs/gem-grid.md").read_bytes()),
            },
            "rights": "Original project-authored guest, model, rules and generated bytes; no imported assets or protected firmware/game bytes; Apache-2.0.",
            "header": {"size": 32768, "signature": "55aa", "entry_pointer_address": "800a", "entry": "8100"},
            "initialization": {"psg_writes": ["3f", "84", "03", "9f"], "vdp_mode": "Graphics I", "name_table": "1800", "pattern_table": "0000", "color_table": "3fc0", "sat": "1b00"},
            "title": {"frames": 4, "guest_ticks": 238944, "literal_poll_count": 4},
            "state_bytes": {
                "6100": "mode: 0 title, 1 play, 2 win, 3 loss",
                "6101": "player x",
                "6102": "player y",
                "6103": "score",
                "6104": "collected-gem bit mask",
                "6105": "previous direction snapshot",
                "6106": "previous left-fire state",
                "6107": "last semantic event",
                "6108-6109": "little-endian VDP status poll count; wraps and survives restart",
            },
            "scenario_names": [
                "start", "hold_release", "win", "loss", "restart_win", "restart_loss",
                "bounds_north", "bounds_east", "bounds_south", "bounds_west", "hazard_4_4",
                "hazard_9_2", "revisit_gem_1", "revisit_gem_2", "priority_ne", "priority_nw",
                "priority_es", "priority_sw", "ignored_controls", "terminal_freeze", "fire_history",
            ],
            "scenario_scripts": [
                {"name": name, "script": script, "epochs": len(script)}
                for name, script in (
                    ("start", "FF-"), ("hold_release", "F-EEE-E"),
                    ("win", "F-E-E-S-S-E-E-E-S-S"), ("loss", "F-E-E-E-E"),
                    ("restart_win", "F-E-E-S-S-E-E-E-S-SFF-E"),
                    ("restart_loss", "F-E-E-E-EFF-E"), ("bounds_north", "FN-N"),
                    ("bounds_east", "FNE-E-E-E-E-E-E-E-E-E-E"),
                    ("bounds_south", "F-W-S-S-S-S-S-S-S"), ("bounds_west", "F-W-W"),
                    ("hazard_4_4", "F-E-E-S-S-S-E"),
                    ("hazard_9_2", "F-E-S-E-E-E-E-E-E-E"),
                    ("revisit_gem_1", "F-E-EW-E"), ("revisit_gem_2", "F-E-ES-SNS"),
                    ("priority_ne", "F-E-S-A"), ("priority_nw", "F-E-S-B"),
                    ("priority_es", "F-E-S-C"), ("priority_sw", "F-E-S-D"),
                    ("ignored_controls", "IJI"),
                    ("terminal_freeze", "F-E-E-E-EE-S-W--"),
                    ("fire_history", "Hh_h_h_h_h-F"),
                )
            ],
            "counter_rollover": {
                "fixture": "gem-grid-counter-wrap.bin",
                "initial_poll_count": "fffc",
                "field2_poll_count": "fffe",
                "transition": ["ffff", "0000"],
                "observed_at_fields": [3, 4],
                "title_settle_fields": 4,
                "seed_recipe": "emit_gem_grid_fixture(0xFFFC); two source-audited startup polls advance to FFFE before the fixed third/fourth field observations; all normal guest increment code remains shared with gem-grid.bin",
            },
            "replay_scenario_names": [
                "start", "hold_release", "win", "loss", "restart_win", "restart_loss",
                "bounds_north", "bounds_east", "bounds_south", "bounds_west", "hazard_4_4",
                "hazard_9_2", "revisit_gem_1", "revisit_gem_2", "priority_ne", "priority_nw",
                "priority_es", "priority_sw", "ignored_controls", "terminal_freeze", "fire_history",
            ],
            "replay_schedules": [
                "fresh", "fresh_repeat", "split", "interleaved_primary", "interleaved_survivor",
            ],
            "result_groups": [
                "header_boot", "title", "start", "hold_release", "win", "loss",
                "restart_win", "restart_loss", "bounds", "priority", "terminal_freeze",
                "fire_history", "independent_pixels", "independent_audio",
                "fresh_replay", "split_replay", "interleaved_replay", "indexed_pcm",
                "stable_frames", "instance_isolation", "counter_rollover",
            ],
            "timing": {
                "input_epoch_ticks": 119472,
                "tone_period": 52,
                "first_toggle_tick": 832,
                "setup_bound_ticks": 600,
                "max_event_render_name_cells": 8,
                "event_render_code_instructions": 485,
                "event_render_repeated_helper_instructions": {
                    "hazard_check": 22,
                    "collectible_check": 37,
                    "scratch_cell": 19,
                    "seven_repeated_name_cells": 63,
                },
                "event_render_instruction_envelope": 626,
                "event_render_instruction_charge_ticks": 20,
                "event_render_ready_outputs": 25,
                "event_render_ready_interval_ticks": 32,
                "event_render_bound_ticks": 13320,
                "event_render_blank_budget_ticks": 15960,
                "event_render_bound_basis": "Static decoding finds 485 instructions in the emitted event-code span; the reachable event call graph adds 22 hazard-check, 37 collectible-check, 19 scratch-cell, and seven repeated 9-instruction name-cell bodies, for a 626-instruction envelope. Charge 20 T-states per instruction and reserve a full 32-cycle READY interval for each of 24 VDP cell writes and the PSG cue: 626*20 + 25*32 = 13320, below the 15960-tick blank interval.",
            },
            "rights_and_limits": "Original asset-free Apache-2.0 qualification; no stock firmware, retail-title, physical-console, or analog-audio claim.",
        },
        "boot_oracle": {
            "source": "Original project-authored reset code, Z80 instruction encodings, ColecoVision header bytes, and public RAM observations.",
            "consumer_source": {
                "path": "tests/consumer/boot.c",
                "sha256": boot_source_sha256,
                "role": "Installed-only public API boot and literal guest oracle.",
            },
            "profile": "base-ntsc",
            "reset": {
                "entry": "0000",
                "instructions": ["DI", "LD SP,$73F0"],
                "vdp_register_1": {"port": "a1", "value": "00", "interrupt_enable": False},
                "polling": True,
                "nmi_forwarding": False,
            },
            "header": {
                "address": "8000",
                "signature": "55aa",
                "entry_pointer_address": "800a",
                "pointer_byte_order": "little-endian",
                "accepted_range": "8000-ffff",
                "direct_entry_guard": "HALT at 8002 after the two signature bytes",
                "transfer": "JP (HL) after signature and range validation",
            },
            "ram_literals": {
                "firmware_start": {"address": "6000", "firmware.bin": "a1", "firmware-alt.bin": "b2"},
                "startup_counter": {"address": "6001", "first_run": "01"},
                "cartridge_entry": {"address": "6002", "boot-a.bin": "31", "boot-b.bin": "62"},
                "post_call_return": {"address": "6003", "value": "c3"},
                "validation_error": {"address": "6004", "bad_signature": "e1", "bad_pointer": "e2"},
                "stack_pointer": {"address": "6006", "low": "f0", "high": "73"},
                "completion": {"address": "60ff", "value": "a5"},
            },
            "entry_targets": {"boot-a.bin": "8120", "boot-b.bin": "8350"},
            "work_budget": {
                "per_negative_attempt_guest_ticks": 8192,
                "advance_slice_guest_ticks": 256,
                "accepted_api_status": "CV_STATUS_OK",
                "exhaustion_stop_reason": "CV_ADVANCE_BUDGET_EXHAUSTED",
                "semantic_success_requires": "A fresh startup counter, the exact header-selected entry marker, and the final completion literal.",
                "repeat_epochs": ["fresh", "reset", "replacement", "isolated"],
            },
            "negative_controls": {
                "firmware-loop.bin": {
                    "recipe": "JP 0000 from reset; exact-size firmware creation is accepted.",
                    "expected_ram": {"6000": "00", "6001": "00", "6002": "00",
                                     "6003": "00", "6004": "00", "6006": "00",
                                     "6007": "00", "60ff": "00"},
                },
                "boot-bad-signature.bin": {
                    "recipe": "Only signature byte 8000 differs from boot-a (00 instead of 55).",
                    "expected_ram": {"6000": "a1", "6001": "01", "6002": "00",
                                     "6003": "c3", "6004": "e1", "6006": "f0",
                                     "6007": "73", "60ff": "00"},
                },
                "boot-bad-pointer.bin": {
                    "recipe": "Only the little-endian header pointer changes to out-of-range 7fff.",
                    "expected_ram": {"6000": "a1", "6001": "01", "6002": "00",
                                     "6003": "c3", "6004": "e2", "6006": "f0",
                                     "6007": "73", "60ff": "00"},
                },
                "boot-loop-entry.bin": {
                    "recipe": "Valid 55aa header points to an intentional JP 8120 loop.",
                    "expected_ram": {"6000": "a1", "6001": "01", "6002": "00",
                                     "6003": "c3", "6004": "00", "6006": "f0",
                                     "6007": "73", "60ff": "00"},
                },
            },
            "rights": "Original project-authored source and generated bytes; no imported firmware, font, assets, or protected content; Apache-2.0.",
        },
        "bios_model_oracle": {
            "scope": "Synthetic BIOS-like startup model test; not stock-BIOS evidence.",
            "firmware": {"size": 8192, "reset_entry": "0000", "nmi_vector": "0066",
                         "handler": "0100", "main": "0200"},
            "header": {"signature": "55aa", "entry_pointer_address": "800a", "entry": "8100"},
            "registers": {"firmware_r1": "c0", "positive_cart_r1": "e0"},
            "ram": {"firmware_identity": "6000", "entry_marker": "6002",
                    "validation_error": "6004", "status": "6080",
                    "nmi_counter": "6081-6082", "completion": "60ff"},
            "timing": {"first_completed_field_tick": 59736,
                       "second_completed_field_tick": 119472,
                       "first_nmi_tick": 43776},
            "title": {"name_base": "1800", "pattern_base": "0000", "color_base": "3fc0",
                      "pattern_row": "f0", "color_byte": "24",
                      "pixel_rule": "x modulo 8 below 4 is index 2, otherwise index 4"},
            "controls": {
                "bios-like-refused-firmware.bin":
                    "sets R0=$01 and R1=$40 and loops without entering a cart; the field is refused as ExternalVideo",
                "bios-like-bad-header-cart.bin":
                    "carries 00 AA; the positive firmware writes the $E1 validation marker and never enters",
                "bios-like-no-nmi-firmware.bin + bios-like-no-nmi-cart.bin":
                    "sets the entry and completion markers but leaves VDP IE off, so the NMI counter stays zero",
            },
            "rights": "Original project-authored model fixtures; no stock firmware or protected bytes.",
        },
    }
    generated_manifest.write_text(json.dumps(manifest, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

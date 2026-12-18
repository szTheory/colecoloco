# Gem Grid

Gem Grid is an original, asset-free 32 KiB ColecoVision cartridge emitted by
`fixtures/emit.py`. Its `$55AA` header at `$8000` points to `$8100`; the
admitted replacement firmware validates that header and transfers control.
The game uses only base NTSC Graphics I, geometric tiles, standard P1 joystick
input, public RAM observation and PSG tone channel 0. It makes no BIOS calls.

The board is 12 by 8 cells, with world coordinates `x=0..11` and `y=0..7`;
the fixed border is outside it at `x=-1/12` and `y=-1/8`. The player starts at
`(1,1)`, gems are at `(3,1)`, `(3,3)` and `(6,5)`, and hazards are at `(5,1)`,
`(4,4)` and `(9,2)`. A new cardinal press moves one cell with north, east,
south, west priority. Held directions do not repeat; neutral rearms them.
Gems score once, the third gem wins, a hazard loses, and only moves that leave
the 12 by 8 world are blocked. A new left-fire edge starts or restarts;
terminal state otherwise freezes. Right fire and keypad are ignored.

The frozen boundary scripts enter each edge cell and then attempt one move
through its outer wall: `bounds_north` enters `(1,0)` and blocks north;
`bounds_east` enters `(11,0)` and blocks east; `bounds_south` enters `(0,7)`
and blocks south; `bounds_west` enters `(0,1)` and blocks west. These literal
endpoints follow the written world-coordinate rules.

Each logical input snapshot is held for 119,472 guest T-states, spanning two
completed fields. The guest samples after each VDP status poll, updates state
before rendering, and retains its last semantic event through neutral and held
polls. Direction presses are rising edges with north, east, south, west
priority; a neutral snapshot rearms held directions. Left fire starts and
restarts on a rising edge. Right fire and keypad input do not affect play.

The independent model advances once for each status poll, then the consumer
checks all ten state bytes after every logical input epoch: `$6100` mode (0
title, 1 play, 2 win, 3 loss), `$6101` x, `$6102` y, `$6103` score, `$6104`
collected-gem mask, `$6105` previous directions, `$6106` previous left-fire
state, `$6107` last event, and `$6108..$6109` the little-endian poll count.
Event values are 1 start, 2 move, 3 collect, 4 win, 5 loss, 6 restart, and 7
blocked move. The poll count wraps naturally and survives restart. Graphics I
tiles, palette groups, borders, HUD, overlays and terminal marks are defined
directly in the emitter and independently modeled in `tests/consumer/game.c`.

The frozen play inventory covers 21 scenarios: `start`, `hold_release`, `win`,
`loss`, `restart_win`, `restart_loss`, `bounds_north`, `bounds_east`,
`bounds_south`, `bounds_west`, `hazard_4_4`, `hazard_9_2`, `revisit_gem_1`,
`revisit_gem_2`, `priority_ne`, `priority_nw`, `priority_es`, `priority_sw`,
`ignored_controls`, `terminal_freeze`, and `fire_history`. Fourteen base result
groups close the semantic proof: `header_boot`, `title`, `start`,
`hold_release`, `win`, `loss`, `restart_win`, `restart_loss`, `bounds`,
`priority`, `terminal_freeze`, `fire_history`, `independent_pixels`, and
`independent_audio`. Six replay result groups prove all 21 frozen timelines:
`fresh_replay`, `split_replay`, `interleaved_replay`, `indexed_pcm`,
`stable_frames`, and `instance_isolation`. Each timeline uses five named
schedules: `fresh`, `fresh_repeat`, `split`, `interleaved_primary`, and
`interleaved_survivor`. They apply identical inputs and observe identical ticks
through the complete named scenario. The split schedule places boundaries
around sample, vblank, field, input and publication ticks, and validates
zero-sample block metadata without adding samples. Interleaved primary proves
the same named-script prefix before destruction; the surviving handle's neutral
continuation is compared separately with a solo fresh continuation. Every
named replay interval is copied before that handle's next advance, and every
logical epoch checks the full semantic state and all 49,152 palette-index
pixels. PCM comparison uses absolute sample indices across the entire capture.
The consumer also copies each PCM block immediately and checks metadata plus
its late 256-sample window against the reset-origin period-52 tone at the
model's declared Q12 gains, each sample being the truncated average of that
square wave over the sample's CPU ticks.

The final proof group separately admits `gem-grid-counter-wrap.bin`, a
source-built variant whose guest initialization seeds only `$6108..$6109` to
`FFFC`. The four source-audited startup field polls reach `FFFE` at field 2,
`FFFF` at field 3 and `0000` at field 4. The complete TITLE frame is checked
when it settles at field 4. No private RAM mutation or extended wrap run is
used.

The installed consumer reads exact firmware and game extents, uses only
`ColecoLoco::core` public APIs, checks complete indexed frames and copies PCM
blocks immediately after each advance. The expected state, pixels and late
audio windows come from the written rules and literals, not guest observations
or generated image bytes. PSG setup writes `3F 84 03 9F` immediately after
stack setup; its conservative bound is below 600 guest ticks, before the
period-52 first toggle at tick 832. The largest event redraw is restart, with
eight name-table cells. Static decoding finds 485 instructions in the emitted
event-code span; the reachable event call graph adds 22 hazard-check, 37
collectible-check, 19 scratch-cell and seven repeated nine-instruction
name-cell bodies, for a 626-instruction envelope. Charging 20 T-states per
instruction and a full 32-cycle READY interval for each of 24 VDP cell writes
and the PSG cue gives a 13,320-tick event bound, below the 15,960-tick blank
interval. Input-event cues use the literal Q12 gains in the independent
consumer model.

The source, guest and generated bytes are original project-authored work under
the Apache License, Version 2.0, with no imported assets or protected
firmware/game bytes. This evidence qualifies the named replacement-firmware
guest and deterministic API behavior;
it does not claim stock firmware, retail-title, physical-console, analog-audio,
GUI or broad ColecoVision compatibility.

The offline package check repeats the independent rules, state, indexed-frame
and PCM proof from installed data after installation, prefix relocation and
archive extraction. Before the extracted positive run, it removes or changes
the admitted `gem-grid.bin`, copied `tests/consumer/game.c` oracle and this rules
copy in six separate controls. Each must refuse during admission before a
consumer launch; the exact bytes are restored and the full payload is readmitted
before one build of the eight default consumers. The retained schema-2 local
report binds the archive, target and payload to actual archive-labelled boot,
game and A/V results, the six refusal outcomes, and finite positive elapsed
time. See [verification and evidence](verification.md) for its command and
limits; the result is not hardware, GUI, stock-BIOS or retail-title evidence.

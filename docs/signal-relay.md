# Signal Relay

Signal Relay is an original two-player arrow race for base NTSC. Plug in two
standard controllers. Either player's left fire starts the match. Each lane
shows its current score and the next direction to press. Player 1 starts with
left, Player 2 with right. Each correct press scores one point and reverses
that player's arrow. The first to three wins. If both reach three in the same
guest field, the result is a draw. After a win or draw, either player can
restart with a fresh left-fire press. A direction held through start or restart must be released
or changed before it can score. Up, down, keypad and right fire do not score.

## Cartridge and reproducibility

Run the diagnostic fixture emitter with Python 3.10 or later.

```sh
python3 fixtures/emit.py --out-dir build/generated/fixtures --include build/generated/shim.inc
```

The 8,192-byte flat image is `signal-relay.bin`. Its admitted SHA-256 and build
recipe are in [fixtures/manifest.json](../fixtures/manifest.json) in the source
tree or `manifest.json` in installed diagnostic data. The emitter uses the
standard library and its own deterministic Z80 byte emitter. The cartridge
header starts with bytes `55 AA` and names entry `8100` (hex). Use the existing
original `firmware.bin` with the normal-firmware route. The game code, hand-drawn
five-column lettering, rules, oracle, and generated cartridge are original
project work licensed under Apache-2.0, including redistribution. The cartridge
contains no imported artwork, music, firmware or game code.

## Headless qualification

The public API consumer in `tests/consumer/relay.c` uses four fields to settle
the title and two fields for each fixed input snapshot. It checks title,
both winners, draw, in-game and terminal behavior, both restart routes and
score-cue expiry. Fresh runs after the same start compare neutral, Player 1
only and Player 2 only inputs. The rules give the literal expected mode and
two scores in RAM at guest addresses `6100` through `6102` (hex).

The consumer renders its expected frame from the written rules and authored
glyph rows, without reading cartridge data for the expectation. All 49,152
indexed pixels are compared at each landmark. Text uses 40 by 24 cells, each
six pixels by eight, a six-pixel left border and ten-pixel right border.
The sixth column and eighth row of each glyph are blank. The foreground
index is 15 and the background index is 4.

The score cue unmutes tone channel zero for eight field polls. Its period
128 is written before the first toggle, which occurs at guest tick 2,048.
The named PCM event window is the second field of a scoring epoch. The tone is
+4096 on odd 2,048-tick half-periods and -4096 on even half-periods. Each
copied sample `k`, counted from one, is the average of that level over the
ticks after `ceil((k - 1) * 3579545 / 48000)` up to and including
`ceil(k * 3579545 / 48000)`, truncated toward zero. The title, restart and
expired-cue windows expect silence.
Checks compare every sample of each selected block and its metadata.
These expectations describe the emulator's indexed and digital outputs.

Run `python3 tools/check.py --build-dir build` to verify the source build,
the installed diagnostic package and that package after relocation. The
checker mutates a frame expectation and a PCM expectation separately and
rejects a successful consumer run that omits its proof.

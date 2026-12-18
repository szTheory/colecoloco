# Owner probe: try your own cartridges

`colecoloco_probe` is a small local tool. It reads only the folder you name,
runs each BIOS and cartridge candidate headlessly for a short time and prints
one report. Nothing is sent anywhere and nothing is written. The tool never
prints a path, file name, byte or hash, so the whole report is safe to paste.
ColecoLoco includes no BIOS: you supply your own.

## Before you start

- A BIOS file you own, exactly 8192 bytes long.
- A folder with your cartridge files.
- The probe program, which sits next to the libretro core in the unpacked
  release folder.

The no-input control, the held-press trials and their `audio` and `press` lines
need the probe from `0.8.0-preview.2` or later. They are absent from the
`0.8.0-preview.1` probe and earlier releases; a `0.8.0-preview.1` probe exits 2
for `--press-after` or `--no-input` and prints no `audio` or `press` lines.

The probe in the 0.6.0-preview.1 and earlier releases does not run MegaCart
images. The probe in the 0.7.0-preview.1 release, or one built from ColecoLoco
0.7.0 or later source, does. Flat sizes other than 8, 16, 24 and 32 KiB need
ColecoLoco 0.8.0 or later. To build it from source, run this in the source
folder:

```text
cmake -S . -B build
cmake --build build --target colecoloco_probe
```

With the default single-configuration generators on Linux and macOS, the probe
is `build/colecoloco_probe`. Use that path in place of `colecoloco_probe` below.

## Run

`--dir` works on POSIX systems only (Linux and macOS), not on Windows.

```text
colecoloco_probe --dir "<your folder>"
```

Options:

- `--bios "<file>"` names the BIOS. It is needed when the folder holds more
  than one 8192-byte file, because such a file can be the BIOS or an 8K
  cartridge. With no `--bios`, a lone 8192-byte file in the folder is taken
  as the BIOS, so an 8K cartridge needs `--bios` or it is read as the BIOS.
  The `--bios` file is the one file the probe reads from outside the folder
  you name.
- `--frames N` sets how many video fields each cartridge runs, from 1 to 3000.
  The default is 900.
- `--press-after N` overrides the field at which the held-press trials apply
  input. `N` is a 0-based field index. The default is
  `min(300, max(1, frames/2))`. `--press-after 0` and `N >= frames` are usage
  errors (exit 2). It conflicts with `--no-input`.
- `--no-input` runs the no-input control only. The probe prints
  `press_after=none`, emits no press lines, and reports `responded=0 trials=0`.
  It conflicts with an explicit `--press-after`.

## Reading the report

The first line (`probe dir-scan`) gives the field budget, the compiled
`core_version` and its `behavior_revision`. The version comes from the linked
core's build. The behavior revision tracks changes to guest-visible output.
A preview tag identifies the distributed package and can include a suffix such
as `-preview.1`. Record it separately if you know it. The header also reports
`press_after`: the 0-based field index where the held-press trials apply input,
or `none` under `--no-input` or a one-field run with no valid press point.

A `bios` line says whether a BIOS was found (`found`, `missing`, `ambiguous` or
`unreadable`). Each candidate then gets a `row` line, and a `summary` line
closes the report.

A row has these fields:

- `ordinal`: the position of the file in the folder listing (see below).
- `size`: whole KiB rounded up, 1K to 32K, or a MegaCart class: 64K, 128K,
  256K, 512K or 1024K.
- `result`: what happened.
- `frames`: how many fields ran before the run ended.
- `mode`: the video mode on the last field.
- `first_drawn`: the first completed core field with any indexed pixel above 1
  (indices 0 and 1 are black), or `none`. This is a guest field number. Boot
  completion and frontend display timing are separate measurements.
- `reason`: why the core refused, or `none`.
- `stage`: on an error row, where it failed (read, create, load, advance or
  press).

A cartridge is eligible when its control run completed without refusal and
every press trial completed without a press error. A refused control run or any
error row gets only its `row` line; it gets no `audio` or `press` lines and is
excluded from `nonsilent` and `trials`.

Each eligible cartridge also gets one `audio` line. Its `control_*` fields
describe the no-input control run: `control_total` is the PCM sample count,
`control_nonzero` is how many of those samples were not zero, and
`control_first` is the 1-based field number of the first non-zero sample, or
`none`. The `fire_*`, `keypad1_*` and `keypad2_*` fields report the same three
values for each held-press trial. A non-zero count is under the declared mixer
and is not a judgement of audibility.

Each trial also gets a `press` line. `ordinal` is the folder ordinal, `input`
is `fire`, `keypad1` or `keypad2`, `changed` counts the fields at or after the
press point (field number `press_after + 1` and later) whose picture differs
from the control at the same field number, and `first_changed` is the first
such field number, or `none`. `press_after` is a 0-based field index while
`first_changed` and `first_drawn` are 1-based field numbers. The project's
responsive fixture has one-field latency, so its first change is at
`press_after + 2`.

The `summary` line adds `nonsilent`, `responded` and `trials`. `nonsilent`
counts eligible cartridges with a non-zero PCM sample in the control or any
trial, so it is per cartridge. `responded` counts press trials with
`changed > 0`; it is never a cartridge count. `trials` is the number of press
lines: three per eligible cartridge, or zero under `--no-input` and for a
one-field run, which has no press point.

Results:

- `ok`: no refusal, and the last field drew visible pixels.
- `refused`: the core stopped at a feature it does not support. `reason` names it.
- `black`: no refusal, but the last field drew nothing visible. An earlier field
  may have drawn; `first_drawn` still names it.
- `error`: the file could not be read or run. `stage` says where.

Exit codes: 0 means the scan ran, 1 means the folder or the named BIOS could not
be used (cannot be opened, over 4096 entries, or a BIOS that is not 8192
bytes), 2 means a usage problem such as a bad option, and exit code 3 means
the BIOS was missing, unreadable or ambiguous.

`ok` means no refusal and visible pixels drawn on the last field. It is not a
compatibility claim.

## Find the file behind an ordinal

The report withholds names on purpose. On your own machine, ordinal N is line N
of this listing:

```text
LC_ALL=C ls -A1 "<your folder>"
```

Keep that mapping to yourself; do not paste it.

## What to paste

Paste the whole output, including the header. Add the preview tag from the
package name if available.

## Result template

```text
Status: Not run
Date:
Preview tag (if known):
Report header:
Flags used (not the folder):
bios line:
summary line:
Report lines (pasted verbatim, including row, audio and press lines):
Notes:
```

Change "Not run" to the real outcome only after you have run the probe and
pasted its output.

## Limits

- Matching is by size only. Any regular file of 1 to 32768 bytes other than
  the BIOS is run as a flat cartridge, including notes or saves, and each
  counts toward the 256 cartridge limit. Images of 64, 128, 256, 512 or
  1024 KiB are run too. Other files are skipped and counted. At most 256
  cartridges run per scan; the rest are counted as `not_run`.
- A name that starts with `.` (such as `.DS_Store` or a `._` file that macOS
  writes on some drives) is never run or taken as the BIOS. It counts as
  `skipped_other` and keeps its place in the `ls -A1` listing.
- A file with no cartridge header may show only the BIOS screen, so `ok` for it
  is not evidence that a game starts.
- A truncated dump of 32 KiB or less now loads.
- An image of one of those five sizes is run as MegaCart. A different
  bank-switched board of one of those sizes is also loaded as MegaCart, and its
  row says nothing about that board.
- MegaCart behavior follows MAME and is not measured on hardware.
- Other bank-switched boards, the Super Game Module, ADAM and expansion
  hardware are not covered.
- The press trials hold one input, `fire` on port 1, `keypad1` or `keypad2`,
  from the press point to the end of the run. There is no release or tap, and
  no other button or port is tried.
- Named false positives: the BIOS may answer any key, so a change can be the
  BIOS screen; a trial that refuses, or whose picture already diverged before
  the press point, is reported as an error with `stage=press`, not as a
  response; and a stray or DC sample counts as non-zero.
- Named false negatives: an edge-triggered or release-only game, an early or
  late press, a response visible only in audio or RAM, or a run that ends
  before the response can all show no change.
- Each eligible cartridge runs four times: one no-input control plus three
  press trials. A scan can therefore cost up to about four times a single run.
  `--no-input` runs the control only and is the fast baseline.
- The report is not a compatibility claim, not a playability claim and not an
  audibility claim.

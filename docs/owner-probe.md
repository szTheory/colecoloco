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

## Reading the report

The first line is a header (`probe dir-scan`). A `bios` line says whether a BIOS was found
(`found`, `missing`, `ambiguous` or `unreadable`). Each candidate then gets a
`row` line, and a `summary` line closes the report.

A row has these fields:

- `ordinal`: the position of the file in the folder listing (see below).
- `size`: 8K, 16K, 24K or 32K.
- `result`: what happened.
- `frames`: how many fields ran before the run ended.
- `mode`: the video mode on the last field.
- `first_drawn`: the first field that drew a visible pixel, or `none`.
- `reason`: why the core refused, or `none`.
- `stage`: on an error row, where it failed (read, create, load or advance).

Results:

- `ok`: no refusal, and visible pixels were drawn.
- `refused`: the core stopped at a feature it does not support. `reason` names it.
- `black`: no refusal, but nothing visible was drawn.
- `error`: the file could not be read or run. `stage` says where.

Exit codes: 0 means the scan ran, 1 means the folder or the named BIOS could not
be used (cannot be opened, over 4096 entries, or a BIOS that is not 8192
bytes), 2 means a usage problem such as a bad option, and exit code 3 means
the BIOS was missing, unreadable or ambiguous.

`ok` means no refusal and drawn pixels. It is not a compatibility claim.

## Find the file behind an ordinal

The report withholds names on purpose. On your own machine, ordinal N is line N
of this listing:

```text
LC_ALL=C ls -A1 "<your folder>"
```

Keep that mapping to yourself; do not paste it.

## What to paste

Paste the whole output. Add the ColecoLoco version string from the release
name.

## Result template

```text
Status: Not run
Date:
ColecoLoco version:
Flags used (not the folder):
bios line:
summary line:
Rows (pasted verbatim):
Notes:
```

Change "Not run" to the real outcome only after you have run the probe and
pasted its output.

## Limits

- Matching is by size only.
- Only flat 8, 16, 24 and 32 KiB cartridges on the base NTSC machine are run.
  Larger or other files are skipped and counted. At most 256 cartridges run per
  scan; the rest are counted as `not_run`.
- Bank-switched boards, the Super Game Module, ADAM and expansion hardware are
  not covered.
- The report is not a compatibility claim.

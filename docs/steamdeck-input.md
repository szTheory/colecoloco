# Steam Deck, ES-DE and Steam Input input checklist

This page is the input-routing companion to the libretro adapter. It covers the
one physical check that automation cannot perform: whether the controller chord
reaches the core as a keypad key on Player 1.

## Read the adapter diagnostics

The adapter logs three one-time diagnostic lines. Read them from
RetroArch's log after a cold boot (unload and reload the content;
`retro_reset` is not a power cycle).

| Log line | What it tells you |
| --- | --- |
| `input options modifier=<L3/R3/Disabled> layout=<Shoulder/Select/Numeric> suppress=<On/Off>` | The option values the core loaded. |
| `input active port=<0/1>` | The first port that produced direction, fire or keypad input. Player 1 is port 0. |
| `keypad chord port=<0/1> key=<0-11> modifier=<L3/R3>` | The first gamepad keypad chord the adapter recognized. |

- `input options` shows the active modifier, layout and suppression.
- `input active port=0` means Player 1 input reached the core. If the only
  activity line is `port=1`, the controller is assigned to Player 2; fix the
  port assignment.
- A `keypad chord port=0 key=1` line means the chord reached the core as
  keypad 1. No `input active` or `keypad chord` line after pressing the chord
  means the frontend or Steam Input layer intercepted it before the core.

## Setup checklist

- Assign the PowerA controller as Player 1 in RetroArch (Settings > Input >
  Port 1 Controls). Port 0 is Player 1.
- Preserve the custom Xbox View + A keypad layout: View is your modifier and A
  is your keypad-1 key.
- Keep the ColecoLoco-only Pause binding override active. Do not let the
  frontend's global Pause hotkey intercept the chord.
- Confirm L3/R3 pass through: no RetroArch hotkey is bound to L3 or R3, and
  Steam Input is not swallowing them.
- Confirm the ColecoVision system points at `colecoloco_libretro.so`, not
  another core.

## The one short physical check

1. Launch through ES-DE/RetroArch with the PowerA assigned as Player 1.
2. Let the stock BIOS title advance on its own (about 12-13 seconds). Do not
   press fire; the title is a timer.
3. At the Donkey Kong menu, press View + A and confirm the keypad 1 selection
   registers.
4. Record the three diagnostic lines in the private owner record.

This is a local input-routing observation, not a compatibility claim. The
private observation is not part of this public document.

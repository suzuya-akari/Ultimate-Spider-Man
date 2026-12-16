# USMDroid v6: controller prompts in the tutorial popups

Untested on a device (no NDK here). `prompts.c` was only syntax-checked against the host headers.
No generated code changed, so recomp.py does not need a re-run.

## Bug: PRESS "" TO PUNCH, PRESS "SPACE" TO JUMP
The tutorial token loop (0x5953a3) names an action by the first of its three bindings that has a name. The keyboard ones
come first, so a prompt showed an empty name or a key, and the Controls menu showed the pad as "BTN 3" / "AXIS LX+".
The Vita build fixes this in src/vita/native.c (f_820890, f_7791a0, f_779570, f_81c580); the Android tree had none of them.

## Fix: src/android/prompts.c (ported from the Vita build)
- keyboard / mouse names are skipped by the prompt loop, so it falls to the pad binding
- pad buttons named after the "Touch control style" launcher setting (prompt_style.txt, written by Prefs.applyResolution):
  - Default (round buttons): JUMP, ACT, PUNCH, KICK, ZIP, SWING (Start = PAUSE)
  - Xbox gamepad: A, B, X, Y, LB, RB
  - DualShock 4 gamepad: PlayStation icons (glyphs.h, drawn by gl.c icon_quad)
  - touch controls off: Xbox letters
- sticks, D-pad, Start, Map, R3 get words in the Controls menu
- the quotes around an icon are dropped; the RESUME prompt names Start / Pause
- the style is read once per run: change it in the launcher, then start the game

## If something looks wrong
- Linker: duplicate f_820890 / f_7791a0 / f_779570 / f_81c580: delete the old definitions from the file that has them.
- Blank quotes in the PlayStation style: gl.c icon_quad is not catching the glyph quads; send the log.

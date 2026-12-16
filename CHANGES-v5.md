# USMDroid v5: first-run defaults that actually apply, lighter draw-distance start on mid/entry GPUs

Untested on a device (no NDK here). `options_menu.c` was syntax-checked against stub GL headers only; `Prefs.java` was not compiled.
No generated code changed, so recomp.py does not need a re-run.

## Bug: GPU-tier first-run defaults never ran on Android
`Prefs.applyIni` (called from GameActivity before the game starts) always created `settings.ini`, even empty. The game treats
a missing settings.ini as "first run" and picks defaults for the GPU (`apply_gpu_tier_defaults`: 30 FPS and 512 textures on
entry GPUs, interpolated 60 on mid-range, ...). With the file always present those defaults were skipped, so every phone got
the plain defaults (60 FPS Native, Max view distance, culling off).
Fix: `applyIni` leaves settings.ini absent when it has nothing to write. Existing installs keep their file, so nothing
changes for them; use the launcher's "Reset settings" to get the GPU defaults again.

## Draw distance: lighter default on mid-range / entry GPUs
The x2 draw-distance patch (PC-accurate, 167 -> 334 m) is unchanged and still the default on fast GPUs. On the first run:
- mid-range GPU (Adreno 613-630, Mali-G510 ...): View distance 200 m, Enable Culling on
- entry GPU: View distance 150 m, Enable Culling on
- a culling.txt that already exists (menu or launcher choice) is never overridden
"Max (Far City)" is one View-distance step away in the Options menu and the launcher.

## If something looks wrong
- Missing buildings or bare edges: Options > Performance > Enable Culling > Off, or View distance back to Max.
- Fog starts too close: View distance up one step (fog fades in over the last 25% of the chosen distance).

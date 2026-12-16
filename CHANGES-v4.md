# USMDroid v4: HUD distortion fix, ported from FusionFix

Untested on a device (no NDK here). `hud_fix.c`, `widescreen.c` and `bink.c` were syntax-checked with a host compiler;
`gl.c` was not (one `extern` and one early return). **tools/recomp/recomp.py has to be re-run**: 19 new functions are
in native.txt.

## What it does
FusionFix's `Frontend.ixx` (UltimateSpiderMan.FusionFix) keeps the game's 640x480 UI canvas at 4:3 proportions on a wide screen
and fixes everything that goes around the UI matrix. All of it is in `src/android/hud_fix.c`:

| FusionFix | here (native.txt) |
|---|---|
| BuildUIMatrix, SetHUDWorldToView | 76a760, 76b8c0 (call 640edb) |
| ProjectHUDPoint, ProjectHUDMatrixPoint | 76c6b0 (5 call sites), 501b20 (7 call sites) |
| SetRadarViewport | 76b6d0 (call 641aa1) |
| ListAddQuad: fades, flashes, loading screens, artwork bars, edge offset | 77afe0 |
| ListAddScreenQuad (motion blur), ListAddMovieQuad, cursor quad | 77afe0, told apart by return address (521810, 629dae, 594e58) |
| ListAddString, ListAddMesh (panel meshes, camera flash) | 779c40, 770360 |
| DrawHealth / Radar / Race / Timer / Pursuit / Challenge / EdgePanel (left and right edge anchoring) | 61a3a0, 641990, 60cf40, 615b90, 628350, 60e260, 616a60 (4 call sites) |
| DrawComicPanel | 743440 |
| menu widget and slider rects, highlight rect, menu text | 582e40, 584fa0, 5b24f0 |
| menu pillarbox masks (main and pause menu) | 594df0 (calls at 6191ee, 60c102) |

FusionFix hooks call sites and function entries; here every hook is a function entry and the call sites are told apart by the
return address on the guest stack. All byte patterns of FusionFix's source were matched against the USM.exe of this project
(each one exactly once) and the call targets, vtable slots and return addresses were read from it.

Differences from FusionFix: the `device->Clear` behind a full-screen menu texture is left out (this renderer clears every frame
to black), the movie size comes from the Bink player (`usm_movie_size`), and the camera flash uses a gameplay FOV factor of 1.

## Settings
- The launcher's **HUD width** (`hud_ar.txt`) is FusionFix's HudAspectRatioConstraint: 16:9, 4:3, 18:9 ... Off = untouched.
- `hud_fix.txt` = 0: this port off, gl.c's older per-draw squeeze is used again for the same width.
- With the port on, gl.c's squeeze is disabled (it would squeeze twice).

## If something looks wrong
- Crash in the menus or the HUD: set `hud_fix.txt` to 0 and send the log (the "hud fix" line says which mode ran).
- A HUD item in the wrong place: tell me which; the edge widgets are the offset wrappers (61a3a0 ... 616a60), the rest are rects.
- Menu clicks off from what is drawn: the rect hooks 582e40 / 584fa0 / 5b24f0.

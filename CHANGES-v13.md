# USMDroid v13: Far object distance setting (original / FusionFix / balanced)

Not built or run on a device.

The x2 draw distance ported from FusionFix (v-earlier) was always on and costs speed. It is now a setting, **Graphics >
Far object distance** in the launcher, stored as `drawdist.txt` in the save folder and read once at start (restart to change):

| drawdist.txt | Launcher | Distance | |
|---|---|---|---|
| `1` (default) | 1: Original | 167 m | the game's own value, nothing patched |
| `2` | 2: FusionFix | 334 m (x2) | as before |
| `3` | 3: Balanced | 250.5 m (x1.5) | between the two |

How: the two clamps that cut the city at 167 m (53cefc, 53d377) used an immediate `167.0f` (patched to 334.0f before), which
cannot change at run time. `tools/recomp/exe_patches.txt` now rewrites both sites so they take the clamp value from the
float at 0x88a430, and `android_platform.c` scales that float, the region radius squared (0x88a46c), the 140 m test
(0x883474) and the two fade tables by the chosen factor.

**You must regenerate `src/recomp/gen`** (the translation step in the README) with this `exe_patches.txt`. Generated code from
v12 still has the 334 immediate baked in, and with `drawdist.txt` = 1 or 3 it would clamp at 334 m anyway.

Old files: no `drawdist.txt` means 1 (original), so existing installs go back to the game's own distance until the setting is
changed to 2.

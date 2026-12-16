# USMDroid v8: the Vita's native helpers, ported back

Untested on a device (no NDK here). New file `src/android/native.c` (syntax-checked with the host compiler; its NEON paths
build only for ARM). `CMakeLists.txt` compiles it at -O2 with the renderer. tools/recomp/native.txt already listed every one
of these addresses, so recomp.py does NOT need a re-run: the strong f_XXXX here replace the generated weak pass-throughs.

## Ported from src/vita/native.c
- Math helpers, NEON: 411a50 411ac0 504270 413530 (vector madds), 4126e0 413e90 4139a0 414360 (point/direction through a
  matrix), 48e900 507130 (matrix products, render-list build), 822160 (_ftol2). The Vita measured these at 15-20% of a frame.
- Particle helpers: 75b9e0 75b950 75bf10 75b870, 5044f0 (vector sine without 4 ceil imports a call).
- 75af90: big smoke/fire emitters draw every Nth particle. `<save>/smoke.txt`, default 2, 1 = all.
- 4a6110: characters farther than `<save>/anim_half.txt` metres (default 12, 0 = off) animate every other tick, harder
  in a crowd while ticks run long (55d780 times them).
- 6bc150: the nearest-entity-to-hero search is done once per tick, not once per car (59dca0 counts frees to invalidate it).
- 772250 772270 76dc30: SetPixelShader / SetVertexShader+Declaration / SetSamplerState skipped when nothing changes
  (~85% of ~2,700 calls a frame).
- 6c2e10: the density cap applied at the source, so the traffic manager can no longer undo the "Pedestrian & Traffic"
  setting every tick.
- 81e430 81e320: IMA ADPCM decode (streamed sound).
- 7d36f3: fast D3DX blit for 32-bit images (Options menu load). `<save>/fast_blit.txt` = 0 turns it off.
- 401110: vector add.

## Not ported
The render pipeline worker (EXEC and the frame tail on another core, its fences, matrix copy-on-write, the held pool frees).
It needs the Vita's per-thread globals (tools/recomp/tls.txt) and recomp changes; a separate build.

## If something looks wrong
`<save>/native_off.txt` holding 1 runs every original instead: if the bug goes away, send log.txt and which scene.
Linker "duplicate f_XXXX": another file already defines it; delete one of the two.

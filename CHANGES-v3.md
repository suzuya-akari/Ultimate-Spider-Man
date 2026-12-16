# USMDroid v3: frame pacing, city stutter, live render scale

Untested on a device (no NDK here; the C files were syntax-checked against the Khronos GL/EGL headers only).

## 30 FPS frame pacing (the "jaggy" 30)
Before: a CPU timer slept until 33.3 ms after the last frame, then swapped at interval 1. The timer and the display's vsync
drift against each other, so on a 60 Hz panel frames came out 33 / 33 / 50 / 16 / 33 ms.
Now (gl.c `pacing_interval`):
- When the cap divides the display's refresh rate (30 on 60/90/120 Hz, 20 on 60, 60 on 120) and VSync is on, the swap
  interval paces the game (2 on 60 Hz, 4 on 120 Hz...). Each frame is on screen exactly 33.3 ms; the CPU timer is not used.
- The refresh rate comes from Java (GameActivity: Display.getRefreshRate + a DisplayListener, `NativeBridge.setRefreshRate`),
  so it follows the panel when the 30 FPS hint switches a 120 Hz screen to 60 or 90.
- A GPU fence keeps at most one frame queued: a heavy frame cannot push the next one late, and input is a frame sooner.
- The swap interval is per EGL surface: it is now set again after the app comes back from the background (it used to fall
  back to interval 1 after a resume).
- The frame-rate hint to the display is re-sent when the cap is changed in the menu (it was only sent at surface creation).
- Cases that cannot lock (VSync off, 40 FPS, Interpolated 60, Frame Generation) keep a timer, now on absolute
  CLOCK_MONOTONIC deadlines (no drift from sleep overshoot).
- The game's own timer is now tied to the displayed frames (fps60.c `tie_timer_to_frames`, from the USM.exe disassembly).
  The main loop (0x5d6fc0) runs EITHER a logic tick OR a render per pass; the timer at 0x5821d0 hands out a 1/30 s step only
  when QPC time is a whole step ahead of logic time, and otherwise spins `Sleep(0)` until it is. That clock drifts against
  vsync, so with frames right on the boundary, a millisecond of jitter decided whether a frame got a tick: the "jaggy" motion
  even at a steady 33.3 ms. While vsync-locked, after each render the timer's logic time (+0x40) is set one step behind real
  time: exactly one tick per shown frame, and no more busy-wait burning a fast core for the rest of every frame (less heat,
  less throttling in the city). Guards: only if the frame took at least 3/4 of a step (if a driver ignored the swap interval
  the game would otherwise run at double speed), and not when 2+ steps behind (the game's own catch-up tick runs).
  Side effect: game time follows the display, so on a 59.94 Hz panel the game runs 0.1 % slow (not noticeable).
- Off switch: `frame_pacing.txt` = 0 (the old timer everywhere, game timer left alone).

## Big-city stutter
- Android performance hint (ADPF, Android 13+): the game and render threads are a hint session with the frame's target
  duration (33.3 ms at 30) and each frame's real work time, so the CPU governor raises clocks before a busy street makes a frame
  late. Off switch: `perf_hint.txt` = 0. Log line: "gl: performance hint session on".
- Command buffers: a buffer over 8 MB (a big texture upload) was freed after every hand-over and regrown by doubling on the
  next one (copies plus fresh page faults), several times a second while the city streams. Kept now until ~300 hand-overs
  pass without needing it, or past 64 MB.

## Game code: hot functions at -O2
- recomp.py now writes the ~2,500 profiled hot functions (tools/recomp/hot.txt) to their own files, recomp_hot_NNN.c, and the
  Android CMake compiles those at -O2 (the rest of the generated code stays -O1). They were only tagged
  `__attribute__((hot))`, which does not raise the optimisation level. Needs a re-run of recomp.py.
  Off switch: `-DUSM_HOT_O2=OFF`.

## Internal resolution that really renders less
- The menu's "Resolution mode" row did nothing live: it wrote a fixed 16:9 / 4:3 resolution.txt that the launcher replaced on
  the next start. It is now **Render scale** (100/90/80/70/60/50 %), applied immediately: the window buffer shrinks
  (setFixedSize on the Java side + the EGL surface rebuilt at the new size), the GPU fills fewer pixels, the compositor scales
  it to the screen. 50 % = a quarter of the pixels of the launcher's Internal resolution.
- The options overlay keeps its layout at any scale (laid out at the 100 % size, drawn into the real buffer).
- settings.ini key: `rscale=` (the old `res=` is ignored). The overlay no longer writes resolution.txt.

## If something looks wrong
- The game runs too fast (double speed) or too slow: write 0 to frame_pacing.txt and send the log.
- 30 FPS feels worse or the counter sits at 20: write 0 to frame_pacing.txt and send the log ("gl: swap interval" lines show
  the refresh rate it saw).
- Black screen or a frozen picture after changing Render scale: set it back to 100 % in settings.ini (`rscale=0`) and send the log.
- Still stutters in the city at 30 with Render scale 50 %: the game thread (CPU) is the limit, not the GPU. Lower
  "Pedestrian & Traffic", "View distance", and turn "Enable Culling" on.

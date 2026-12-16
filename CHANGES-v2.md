# USMDroid v2: Mali / mid-range Adreno pass

Untested on a device (no NDK here; the files were syntax-checked against stub GL headers only). Build, then check the
items under "If something looks wrong". Every risky change has an off switch (a one-line text file in the save folder).

## What was costing frame time
1. Two glBufferData calls per client draw (HUD quads, text, particles, skinned meshes): re-allocated GPU storage hundreds of
   times a frame, and the vertices went up twice (indices were inside the vertex upload). Now ONE vertex buffer and ONE
   index buffer per frame hand-over (gl.c pack_client), only vertex bytes in the first, only indices in the second.
2. Post-processing / interpolated 60 / frame generation: the screen copy ended the render pass with depth+stencil written to
   memory, then the post pass re-loaded the old picture just to overwrite it. Depth/stencil are now invalidated right after
   the copy and colour right before the full-screen pass (two full-screen reads/writes less on a tiler).
3. Texture-target (render-to-texture) passes wrote their depth/stencil out when the pass ended. Now invalidated on leaving
   a target (window depth is left alone). Off switch: rt_keep_depth.txt = 1.
4. Pixel shaders were all highp. ps_1_x and fixed-function shaders now do colour math in mediump; texture coordinates, view
   depth and the fog start stay highp; the fog math is skipped when fog is off (HUD and every 2D draw). Shader model 2+
   shaders stay highp. Off switch: shader_precision.txt = 0.
5. Post/frame-gen shaders: mediump colours, highp coordinates, uniform locations cached (were looked up by name per frame).
6. gl.c, d3d9_null.c, d3d_cg.c now build at -O2 with the vectorizer on (the rest of the Android layer and the generated
   game code stay -O1).

## Bugs fixed
- GPU tier detection: Adreno 702/710/720 and Mali-G310/G510 were classed "fast" (Adreno 7xx > 640, Mali 3 digits > 76), so
  those phones got the 60 FPS Native default on first run. Now 702 = entry, 710-722 = mid, 725+ = fast; G310 = entry,
  G510/G610/G615/G620 = mid, G710+ = fast.
- Entry-level tier no longer defaults to "60 FPS (Interpolated)" (a screen copy plus two more full-screen passes): 30 FPS.
- Post-process / frame-gen / options overlay did not reset the stencil test or the colour mask: if the last game draw left
  either set, the full-screen pass or the FPS counter could be cut away.
- Shader cache files are now named p1_<hash>.bin and only those are preloaded, so programs cached before the precision change
  are not linked at start-up for nothing. (The launcher's "clear shader cache" still removes everything.)

## If something looks wrong
- Flickering or wrong colours on lit/fogged surfaces, banding: write 0 to shader_precision.txt.
- Garbage or missing depth in reflections / render-to-texture effects: write 1 to rt_keep_depth.txt.
- HUD/text/particle breakage: the old per-draw upload is in your previous zip (gl.c draw_); tell me which draws broke.

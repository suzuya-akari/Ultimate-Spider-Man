# USMDroid v7: z-fighting shadows, shimmering far textures

Untested on a device (no NDK here). Only `src/android/gl.c` changed; it passes a syntax check against the Khronos GLES3/EGL
headers. No generated code changed, so recomp.py does not need a re-run.

## Bug: building shadows on sidewalks and walls flicker in patches
The game draws them as a blended overlay (no depth writes, depth test LESSEQUAL) at exactly the ground's depth, with no
depth bias. Android drivers compile each shader on its own and round the two positions differently, so they z-fought.
Fix: such overlays get a small polygon offset toward the camera. `<save>/decal_offset.txt`: depth steps, default 4,
0 = off. Try 8 or 16 if far patches still flicker. Log line: `gl: overlay depth offset N`.

## Bug: far textures shimmer with Texture quality below Full
With the size cap on and a GPU that reads DXT natively, DXT world textures went up as one level, no mip chain (a Vita
workaround: vitaGL crashed on compressed levels > 0). Fix: the game's own smaller levels now go up too
(glCompressedTexImage2D, GL_TEXTURE_MAX_LEVEL raised level by level, so the texture is never incomplete).

## Bug: render-target depth thrown away on leaving a target
leave_target() invalidated depth/stencil, assuming the game always clears before coming back. Now kept by default, as on
the Vita. `<save>/rt_keep_depth.txt` = 0 brings back the invalidation.

# USMDroid v14: Render scale now shrinks the 3D scene

Not built or run on a device.

Screen-sized render targets (and their depth buffers) are allocated at the Render scale, not only the window.
Check the log for `render target 1200x540 (drawn at 600x270)` at 50%.

# USMDroid v15: upload only the changed vertex constants

Not built or run on a device.

Programs that declare the whole vc[96] array now send just the changed span instead of all 96 registers.
Compare `uniforms` in the `draw time ms/frame` log line on the same route.

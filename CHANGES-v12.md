# USMDroid v12: Mod Manager mods, spider button icons

Not built or run on a device.

- Mods tab also takes Mod Manager zips (ModApply.java): .dds files become Texmod replacements, a .mesh that fits its
  original slot goes into a patched copy of the pack (modpacks/), which shims_kernel32.c opens instead of the original.
- The round touch buttons draw the spider SDF icons (SdfIcons.java, assets/touch/sdf_icons.png). Xbox / DualShock 4
  styles and the options-menu buttons are unchanged.

# Private Wilds HUD source atlases

This folder is intentionally kept free of PNG artwork in the public repository.

After the HUD branch has been copied to a private repository, place the four PNGs
extracted from the user-provided reference APK here:

- `atlas_0_icons_numerals.png` — 1024 × 512
- `atlas_1_frames_panels.png` — 512 × 512
- `atlas_2_blade_masks.png` — 512 × 1024
- `atlas_3_weapon_gauges.png` — 512 × 512

The native build script detects all four files and runs
`tools/embed_wilds_hud_atlases.py` before CMake compilation. The generated C++ byte
arrays are placed in `runtime/wilds_hud_atlas_embedded.inc` and ignored by Git.

The PNGs stay in this source-only folder. They are not copied into Android's packaged
`assets/` directory; the APK contains the embedded bytes in `libmain.so`, matching
the reference application's loading approach.

Do not add the source PNGs to the public repository. Removing a public branch later
does not guarantee that previously exposed Git objects, forks, clones or caches vanish.

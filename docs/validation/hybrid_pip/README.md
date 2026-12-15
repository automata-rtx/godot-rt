# HybridPiP validation on 4.8

Use this directory as a standalone project in a windowed Forward+ Vulkan build. Select the fixture with `--script res://lifecycle.gd` or the respective filename. Use a fresh `HYBRID_PIP_OUT` and a separate absolute `--log-file` per run.

- `lifecycle.gd` checks preparation, toggles, resizing, independent viewports, fallback and recovery. Repeat with `HYBRID_PIP_TAA=1`. GI assertions activate when the combined diagnostics API is present.
- `shutdown.gd` exercises release while resources are alive. Inspect the full log after exit. The optional `HYBRID_PIP_INVALID_SHADER=1` case also checks the combined build's material failure path.
- `queues.gd` requires integrated AMD GI and the validation switches listed in its `VALIDATORS` array. It checks shared work and a single GI frame advance for both regions.
- The fixture defaults to Streamline off. Separately check dual DLSS with a supported runtime, differing inner and outer AA modes, moving optics, switching to and from ordinary upscaling and HUD frame generation. Compare real GPU times and transition spikes with the previous fork on the same scene.

The C++ cases in `tests/servers/rendering/test_hybrid_pip_layout.cpp` cover projection, jitter, sizing, bounds, timeouts and submission receipts. Compiling these cases alone does not run them.

## Scoped frame generation

Use a standalone main window with Reflex and FG enabled. The offscreen fixture alone cannot validate presentation. At 3440×1440 with a 1720×720 ordinary DLSS input, expect `frame_generation_guide_size` to remain 1720×720 while active, including with an 860×360 background and a 360×360 lens reconstructed to 1080×1080. Use the actual supported dimensions in the status when the runtime clamps a request.

Compare a static scene with a moving crop, a camera pan and a moving object crossing the aperture. Check the reticle and HUD separately. Cycle ADS repeatedly, change resolution and toggle FG off/on. Verify generated frames with a presentation counter, stable ownership through ADS, and no interpolation of held frames. Repeat with odd dimensions and non-temporal regional AA.

With a lens-only mesh, HUD masking and an SDR RGBA8 target, verify `frame_generation_optic_overlay` while ADS is active. Test a fixed aperture and moving eye relief at 30 and 60 real FPS. Compare generated pans against real halfway poses, especially high-contrast verticals entering and leaving the rim. Check the outer silhouette separately. Toggle HUD masking off and back on. The overlay should follow it while the ordinary regional guides remain valid. Repeat after changing the reconstructed lens size and leaving and re-entering ADS.

## Mesh visibility

Compare geometry and polygon modes with a non-convex opening. Include an opaque strip in front of the glass and one behind. Only the front strip should block the magnified image. Move the sight across a pixel boundary, tilt it and resize the window. Check that blur and visible glass share the cutout. Allow hidden guides only under the covered housing when the overlay is active. Confirm that the mask target follows the sight at output pixel density and keeps its allocation on repeated ADS. Clear both arrays and verify polygon fallback. Disable and reprepare to verify cleanup.

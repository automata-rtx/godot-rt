# HybridPiP validation on 4.8

Use this directory as a standalone project in a windowed Forward+ Vulkan build. Select the fixture with `--script res://lifecycle.gd` or the respective filename. Use a fresh `HYBRID_PIP_OUT` and a separate absolute `--log-file` per run.

- `lifecycle.gd` checks preparation, toggles, resizing, independent viewports, fallback and recovery. Repeat with `HYBRID_PIP_TAA=1`. GI assertions activate when the combined diagnostics API is present.
- `shutdown.gd` exercises release while resources are alive. Inspect the full log after exit. The optional `HYBRID_PIP_INVALID_SHADER=1` case also checks the combined build's material failure path.
- `queues.gd` requires integrated AMD GI and the validation switches listed in its `VALIDATORS` array. It checks shared work and a single GI frame advance for both regions.
- The fixture defaults to Streamline off. Separately check dual DLSS with a supported runtime, differing inner and outer AA modes, moving optics, switching to and from ordinary upscaling and HUD frame generation. Compare real GPU times and transition spikes with the previous fork on the same scene.

The C++ cases in `tests/servers/rendering/test_hybrid_pip_layout.cpp` cover projection, jitter, sizing, bounds, timeouts and submission receipts. Compiling these cases alone does not run them.

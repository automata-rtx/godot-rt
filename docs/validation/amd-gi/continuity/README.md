# AMD GI material continuity fixture

Run the Windows editor executable from this folder with `--path . --rendering-driver vulkan` on supported hardware. Use a separate user data directory for cold-cache tests. Keep `GODOT_AMD_GI_FIXTURE_WAIT_FOR_PIPELINES` unset. Look for `GI_STRESS PASS` and a clean exit. A headless run cannot verify rendering.

- Default covers 64 to 65 and 128 to 129 textures, shared/replaced/deleted resources, a cutout emitter, a new sampler type, rapid edits, scene retirement and shutdown during compilation.
- Append `-- fail` to inject one failed replacement after startup and require recovery.
- Append `-- textures` for the shorter growth and reuse sequence.
- Append `-- prewarm` to hold 58 of 64 slots through speculation and require full coverage at 65.
- Set `GODOT_AMD_GI_TEST_STAGE_RESOURCES=131` for this editor process only and append `-- limited` to simulate 64 main-view slots on a device with higher limits. Expect two temporary surfaces at 66, no repeated build, and recovery when demand falls.

For deeper checks enable `GODOT_AMD_GI_VALIDATE_SCENE_CACHE=1`, `GODOT_AMD_GI_VALIDATE_BINDINGS=1` and `GODOT_AMD_GI_TRACE_HISTORY=1`. These can stall for GPU readbacks and must be off for timings. The fixture checks actual draws and state, not visual equivalence or first-use raster hitches.

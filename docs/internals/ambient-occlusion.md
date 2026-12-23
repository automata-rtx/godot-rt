# VBAO porting contract • Godot 4.8

Base the feature on stock Forward+ SSAO. No changes to material shaders, render-device backends, lighting composition, culling rules or contact shadows are needed. See the [user guide](../../GodotForkDocs/features/ambient-occlusion.md) for activation and the two different enum mappings.

## Rebuild order

1. Register the existing project keys in `servers/rendering/rendering_server.cpp`. Propagate `Environment.ssao_method` through its own setter, RenderingServer, RenderingMethod, RendererSceneCull, RendererSceneRender and environment storage. Preserve values 0/1/2 in both enum bindings and the default in both storage and the Resource. Keep the existing SSAO setter signature. Hide legacy detail/horizon/sharpness in the Forward+ Inspector when Ground Truth is requested, retaining serialized values.
2. Bring across `renderer_rd/effects/gtao.{h,cpp}` and `renderer_rd/shaders/effects/gtao_{prefilter,gather,filter}.glsl`. The 4.8 build discovers them automatically. The renderer owns one lazily created effect and releases it at shutdown. Shader versions own their pipelines. Each RenderSceneBuffersRD owns the scratch textures for its view.
3. In Forward+ retain upstream's SSAO enable gate, depth prepass, MSAA resolves, debug draw and final texture binding. Call `_try_process_gtao` inside pre-opaque work with resolved depth and normal/roughness. On success skip standard SSAO. Still prepare shared deinterleaved depth when SSIL needs it. Keep contact shadow scheduling independent.
4. Use SSEffects' live half-size and fade values. Read Environment radius, intensity and power. Preserve the original `ground_truth/` defaults for screen radius (0.1), scale with distance (true), thickness (0.3 of radius), bitmask (true), slices (4), steps per side (8), intensity scale (0.5) and shading rate (1). The multiplier maps Environment intensity 2 to unity. Light and AO-channel influence remain downstream.

5. In the combined renderer, gate bitmask AO through `_use_ssao_for_view` for the GI motion path and HybridPiP warmup. Honor the live `ground_truth/force_with_amd_gi` flag (default false). Set `ssao_this_view` per view before opaque uniforms and debug drawing. A retained AO texture does not prove AO ran this frame. Verify off → on → off with GI, then disable GI and confirm ordinary VBAO resumes.

## Compute and resource invariants

- Use internal dimensions. Correct the projection for reverse-Z linearization and use the raw perspective projection, including its off-center terms, for both gather and filter reconstruction. Preserve the view-space normal convention and resolved RGBA8 input.
- Prefilter writes five full-to-coarse R32F linear depth mips from one depth sampler. Each work item covers a 2×2 footprint. Set 0 holds the source, set 1 holds five output views. Preserve group barriers for partial tiles.
- Gather samples the pyramid, reads normals and writes RG16F visibility and linear depth. March both ways per slice. Finite thickness marks occupied angular intervals in a 32-bit mask. Preserve open sectors, the optional horizon path, angular weighting, intensity transfer and distance fade.
- Full gather uses W×H. Checkerboard packs alternating parity into ceil(W/2)×H. Quarter uses ceil(W/2)×ceil(H/2). Keep explicit strides, odd-edge clamping and sample parity consistent across gather, both separable plane-aware denoise passes (A→B→A) and full-size reconstruction. No temporal history.
- Gather uses set 0 bindings 0–2. Both filter variants use set 0 bindings 0–3 for source, depth, normals and destination. Preserve the 32/96/80 byte prefilter/gather/filter push layouts and individual offsets. Keep separate compute lists so the rendering graph can order writes and reads.
- Write white-for-open visibility once to `RB_SCOPE_SSAO/RB_FINAL` (R8_UNORM). Use the same format and usage as standard SSAO. Clear only `RB_SCOPE_GTAO` when the gather size changes or the view stops using it. Full viewport reconfiguration drops both contexts. Never clear the shared final texture while changing only the gather rate.
- Multiview, orthographic, targets with both axes below 16, unavailable pipelines or incomplete scratch buffers take the standard SSAO route that frame. This avoids sampling a previous frame on a failed VBAO setup. The fallback still needs valid upstream inputs and memory.

## Combined views

In the combined 4.8 build, run the existing SSAO dispatch per active HybridPiP region. Use local depth, normals and screen UVs. Retain the ordinary view for fallback. Test changing the Environment method with a shared resource and then a private copy. Check both ambient and contact shading at the actual internal resolution.

## Validation before shipping

Compile editor and template objects, both filter modes and the other two compute shaders. Check descriptor sets, push offsets and XML defaults. For rendered testing use a fixed perspective scene with thin rails, a wall corner and a floor contact. Compare AO disabled, standard, bitmask and continuous horizon in the SSAO debug view and final image. Switch methods live, resize to odd dimensions, try all rates, change fade through RenderingServer and toggle SSIL and MSAA. Check orthographic and multiview fallback. Repeat with contact shadows in the integration build. Compare the same camera and settings with the previous fork before claiming image parity or measuring cost.

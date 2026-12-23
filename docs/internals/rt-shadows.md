# RT shadows on Godot 4.8 stable

The feature branch `feature/4.8-rt-shadows` includes `feature/4.8-rt-core` through the Forward+ pairing update `5265c8dd42`. Start with [shared RT](shared-raytracing.md). See [settings and limits](../../GodotForkDocs/features/rt-shadows.md) for the 16 project keys and Light3D defaults. Paths below start at `servers/rendering/`.

## Ownership and order

1. Keep the master switch, mesh flags, current poses, geometry invalidation, culling scratch, BLAS budget, MultiMesh cache and Vulkan upload reuse in the shared layer. Only Forward+ registers a shadow client. Use the base renderer's latched capability result. Destroy the effect and shadow TLAS before the base geometry cache.
2. Snapshot the live sun enable, atlas cap and split mode in `RenderForwardClustered::update`. Cascade setup happens before this view builds a TLAS. Choose its mode from directional eligibility through `LightStorage::_light_directional_effective_shadow_mode` throughout the view. Copy the final valid split into unused entries. Even a mapless sun needs split transforms for distance fade.
3. `renderer_scene_cull_raytracing.cpp` gathers positional bounds and directional swept casters, including offscreen geometry. `renderer_rd/renderer_scene_render_rd_rt.cpp` lends one geometry cache to both clients in one update scope. Preserve the per-surface shadow mask independently of material eligibility for GI. Fold light and caster masks identically. Empty and failed views must reject the previous TLAS.
4. `renderer_rd/environment/rt_scene.*` owns shadow instance scratch and the TLAS. Resolve each surface each update. Copy surface data before the next lookup. Reuse prepared surface records, transforms and hashes. Only pack RD instances for a changed build or validation. Use the shared `RaytracingGeometry::ray_query_hit_range()` for inline queries. Create the shadow TLAS with ALLOW_UPDATE. Unchanged content still skips submission. On a changed frame accumulate the order-independent BLAS and folded-mask hash during packing. Request a refit only with a prior successful build, matching layout hash, reuse enabled and no geometry refresh. Always submit the current ordered records. The layout hash selects the build method only. RenderingDevice validates active state and count, falling back to a full build. Grow in powers of two, allocating the replacement first. On failed growth keep the old allocation for smaller views and reject tracing for this view. Preserve full builds for new geometry. GI keeps separate hit metadata and stricter ordered revision checks.
5. After gather, `renderer_scene_cull.cpp` reserves directional priority within the global slot limit, assigns light-instance routing once and skips only unneeded atlas draws. Require a traceable current TLAS and a single Forward+ view. Respect `Light3D.shadow_map_enabled` for supplemental maps. Keep the binding, RenderingServer and backend stubs together. A leftover local atlas allocation alone does not authorize sampling.
6. In `renderer_rd/forward_clustered/render_forward_clustered.cpp`, force depth and normal/roughness when tracing, including without an Environment. Keep the VoxelGI variant and MSAA resolves. Upload lights once, run contact shadows and RT before fog and opaque lighting. Preserve the prepared-frame interface so regional rendering can share immutable light data and keep histories separate per view. No regional renderer is installed here.
7. Allocate masks and history under `RB_SCOPE_RT_SHADOWS` at internal size. Clear on buffer teardown and discard histories when filtering is disabled. A denoiser failure may fall back to raw visibility. A failed mask write clears to lit. Bind white and unsigned 255 stand-ins without buffers. The lookup checks coordinates before texelFetch.

## Lighting and integration

- Match `storage_rd/light_storage.*` and `shaders/light_data_inc.glsl` under `renderer_rd/`. Local rows are 224 bytes with RT slot and map opacity at 88 and 92. Sun rows are 480 bytes with slot, map opacity, caster mask, RT softness and contact index at 64, 68, 84, 88 and 92. Matrices start at 192. Recheck all consumers including Mobile, fog and GI light capture in the combined build after a layout change.
- Keep set 1 binding 37 for directional contacts and 38 for material feedback. Use 39 and 40 for visibility and unsigned indices in Forward+. Preserve bit 9 of the scene flags for the transparent pass. Depth-writing alpha prepasses can use the mask. Other transparent fragments, transmission and positional fog need a real map. Directional fog lazily enables ray-query density variants with TLAS at set 2 binding 0. Keep both SDFGI variants.
- In the directional shader the mask already contains the distance fade. Preserve the baked shadowmask replace and overlay equations and apply opacity once. Use the current light's contact layer independently of cascade draw count. For a later merge with the contact-shadow branch, keep its corrected projections and matching SSEffects implementation together, plus its optional caster and fade controls. This standalone version passes raw view projections to stock 4.8 SSEffects, which applies depth correction internally. Avoid correcting twice. Keep both normal and caster attachments when integrating.
- The GI branch should use the same shared geometry and ray-query hit range. Do not key GI availability on a live shadow mask. Keep each client's light list, instance policy, history and TLAS independent.

## Light identity and GPU data

Stable RT slots belong to light RIDs, not their current clustered-buffer position. Slots 0–254 are valid and 255 is the sentinel. The sun takes priority in selection. Per-pixel selection retains at most four lights from the tile candidates. Excess selected-path lights illuminate without per-pixel RT occlusion. A missing slot in that pixel does not invoke a shadow map.

The AS mask folds the four bytes of the native 32-bit layer mask with OR. A resulting zero becomes `0xff`. Preserve the same fold for light caster masks and instances. This deliberately aliases layers separated by eight bits and is not full native layer isolation.

| Data | Contract |
| --- | --- |
| `RTShadows::LightParams` / shader light row | 64 bytes |
| Trace push constants | 120 bytes |
| Temporal push constants | 116 bytes, including the rotation from current view normals into the previous camera's basis |
| A-trous push constants | 48 bytes |
| Dequantization push constants | 32 bytes |
| Per-pixel light indices | RGBA8 UINT. Four slots, unused channels 255 |
| Visibility mask | RGBA8 UNORM, **sqrt-encoded** visibility. Square when decoding |
| Hit-distance channels | Normalized screen-space penumbra width, not a reusable world-space distance |

## Trace and filtering algorithm

The trace shader reconstructs world position from reverse-Z depth and inverse view-projection, reads the matching world-space normal, culls lights per 8×8 tile, then selects up to four by contribution. Keep stable light-slot identities through all passes. Reuse the shader's sampling sequence and blue-noise conventions when porting rather than replacing them with unrelated random sampling.

Rays use opaque geometry. Accurate mode finds the nearest blocker for penumbra estimation. The fast mode permits first-hit termination. Light size and blocker/receiver geometry determine projected penumbra width, clamped to `MAX_PENUMBRA_PIXELS` (32) and stored normalized. Hard lights have zero penumbra. Directional rays derive range from the light shadow distance and caster extent. Positional rays stop at the sampled emitter. Preserve native bias and normal-offset scaling from the trace source when rebuilding to avoid self-intersection regressions.

RT shadow denoising uses one temporal pipeline and one spatial pipeline. Each internal pixel retains a half-float receiver depth, an octahedral view normal and four independent ages in RGBA16UI. RGBA8 carries current ages to the first spatial pass. The normal prepass supplies the receiver orientation. If normals are unavailable, use the raw shadow mask. Release stale history when denoising is disabled.

The temporal shader estimates width from blocked samples in a 3×3 same-surface neighborhood, vetoes contacts at one pixel, and ramps reuse up to five pixels of penumbra. A 5×5 same-surface visibility estimate limits stale shadow on a moving blocker. Each reprojected tap must pass depth, previous-view normal and channel identity checks. Partial coverage reduces the old sample's weight. Age zero identifies a directly measured contact for the spatial pass. Keep this independent of the temporally filtered visibility: a lit ray can miss a blocker inside a broad penumbra. Spatial output stays out of the feedback loop.

A-trous filtering uses a 5×5 B-spline kernel with doubling stride, normal/depth weights and matching light slots. A 3×3 maximum penumbra over matching neighbors spreads reach into the lit edge. The minimum spatial radius applies only where a nonzero penumbra exists. Do not blur hard contacts merely because the user requests a minimum radius. The first spatial pass saves its **temporal input** as next-frame history. Feeding its filtered output back would compound blur.

Keep square-root visibility encoding consistent in the trace, both filters and forward lookup. The temporal target is normalized to a 60 Hz render interval with an eight-frame cap. One frame selects spatial-only filtering.

## Verification

Run `python docs/validation/rt-shadows/check_shaders.py` with glslangValidator on PATH. It compiles representative shadow, fog, Forward+ and Mobile shaders and reads SPIR-V bindings, push sizes, light strides and member offsets. This supplements C++ assertions and strict editor and template compilation.

On a permitted Vulkan run, test cold and empty scenes, static reuse, changing skins, MultiMesh churn, moving lights, off-camera casters, layer masks, contact shadows with and without a sun map, map toggling, opacity and fade, lightmaps, transparency, fog, MSAA, stereo fallback, resizing and repeated teardown. Compare raw, spatial-only and temporal motion at fixed settings. Compare CPU and GPU timing with the previous fork before claiming performance parity.

Set `GODOT_RT_VALIDATE_SHADOW_REUSE=1` to compare optimized records with reconstruction, `GODOT_RT_DISABLE_SHADOW_REUSE=1` for the reference path and `GODOT_RT_CPU_PROFILE=1` for aggregate CPU timings. Keep validation off for benchmarks.

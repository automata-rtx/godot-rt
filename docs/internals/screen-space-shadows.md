# Porting enhanced contact shadows

This branch starts at Godot `4.8-stable` (`6b1d9928da`). [Controls and migration](../../GodotForkDocs/features/screen-space-shadows.md). It extends the native Forward+ SSCS path. No legacy Bend dispatch library, duplicate mask pass, custom settings panel or raytracing dependency is required.

## Keep these interfaces together

Paths start at `servers/rendering/`. RD paths start at `renderer_rd/`.

1. Register the four optional controls alongside the three native keys in `rendering_server.cpp` and document them in `doc/classes/ProjectSettings.xml`. The project switch defaults off. When enabled, default to compact lengths, restricted casters, light fading and thin-caster hardness 0.35. Preserve native thickness, length, per-light allow and blur defaults.
2. `renderer_scene_cull.cpp` classifies instances when dependencies update. `renderer_geometry_instance.h` exposes the optional setter. Forward+ retains instance flag bit 0 across geometry rebuilds. The restricted path includes visible instances outside the shadow-capable mesh and MultiMesh set. Keep the CPU and GLSL flag definitions paired.
3. `forward_clustered/render_forward_clustered.*` and `scene_shader_forward_clustered.*` add a separate, lazy depth variant with a second R8_UNORM color attachment. Keep both regular and ubershader version strides, vertex masks, attachment counts and pipeline precompilation in sync. Only single-view, non-MSAA frames without visible VoxelGI use it. Reset the current mask handle every frame and publish it only with the matching depth pass. A cached texture alone proves nothing.
4. `storage_rd/light_storage.cpp` appends view-space direction and blur while assigning the same light's SSCS layer in `storage_rd/render_data_rd.h`. A missing layer is UINT32_MAX. Run SSCS after the light upload and before opaque shading. Never derive the layer order from shadow-map passes. Use the depth pass's corrected, jittered per-eye projections exactly once. Retain the parallel-ray path and skip a zero projected direction with the layer cleared to lit.
5. `effects/ss_effects.*` and `shaders/effects/screen_space_contact_shadows.glsl` use 64 lanes and six pipelines. Original lengths use 2/3/4 reads, compact lengths use 2/2/3. Keep the sharing barrier before per-lane exits. The 52-byte push block uses offsets 0, 8, 16, 32, 36, 40, 44 and 48. Set 0 binds depth, output and caster mask at 0, 1 and 2. Without filtering, depth is a valid unused fallback for binding 2. Filter blockers only. Hardness interpolates contrast from 2 to 4 and the four-group average toward the strongest blocker. Keep the four near samples and per-light noise.
6. `shaders/forward_clustered/scene_forward_clustered*.glsl` sample one layer per light and eye at the upstream set 1 binding 37. Screen flags use bit 4 for SSCS and bit 6 for distance coupling. Bit 5 is reserved for the later reflection integration. Combine with minimum visibility. With fading enabled, combine before the distance and baked-shadow transition. Otherwise preserve the upstream placement. Do not apply contacts to transparent passes without matching depth.

## Combined 4.8 renderer

- **RT shadows** keep the single producer list even for an RT sun without cascades. Preserve the combined CPU/GPU light layout when adding the RT slot. If the ray mask already contains distance fade, fade the contact term separately before taking the minimum. Never fade traced visibility twice or multiply duplicate occlusion. Preserve the common caster classification when changing the culler or RT gather.
- **AMD GI** carry the optional caster flag through its motion/normal depth variant. Avoid a second geometry pass and check attachment limits. A missing compatible attachment means unrestricted contacts.
- **HybridPiP** prepare lights once, use each region's own corrected projection, depth, caster mask, screen size and output. Reset per-view handles on fallback and resize. Do not blend one region's depth with another's mask.

## Validation after a port

Compare the [4.8 preset](../../GodotForkDocs/features/screen-space-shadows.md) against the release at equal internal resolution. Test multiple suns, reordered and disabled lights, zero opacity, orthographic and nearly parallel light directions, odd sizes, both eyes, and a viewport without WorldEnvironment. Toggle restriction around a moving non-caster, ordinary mesh and MultiMesh. Verify no stale shadows when changing MSAA, VoxelGI or resolution. Check grass in motion, baked transitions, vertex lighting and alpha surfaces. Capture timing only after all variants have warmed. Offline compilation cannot establish GPU output or performance.

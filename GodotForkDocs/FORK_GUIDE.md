# GodotRT 4.8 • Game project guide

For `integration/4.8` on Godot 4.8 stable. This file works alone. For details, open one file under `GodotForkDocs/features/` in the matching engine checkout. Start with `amd-gi-loading.md` for loading, `amd-gi-debug.md` for diagnostics, `dlss.md` for runtime setup or `hybrid-pip.md` for optics. For engine changes see `docs/PORTING.md`.

## Build and settings

- Use matching fork editor and export templates. Verify the running binary, Forward+ renderer and active camera. RT and DLSS need Vulkan. Version strings and saved settings alone cannot confirm feature support.
- In Project Settings use General → Advanced Settings. Check project overrides and runtime scripts. `ProjectSettings.set_setting()` changes global state in memory. Restore temporary overrides and store player preferences separately.
- In cross-build scripts check `RenderingServer.has_method()` and use `RenderingServer.call()` for optional APIs. Direct references to missing methods or enums can fail at parse time. Follow project permissions for launches and persistent changes.

## Lighting and materials

**Light defaults apply even with RT off.** New OmniLight3D and SpotLight3D nodes have shadows on and `light_size=0.05`. DirectionalLight3D defaults to `light_angular_distance=0.25` degrees. Godot can omit defaults from saved scenes. Check values when moving between builds.

- **Shared RT startup.** Enable `rendering/lights_and_shadows/raytraced_shadows/enabled` and restart before using RT shadows or AMD GI. Mesh buffers need access at creation. Hardware ray queries and buffer device addresses are required.
- **RT shadows.** Use `shadow_enabled` on eligible local lights. For the sun also enable `directional/enabled` under the RT prefix. Enable `shadow_map_enabled` for transparent receivers or local volumetric fog. Leave denoising on for soft shadows. `denoiser/temporal_frames=1` gives spatial-only filtering.
- **AMD GI.** Toggle `rendering/global_illumination/amd_gi/enabled` live after RT startup. Use one perspective view, an Environment, MSAA/SDFGI/SSIL off and no visible VoxelGI. Ready AMD reflections suppress SSR. Negative lights affect direct lighting only. Keep `near_field/sampling_mode=3` and `improvements/multibounce_estimator=2` unless comparing older behavior. For direct-only flashes set `light_indirect_energy = 0.0` and keep opaque gun materials stable. Moving bounce light can lag.
- **VBAO.** On the active Environment enable SSAO, select Ground Truth and keep Visibility Bitmask on. Environment method 2 forces Ground Truth. Method 0 follows `rendering/environment/ssao/method`, where 1 selects it. Orthographic and multiview fall back to standard SSAO. AMD GI skips VBAO by default. To opt in, set `rendering/environment/ssao/ground_truth/force_with_amd_gi` to true at runtime. Check contact darkness in motion.
- **Directional contacts.** 4.8 ignores `screen_space_shadows/`. Under `rendering/lights_and_shadows/contact_shadow/`, enable `enabled` per project (default off). Fork defaults are `restrict_casters=true`, `compact_lengths=true`, `fade_with_light=true` and `thin_caster_hardness=0.35`. Enable light shadows and `shadow_contact_shadows_allow`. Restricted mode targets visible non-casters. MSAA, visible VoxelGI or multiview can remove the restriction.

**Geometry.** Cast Shadow Off excludes RT shadow casting. `GI_MODE_DISABLED` excludes GI transport while visible surfaces can still receive GI. Use layers 1–8 for precise RT shadow filtering. Shadow rays treat cutout triangles as opaque. Shader displacement can disagree with both ray paths. For GI prefer CPU-managed 3D MultiMesh. GPU-indirect instances, lightmaps, overlays and derivative-dependent or multipass shaders can exclude surfaces.

## Level loading with AMD GI

All API calls below use `RenderingServer`. Pass the world’s `scenario` RID and the drawing viewport RID as `view`.

1. During level assembly call `scenario_set_amd_gi_preparation(scenario, [], true)`. Coordinate all views sharing that scenario.
2. Collect material RIDs including hidden and expected runtime variants. Keep resources alive. Submit `scenario_set_amd_gi_preparation(scenario, materials, false)` with an `Array[RID]`.
3. Keep drawing behind an opaque CanvasLayer. Poll `viewport_get_amd_gi_preparation_status(view)` for `ready` on fresh `rendered_frame` values. Bound the wait and handle cancellation, empty, failed, disabled or unavailable results.
4. Release holds on every exit. Clear staging with `(scenario, [], false)` on unload. New shader combinations can still trigger preparation and temporary native lighting.

## DLSS, UI and frame generation

- Windows x64 Vulkan on supported RTX hardware needs signed Streamline DLLs beside each executable or in `rendering/streamline/binary_path`. Include `sl.interposer.dll`, `sl.common.dll`, `sl.dlss.dll`, `nvngx_dlss.dll`. Enable `rendering/streamline/enabled` and restart.
- Set `scaling_3d_mode = Viewport.SCALING_3D_MODE_DLSS`. Use `scaling_3d_scale` 1.0 for DLAA, ~0.667 for Quality or 0.5 for Performance. Avoid stacking TAA. Forward+ can fall back to FSR 2. Use continuous SubViewport updates for temporal scaling. One-shot updates use bilinear scaling.
- After drawing check `viewport_get_effective_scaling_3d_mode(view)` and `viewport_get_upscaler_status(view)`. The latter describes ordinary DLSS and can be empty.
- `rendering/streamline/frame_generation` needs Reflex, supported RTX 40-series or newer hardware, `sl.reflex.dll`, `sl.pcl.dll`, `sl.dlss_g.dll` and `nvngx_dlssg.dll`. Use a standalone game with one opaque SDR view presented 1:1 to the main window. Pausing the tree suspends interpolation. Check displayed frames separately from game FPS.
- Draw standard alpha-blended canvas HUD once. Keep `rendering/streamline/hud_mask` on for UI and optic edges. Check custom blending and screen-alpha reads. `reactive_mask` applies to 3D transparency.

## HybridPiP • one camera, sharp lens, lower-resolution surroundings

Check for `viewport_prepare_resident_hybrid_pip` and wait for AMD GI readiness. Keep ordinary FOV zoom available. Screen/depth/normal readers, `use_fov_override`, custom projection writes, camera DoF, auto-exposure, volumetric fog, compositor callbacks and GI debug views can force fallback.

1. **Layout.** Read `viewport_size` from `viewport_get_hybrid_pip_status(view)`. Define a pixel-aligned source rectangle and 3–16 ordered convex opening vertices in final output pixels. Normalize X and Y separately. Recompute after resize. Keep crop dimensions fixed during movement.
2. **Example.** For 360² → 1080² at 3×, under `rendering/hybrid_pip/` set `native_aa=5`, `native_resolve_scale=3.0`, `native_scale=1.0/3.0`, `magnify_aperture=true`, `lens_only=true`, `background_reconstruction=2`, `background_fxaa=false`, `native_fsr1=false`. Preserve ordinary viewport scaling. Check actual `native_input_size` and `native_target_size`.
3. **Warm once.** Call `viewport_set_hybrid_pip_region(view, rect, aperture)`, then `viewport_prepare_resident_hybrid_pip(view, Vector2i.ZERO)`. Under a loading cover call `viewport_set_hybrid_pip_active(view, true)`. Wait with a timeout for `resident_state` active or fallback, then deactivate. Toggle only active during repeated use. Confirm activation before changing presentation.
4. **Mask.** Submit local glass and housing triangles via `viewport_set_hybrid_pip_mask_geometry`. Update `viewport_set_hybrid_pip_mask_transform` with the local-to-camera transform. Check `geometry_mask` and `frame_generation_optic_overlay`. Hidden imagery under the housing reduces edge distortion. Fast pans can still distort.
5. **Motion.** `viewport_set_hybrid_pip_optic_pose(view, rect, aperture, source_offset, eye_box)` adds a normalized offset to the opening center. Eye-box XY shifts the clear disk in lens radii. Z sets radius, zero disables shading. The plain region setter clears the pose. Keep the opening inside the reconstructed footprint.
6. **Reticle.** For a square crop with origin C, glass center G, sampling axis A and zoom Z, map point P to `C + (P − C) × Z − round((A − C) × Z − (G − C))` in output pixels.
7. **Release.** Deactivate, call `viewport_set_hybrid_pip_enabled(view, false)` and restore overrides. Ordinary views need no preparation.

## Troubleshooting

Compare one effect at a time, still and moving. For GI omissions briefly enable `rendering/global_illumination/amd_gi/debug/exclusion_reports` and poll `viewport_get_amd_gi_diagnostics(view)` sparingly. Restore settings afterward. Headless checks cannot verify rendered quality, GPU cost or frame delivery.

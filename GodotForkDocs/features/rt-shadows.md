# Ray-traced shadows • 4.8

Forward+ on Vulkan with hardware ray queries and buffer device addresses. The [shared foundation](shared-raytracing.md) supplies mesh access. The standalone shadow branch replaces eligible opaque shadow maps. The combined build also uses the foundation for AMD GI. Enabling GI and opting the sun into traced shadows are separate choices.

## Enable and control

Enable **Rendering → Lights And Shadows → Raytraced Shadows → Enabled**, then restart the editor and game. Mesh buffers acquire acceleration-structure usage when uploaded. This master switch cannot safely be enabled midway through a run.

Local lights use raytracing when eligible and `shadow_enabled` is true. Enable `directional/enabled` separately for DirectionalLight3D. Other settings below can change at runtime with `ProjectSettings.set_setting()`. Changing a setting does not save it to disk. Directional routing and its fallback-map settings are snapshotted together at the next frame boundary.

All paths below are relative to `rendering/lights_and_shadows/raytraced_shadows/`.

| Setting | Default | Purpose |
| --- | --- | --- |
| `enabled` | `false` | Restart required. This also controls mesh access for shared ray tracing. |
| `samples_per_light` | `1` | Rays per selected light and pixel. More samples reduce noise and increase GPU cost. |
| `max_ray_distance` | `0` | Optional ray-distance cap. Zero leaves the light-derived range. |
| `softness_scale` | `1.0` | Scales light-size softness, from zero to one. |
| `accurate_occluder_distance` | `true` | Nearest blocker for more consistent soft-shadow filtering. Disabling permits early termination. |
| `denoiser/enabled` | `true` | Adaptive per-light temporal and spatial filtering. Measured contacts use current-frame visibility. Disable to inspect raw sampling. |
| `denoiser/spatial_passes` | `1` | A-trous iterations, 1–5. |
| `denoiser/temporal_frames` | `5` | Accumulation window, 1–64. This is a target at 60 FPS, adjusted for the render interval and capped at eight frames. One disables history blending. |
| `denoiser/min_filter_pixels` | `1.0` | Minimum spatial reach where a nonzero penumbra exists. |
| `denoiser/history_clamp_sigma` | `0.3` | History-clamping strength. Zero disables clamping. |
| `directional/enabled` | `false` | Opt the sun into raytracing. |
| `directional/caster_distance_scale` | `2.0` | Extra caster-search extent toward the sun, relative to its shadow distance. |
| `directional/scatter_casters` | `1` | MultiMesh directional coverage: 0 disabled, 1 near camera, 2 full distance. |
| `directional/scatter_distance` | `25.0` | Radius for near-camera MultiMesh directional coverage. |
| `directional/demoted_shadow_mode` | `2` | Remaining directional map: 0 keep authored, 1 orthogonal, 2 two splits. |
| `directional/demoted_shadow_size` | `1024` | Remaining directional atlas size. Zero keeps native configuration. |

For OmniLight3D and SpotLight3D, `light_size` controls emitter size in meters. New nodes default to shadows enabled and size `0.05`. DirectionalLight3D instead exposes `light_angular_distance` in degrees, defaulting to `0.25`. These defaults apply even when RT is off. Explicitly saved values remain authoritative.

`Light3D.shadow_map_enabled` explicitly retains a supplementary map for consumers that cannot use the opaque screen-space RT result, such as transparent shading and local-light volumetric fog. It does not replace opaque RT shading with a map. Without that supplement, transparent receivers can be unshadowed by an RT light. Directional volumetric fog has a separate ray-query path.

The conservative temporal filter replaces the old temporal implementation.
Former `denoiser/adaptive_temporal` and `denoiser/lag_response` keys are ignored.
Use `denoiser/temporal_frames=1` for spatial-only comparisons. Use `denoiser/enabled=false`
for raw samples. Spatial-only can retain moving noise in broad penumbras.

## Coverage and limits

- MeshInstance3D and MultiMesh geometry can cast, including CPU particles/GridMap when represented by MultiMesh. GPU particles do not enter the triangle acceleration structure.
- Current skinned/blend-shape positions and in-place vertex/index updates are supported. Custom shader vertex displacement is not applied to the acceleration structure. A waving raster blade can therefore disagree with its traced shape.
- Alpha-cutout textures are not evaluated by the shadow ray query: admitted triangles are opaque. Material shadow-casting exclusions are honored, but this does not provide texture-shaped foliage shadows.
- `cast_shadow = Off` removes an instance from **shadow** collection. In a combined build AMD GI can still need the same geometry for indirect light.
- Layer masks are folded from 32 bits into 8 for ray queries. Layers 9–32 alias lower layers. Use the first eight layers when exact RT isolation matters.
- At most 255 lights have stable RT slots. Each pixel shadows at most four selected lights. Additional overlapping RT lights can illuminate it without RT occlusion. This is not a per-pixel fallback to shadow maps.
- The gather and shadow TLAS have 65,536-entry ceilings. A surface or MultiMesh element can consume an entry. Surface-specific exclusion uses a 32-bit mask, so do not depend on independent exclusion beyond surface 31.
- Geometry admission is budgeted. A scene with many new surfaces can acquire traced shadows over several updates. Reducing display resolution does not remove this geometry work.
- Ray queries use the mesh's main triangle geometry rather than raster LOD selection or `ArrayMesh.shadow_mesh`. Triangle backface culling is disabled in the shadow TLAS.

The built-in 4.8 directional contact effect can run alongside an RT sun. It only sees visible depth. Its controls are separate from the RT filter. Reflection probes, stereo views, area lights and unsupported hardware keep shadow maps. When directional RT is on, the reduced cascade and atlas settings can affect fallback views too.

## Checking results

Compare raw, spatial-only and default filtering on a moving soft shadow and a hard contact. Check transparent surfaces and fog separately. Set `GODOT_RT_DEBUG=1` before launch for collection, build, light-slot and shadow-map counts. Geometry admission and ray cost are different, so measure CPU and GPU times independently.

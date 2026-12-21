# AMD GI diagnostics and advanced controls

In 4.8 Project Settings, use General with Advanced Settings enabled and search for `amd_gi`.
Setting keys and runtime access are unchanged.

Read [setup and normal controls](amd-gi.md) first. All short setting names here use
`rendering/global_illumination/amd_gi/` and are live global `ProjectSettings` values.
Diagnostics are opt-in and do not automatically write capture files.

## Sampling and filtering

Keep the defaults unless comparing a specific quality or performance tradeoff.
Ray compaction is enabled by default.
The bounded tuning and experimental improvements have their own linked guides.

| Setting | Default | Meaning / tradeoff |
| --- | --- | --- |
| `denoiser` | `true` | Diffuse temporal/spatial denoising. Reflection filtering has its own selector. |
| `importance_sampling` | `true` | Guides diffuse probe directions using previous radiance and surface cosine, without adding primary rays. |
| `brdf_sampling` | `true` | Uses native albedo/metalness/roughness for AMD's choice of specular or diffuse-guided samples. |
| `adaptive_sampling` | `true` | Redirects the existing probe update budget toward uncovered tiles. |
| `probe_cache` | `true` | Retains displaced probes for reuse; disabling saves the retained pool and related work. |
| `cache_all_hits` | `true` | Accumulates every registered cell hit. Disabling selects one hit per cell; it does not reduce the primary probe-ray count. |
| `emissive_sampling` | `true` | Samples triangle emitters for world-cache lighting. Disabling retains emission seen by primary hits. |
| `sky_sampling` | `1` | 0: uniform hemisphere; **1: cosine hemisphere**; 2: luminance importance. Cosine is the recommended starting point. Importance can help a bright, concentrated sky but adds texture reads. Independent of probe `importance_sampling`. |
| `light_resampling` | `false` | Optional temporal reuse of previous light samples. Fresh GridStream light sampling remains active when false. Reuse adds substantial memory/work; compare on the intended scene. |
| `reflections/denoiser` | `1` | 0: AMD split-ratio X/Y; **1: AMD a-trous**; 2: disabled. Split is a comparison option with detail/stability/striping tradeoffs, not a proven faster or better preset. |
| `reflections/filter_passes` | `4` | 2-8 a-trous reconstruction passes; unused by split mode. |
| `reflections/firefly_filter` | `true` | AMD rank marking and cleanup before reflection reconstruction. Independent of denoiser selection. |
| `reflections/ray_compaction` | `true` | GPU compaction/indirect dispatch for rays that actually need tracing; preserves the sampling algorithm. |

## Runtime overlay API

```gdscript
const GI := "rendering/global_illumination/amd_gi/"

func choose_debug_view(mode: int) -> void:
    ProjectSettings.set_setting(GI + "debug/view", clampi(mode, 0, 37))

func enable_reports(enabled: bool) -> void:
    ProjectSettings.set_setting(GI + "debug/statistics", enabled)
    ProjectSettings.set_setting(GI + "debug/exclusion_reports", enabled)

func read_diagnostics() -> Dictionary:
    return RenderingServer.viewport_get_amd_gi_diagnostics(
        get_viewport().get_viewport_rid()
    )
```

Poll at a modest rate, such as 4 Hz. The query returns a detached per-viewport
snapshot and synchronizes with the render thread; it does not request a new GPU
readback. An empty dictionary means no available diagnostics, including both
reporting switches off. Top-level `frame` is the latest GI frame; `gpu.frame` is
the sampled frame. `scene` describes transport candidates, while `collection`
reports earlier collection exclusions. Each exclusion stage provides exact totals
and up to 4096 detailed entries. Collection entries include object IDs.
`zero_indirect_energy` identifies direct-only lights omitted from the GI list.
Those lights can still illuminate surfaces and cast shadows.

GPU fields include occupied/active tiles, occupied/full buckets, sampled cells,
64-bit sample sum, maximum count, valid/updated screen probes, valid retained probes,
primary/secondary compacted hit records, and 17-bin occupancy/overflow histograms.
Overflow counts are **failed attempts**, not unique missing tiles.

| Setting | Default | Behavior |
| --- | --- | --- |
| `debug/view` | `0` | Display selector below. Does not reset GI history. |
| `debug/statistics` | `false` | Full cache scan and synchronous GPU readback on sampled frames. Exclude those frames from performance comparisons. |
| `debug/readback_interval` | `60` | GI render frames between snapshots, range 1-3600. First enabled frame samples immediately. |
| `debug/exclusion_reports` | `false` | Enable CPU collection/transport exclusion details. |
| `debug/mip` | `0` | Raw cache mip 0-3; adaptive filtered views select their own mip. |
| `debug/indirect_cache` | `false` | Inspect indirect rather than direct cache. Propagation always uses indirect; black when multibounce is off. |
| `debug/max_age` | `60` | Age heatmap scale and tile visibility limit. Zero shows only currently touched tiles. |
| `debug/atlas_page` | `0` | Page through occupied tiles, buckets, or retained probes. Missing pages are black. |
| `debug/exposure` | `0` | Radiance-view EV, -16 to 16. Native material/direct/indirect displays retain scene tonemapping. |
| `debug/sample_scale` | `32` | Count/overflow heatmap maximum; does not change ray budgets. |

Disabling a compute display frees its full-size output texture. Disabling statistics
releases its full counter buffer, retaining a tiny inactive binding. Overflow view
uses counters without requesting readback. Normal rendering performs no diagnostic
GPU readback or exclusion reporting.

## Display values

| Value | Display | Interpretation |
| --- | --- | --- |
| 0 | Normal rendering | Default. |
| 1 | Indirect only | Native ambient/diffuse GI and indirect reflections. Complete feedback is captured before direct light/emission are hidden. |
| 2 | Reflections | Resolved AMD reflection radiance. |
| 3 / 4 | Screen probes / directions | Radiance atlas / the same direction across probes. |
| 5 / 6 | Probe coverage / age | Validity / last-traced age. |
| 7 / 8 | Cache radiance / samples | Raw directional cells at selected mip. |
| 9 / 10 / 11 / 12 | Filtered cache / filter gain / filtered samples / selected mip | Adaptive reconstruction and its supporting evidence. |
| 13 / 14 / 15 | Tile occupancy / age / coverage | Filled cells / last-touched tile age / cells with evidence. Tile age is not cell radiance age. |
| 16 / 17 | Bucket occupancy / overflow | Fullness / failed allocations this frame. |
| 18 / 19 / 20 / 21 | Albedo / alpha / specular F0 / direct only | Native display isolation after feedback capture. Alpha shows surviving fragments, not discarded fragments. Direct-only excludes emission and indirect light. |
| 22 | Propagation | Actual accumulated multibounce cache radiance. |
| 23 | Raw reflections | Before spatial/temporal reconstruction; firefly cleanup may already have run. Disable cleanup to inspect untreated samples. |
| 24 / 25 / 26 | Shading normals / geometry normals / roughness | Native receiver inputs. |
| 27 | Previous feedback | Previous outgoing direct, emission, and indirect lighting; black on reset. |
| 28 / 29 / 30 / 31 | Retained probe radiance / seed age / occupancy / LRU activity | Incoming LRU order. Seed age may predate a radiance update. Gray: unclaimed; blue: reused; green: new/evicted; red: invalid. |

## Scene-space tuning views

Set `debug/view` to these values in the existing overlay; 0 restores normal rendering.
Switching views does not reset GI or disable its denoiser. These are display-only,
without synchronous GPU readback. Do not use debug-view frames for performance A/B.

| Value | Display | What to look for |
| --- | --- | --- |
| 32 | World cell footprint | Checkerboard on visible surfaces shows the base world-cell size. Green means your distance tuning selected a smaller cell than default; gray means unchanged. This is the geometric footprint, not actual directional cache occupancy or its selected filtering mip. |
| 33 | Diffuse history | Fixed scale: red = little history, blue = intermediate, green = near 64 retained samples. Black on sky or with diffuse denoising disabled. Shows the retained count after temporal processing, not elapsed frames or the world-cache history setting. |
| 34 | Diffuse before denoising | This frame's reconstructed diffuse input before the final temporal/spatial denoiser. Already includes cached lighting and probe processing; NOT uncached ground truth. |
| 35 | Diffuse after denoising | Final diffuse estimate, using the same display exposure as 34. Neither includes material response, direct lighting, ambient addition, or glossy reflections. |
| 36 | Near-field lighting | Screen-space lighting contribution before final denoising. Inspect changing nearby surfaces and flashlight bounce. |
| 37 | Near-field occlusion | Raw visibility before denoising. White is open, darker is more blocked. Missing surfaces also show black. This controls the probe lighting cone independently of VBAO. |

For flashlight lag, switch between 34 and 35 while repeating the same on/off test.
If both lag, delay already exists before the final denoiser. If only 35 lags,
that denoiser adds delay. View 33 shows retained history; existing cache views 8/11
show cache sample counts. These views narrow down the cause; they do not measure
response time or automatically identify a fault. Keep debug exposure fixed.

For distant patches, use 32 to check whether tuning actually changes cell size at
the problem surface, then 34/35 to locate when the patch appears, and 37 to inspect
near-field occlusion. Existing atlas views 9/12 show actual cache filtering/mips.

## Editor viewport

AMD GI is not restricted to running games: the editor's perspective 3D viewport
uses the same renderer. Enable the RT-shadow startup master before launching the
editor, then AMD GI; use Vulkan Forward+, MSAA off, and a suitable scene Environment
without SDFGI/SSIL or visible VoxelGI conflicts. Orthographic views do not run AMD GI.
Use the scene's actual Environment instead of a different editor preview setup.
The code path is verified; editor output on target hardware still needs acceptance.

In Project Settings, enable Advanced Settings and search for `amd_gi/debug/view`.
Select a view there for the editor. Runtime panel changes in a separately running
game do not change the editor process. Game-only scripts/spawned lights are absent
unless they execute in the editor; use an authored light to inspect editor response.
If the editor is idle and not redrawing continuously, history advances only when
frames render. Editor timings and lighting are not a substitute for gameplay tests.

Cache displays are paged atlases of actual directional 8x8 tiles, not estimated
lookups over visible surfaces. Coarser mip cells cover larger blocks. Tile expiry
can change page membership. Heatmaps run red through blue to green as values rise;
coverage is green for valid evidence and red for missing evidence.

## Advanced quality controls

| Setting | Default | Meaning |
| --- | --- | --- |
| `near_field/sampling_mode` | `3` | Live. 0 original, 1 per-axis projection only, 2 per-axis with closer taps and invalid sample rejection, 3 stable cone using the same taps as 2. Mode 3 reduces angle-dependent dimming. Check small dark recesses. All modes make four attempts within a 20 cm radius. History stays live, so let it settle before comparing views 34–37. |
| `screen_feedback` | `false` | Optional diffuse-hit feedback, effective only with multibounce off and compatible native indirect-light multipliers. Default near-field SSGI and reflection-hit feedback remain independent consumers of previous opaque lighting. |
| `continuation_probability` | `0.3` | Fraction of eligible continuations traced (0.05–1). Corrected cache modes average actual traces and compensate uncached samples only. See [estimators](amd-gi-improvements.md). |
| `minimum_cell_size` | `0.1` | Minimum world-cache cell size; actual size also depends on distance, resolution, and FOV. |
| `cache_bucket_exponent` | `14` | 2^exponent buckets, 16 tiles per bucket; range 8-14. Default 262144 tiles. Smaller caches save memory but increase overflow and missing coverage. |
| `max_distance` | `1000000000` | AMD reference ray limit. Lower values are a nonbaseline quality tradeoff and do not reduce CPU scene collection. Only stored probe reprojection distance is capped at 65504. |
| `reflections/trace_roughness_threshold` | `0.2` | At or below this roughness, trace. Middle roughness uses stochastic lookup in four screen probes; missing coverage does not request a fallback ray. |
| `reflections/probe_roughness_threshold` | `0.6` | Above this, use diffuse probe irradiance approximation. Keep at least as high as the tracing threshold. |
| `reflections/split_radius_full` / `split_radius_half` | `11` / `11` | Split filter only, radius in full-resolution pixels, range 1-32. Half-resolution mode has a full-width, half-height intermediate. |
| `reflections/firefly_low_threshold` / `firefly_high_threshold` | `0.0` / `1.0` | Reference rank thresholds; defaults do not reject ordinary rank outliers. Narrower bounds enable more rejection. |
| `reflections/firefly_mark_radius_full` / `firefly_mark_radius_half` | `2` / `3` | Sample-grid radius, range 0-16; zero is center-only. |
| `reflections/firefly_cleanup_radius_full` / `firefly_cleanup_radius_half` | `1` / `2` | Sample-grid cleanup radius, range 0-16. |

Do not use `material_atlas_mb`, `material_tile_size`, `material_adaptive_resolution`,
or `material_preparation_budget` to tune production AMD GI: these settings only
control the legacy uncached RTGI validator's material capture. Production shading
uses native material source.

For sky comparisons, `sky_sampling=0` selects uniform hemisphere, `1` cosine,
and `2` luminance importance. Importance samples a separate box-mip sky hierarchy,
adding six face reads and four per traversed mip per fresh sky candidate. It can
better target a sun disk but is not universally preferable to cosine sampling.
This does not change the primary diffuse probe budget.

Verify all views 0–37 separately, including the sampling and filter combinations used in the project. Offline shader checks cannot establish visual quality.

For bounded cache/denoiser responsiveness and distant-detail experiments, see
[live tuning and game-panel integration](amd-gi-tuning.md). Defaults remain unchanged.

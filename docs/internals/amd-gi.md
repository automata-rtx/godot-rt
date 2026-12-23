# AMD GI implementation and rebuild contracts

The AMD GI 4.8 branch includes the shared RT core through the Forward+ pairing update `5265c8dd42`, based on Godot 4.8 stable `6b1d9928da`. Read [shared geometry](shared-raytracing.md), [native material integration](rt-materials.md) and [preparation](amd-gi-preparation.md) for their respective ownership rules. See [setup and defaults](../../GodotForkDocs/features/amd-gi.md) for project configuration.

The standalone GI branch uses native shadows. The combined build integrates its RT shadow sibling and HybridPiP. Keep one mesh cache, one update scope and separate TLAS objects. Both consumers use `RaytracingGeometry::ray_query_hit_range()` for query-only instances. Regional rendering requires the stricter `AMDGI::is_regional_supported()` limits and a prepared GI material set. Preserve the shared batch and the per-region histories when integrating the scheduler.

## Baseline and responsibility split

The algorithm baseline is AMD Capsaicin GI 1.2, commit
`914b91596cd119eda85fbc1d3c7ee6ac391b1452`. `thirdparty/amd_gi/README.md` records
provenance and `generate_blue_noise.py` reproduces the bundled sequence. Keep the
license and pinned source identity. A new AMD version is an algorithm migration,
not an incidental Godot port; do not silently substitute it.

Godot owns scene/material lifetime, buffer creation, GPU dependencies, shader
translation, visible receiver inputs, light conventions, and presentation. AMD
provides probe/cache sampling, GridStream proposals, reconstruction and
denoising. The fork changes secondary accumulation and the near-field cone
as detailed below. GLSL translation and native material dispatch adapt the
reference to Godot. Keep the original comparison modes available.

## Source map

The owner-authorized [improvement experiments](../../GodotForkDocs/features/amd-gi-improvements.md)
use `FrameUniform.options[2]` bits 0â€“6; `options[1]` remains the reflection-enable
flag. Bit 3 defaults on, bits 0â€“2 and 6 default off. Toggling a bit resets history; bit 0 also reallocates
cache storage. No ABI size or new descriptor is required. Response state uses
88 trailing bytes per cache tile (packed atomic byte updates), unused probe
`normal.w`, and the unused upper half of `StoredPixel.delta`. Clear new/reused tile
metadata, preserve response during reprojection, and keep confidence separate from
sample counts. Zero flags select the reference accumulation and scheduling paths. The selected response refinement uses a 0.002 absolute detection floor
and squared-confidence interpolation of fresh-sample weight (history endpoints
64 and 3). Test motion and noise on the target GPU before changing defaults.

Bit 3 controls emitter transitions in `WorldData::update_light_order`. The logical
light order is sky, sorted analytic lights, then emitter triangles. At an
emitter zero crossing, an otherwise stable light prefix permits reuse: new
triangles append to the list and old out-of-range samples are already rejected
before evaluation. Require an eligible powered analytic light in both frames.
Keep full resets for sky-count and analytic zero crossings. With light
resampling active, compare ordered light-instance IDs and types per view.
If that prefix also changed during a retained transition, set `options[3]`
for one frame so `reservoir_reset` clears the previous hash keys. Cached
radiance, probes and pixel history continue through that transition.

### Secondary diffuse lighting

Bits 4â€“5 select `improvements/multibounce_estimator`. Mode 0 retains the reference
hit-only average and inverse survival gain. At 30% probability this amplified the
extra indirect lighting about 3.26 times relative to tracing every continuation
in two neutral lab views. Modes 1 and 2 keep the existing ray budget and store
unboosted outgoing radiance times BRDF divided by the directional PDF.

- Pass 13 leaves a zero direction for skipped rays. A traced miss has a unit
  direction and negative distance. Count it as a black secondary sample. Ignore
  a failed registration, an unattempted ray or an ineligible owner.
- Pass 31 writes a pending sum and count for the parent cell. Pass 27 consumes
  that batch on the next active update. An empty batch preserves history until
  normal expiry or invalidation. Mode 1 uses the old blend for nonempty batches.
  Mode 2 adds sums and counts before scaling both by the same factor to cap
  evidence. Response limits still apply. The direct estimator is unchanged.
- Resolve long primary connections once from the cache. Short all-hit primaries
  use their own continuation divided by survival probability, including the
  zero contribution for a skipped trial. Short single-owner primaries share
  cached indirect light. Never add a separate short-secondary estimate to the
  same complete cached path. Keep native and regional pass ordering identical.
- Run `GODOT_AMD_GI_VALIDATE_BOUNCES=1` to check pending counts per active cell
  and `GODOT_AMD_GI_VALIDATE_HITS=1` for all-hit membership. These read back GPU
  data. Disable both for timing. Check means at 15%, 30%, 60%, 100% separately
  from noise and the residual against a multi-bounce reference.

### Local diffuse response

Bit 6 enables `improvements/coherent_denoising` for pass 41. The upper
half of `StoredPixel.delta` holds probe confidence up to reprojection.
After that confidence is consumed, store a signed trend there for the next
frame. Use the same accepted previous-surface taps, weights and history
reset as radiance. A missing observation clears evidence. A valid black
sample can still vote for darkening. The flag participates in history reset
so previous probe confidence cannot be interpreted as a trend on activation.

Use a bounded relative luminance residual with an absolute floor. Accumulate
one eighth per frame. Above 0.65 agreement smoothly limit retained samples
to eight at 0.9. Scale the sum and count together before adding fresh light.
Never lengthen a shorter history. No changes to tracing, cache updates,
specular history or direct lighting. Check repeated flashes, beam motion and
static grain separately. Timing the final image alone cannot isolate cache lag.

Bit 7 enables `improvements/sustained_response` inside the existing bit 0
response path. Preserve the shared world cache and per-view probe state layout.
A direct observation can advance a same-direction streak above a 14% relative
difference. A probe needs 16 or more matched angular bins and a 25% difference
for the faster rule. Compare against the brighter value with a 0.002 absolute
floor. Two votes can confirm a change. A current increase above 2.5 times the
old value, a sparsely matched probe or a secondary cache observation uses the
original 35% threshold and three-vote rule. A streak counts observations,
which may be separated by frames. This cannot identify a muzzle flash.
Keep direct-only flash authoring separate.

Preserve the original confidence decay, count limits, mip selection and probe
scheduling. A trial that diverted updates from quiet regions to nearby
spotlight cones slowed the MP5's response when the beam returned. Surfaces
receiving bounce can be outside the beam. Check both the lit patch and
indirect receivers before considering another scheduling change.

The remaining response flags use the same uniform and reset handling in
normal and regional rendering. Keep these three controls independent.

- Bit 8 (`faster_diffuse_filter`) needs bit 6. Following the existing history
  clamp, blend the retained RGB sum toward current light times retained count
  with at most 18% gain. Require agreement with the signed trend, fade out
  near convergence and suppress large upward impulses using the previous
  color delta. Keep the sample count and spatial blur mask intact.
- Bit 9 (`probe_freshness`) needs bit 0. During both spatial passes use the
  center probe's change confidence to reduce older neighbors' RGB weights
  by up to 65%. Use the last trace frame to identify age. Normalize RGB
  separately so distance, geometry rejection and hit tests remain unchanged.
- Bit 10 (`preserve_cache_detail`) needs bit 0. For existing first-bounce
  cells with at least two fresh hits, save the spatial count capped at the
  configured history limit. Apply normal temporal response, then rescale
  the filtered sum and count together to restore that support. This affects
  mip selection, parent weights and the stored count on subsequent updates.
  Preserve single-hit, absent and secondary behavior.

### Direct-only lights

See the [lab controls and deferred game integration](../validation/amd-gi/BOUNCE_LAB.md).

Exclude lights with zero indirect energy in the AMD GI collector before building
the analytic list. Preserve native light indices and shadows. Both Forward+
stages must read the same feedback energy offsets as LightStorage (directional X,
omni Y, spot Z, area W where supported), including zeros. Near-field lighting
still reads the previous opaque pass even with diffuse hit feedback disabled.

Paths are relative to the engine root. Abbreviated `shaders/`, `storage_rd/`
and environment filenames in the table are under `servers/rendering/renderer_rd/`.
Use symbols rather than historical line numbers.

| Area | Primary files / symbols |
| --- | --- |
| Public settings | `core/config/project_settings.cpp`, `rendering/global_illumination/amd_gi/` |
| Collection | `servers/rendering/renderer_scene_cull_raytracing.cpp` gathers stable ordered scenes and supplies current poses |
| Renderer ownership | `renderer_scene_render_rd_rt.cpp` dispatches both clients. `forward_clustered/render_forward_clustered.cpp` owns GI creation, suspension, retirement and idle polling |
| Shared geometry | `environment/rt_geometry.*` owns the per-surface cache. GI receives a borrowed reference |
| GI scene and binding records | `servers/rendering/renderer_rd/environment/rt_gi_scene.*`: `RaytracingGIScene`, source-material contexts, emitters/lights, GI TLAS |
| Material compiler | `servers/rendering/renderer_rd/environment/rt_material_source.*`; `shaders/effects/rt_material_source_inc.glsl` |
| Orchestration and ABI | `servers/rendering/renderer_rd/environment/amd_gi.{cpp,h}`: `AMDGI`, `ViewData`, `Pass`, `PushConstant`, `FrameUniform` |
| Preparation recovery | `servers/rendering/renderer_rd/environment/amd_gi_pipeline_preparation.h`, `prepare_scene_material_pipelines`, `update_material_pipelines` |
| Algorithm shader | `servers/rendering/renderer_rd/shaders/effects/amd_gi.glsl` and `amd_gi_*_inc.glsl` |
| Native lighting / emitters | `shaders/effects/rt_gi_transport_inc.glsl`, `shaders/effects/rt_gi_emitters.glsl`, `shaders/effects/amd_gi_lights_inc.glsl` |
| Sky conversion | `shaders/effects/amd_gi_environment.glsl`, `amd_gi_sky_sampling_inc.glsl` |
| Receiver/composite | `servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp`, `shaders/forward_clustered/scene_forward_clustered.glsl` |
| RD synchronization | `servers/rendering/rendering_device.cpp`, `rendering_device_graph.cpp`, Vulkan device driver |
| Public diagnostics | `RenderingServer::viewport_get_amd_gi_diagnostics`, `AMDGI::get_diagnostics`, `amd_gi_debug*_inc.glsl` |

`rt_material_capture.*` is the legacy uncached validator. Its atlas controls do not
control production AMD GI; porting that capture as the production material path
would lose native material fidelity and resurrect obsolete tuning assumptions.

## Startup, collection, and shared geometry

Mesh storage latches the startup switch through `RaytracingGeometry::is_enabled()`. Device addresses and ray queries must be available when buffers are created. The live GI setting can then enable the client independently of shadow maps.

`RenderForwardClustered::configure_gi` selects the AMD source-material path or the transport validator. AMD requires half floats, 38 storage buffers and 12 storage images per stage and aggregate layout, eight color attachments and at least 32 KiB shared compute memory. The RD coordinator requires Vulkan, one view, no MSAA, an Environment, and no SDFGI or SSIL. The culler excludes visible VoxelGI and the AMD path excludes orthographic views.

Keep the resident main scene while an incompatible auxiliary view suspends AMD GI. Require fresh scene readiness before the next draw. Empty eligible scenes and GI disable must release GI-only geometry. Reflection probes skip GI collection. Poll idle compilation while no scene is active and join workers before the shared RD owner shuts down.

Collection scans participating scenario geometry independently of camera position;
`max_distance` limits rays, not CPU collection. Stable RID order is rebuilt only
when `gi_order_dirty`. Visibility, camera layers, GI mode, overlays, lightmaps, and
visible VoxelGI affect eligibility. Keep CPU collection exclusions separate from
surface/material exclusions so diagnostics explain where geometry disappeared.

CPU-managed 3D MultiMesh expands the visible count with parent x element transform,
per-element bounds, color, and custom data. Reuse mesh geometry while maintaining
per-element transport identity. GPU-indirect MultiMesh and shader-deformed vertices
must remain explicitly unsupported until their actual data/lifetime is integrated.

`InstanceGeometryData::rt_multimesh_expansion` retains only world transforms and
bounds. Its key includes full MultiMesh/mesh RIDs, rendered-buffer revision, parent
transform, mesh bounds, and visible count. Advance `multimesh_get_buffer_revision`
at actual backend allocation/layout changes, element writes, and bulk uploads,
including physics interpolation. Dependency/AABB notifications are insufficient:
custom bounds can suppress them. Revision zero disables reuse. Destroy the cache
with its instance base data, including base-type changes; keep material, layer,
uniform, color/custom-data, and participation inputs live.

Each rebuilt expansion also receives a globally monotonic generation. GI inputs
carry that generation and the complete first-element count, allowing scene
preparation to retain a parent group without inspecting every child again. Never
replace it with a per-parent counter that restarts on recreation or infer parent
stability from only the first child's transform. Zero/incomplete group metadata
uses full preparation.

Collection also retains complete unchanged MultiMesh blocks directly in its
existing dense input vector. Current eligibility and shared material/mask/uniform
fields are checked before skipping child emission; changed inputs overwrite a
cursor prefix and the remaining tail is trimmed. Scenario/view changes cannot
bypass these checks. Compare both retained and reconstructed inputs on changes.

`RaytracingGIScene::geometry_preparations` shares successful copied geometry
descriptors by full mesh/posed-instance RID and surface. Refresh each source once
per `update_scene` epoch (`material_frame`), not once per engine frame: multiple
viewports/scenes can update in one frame. Never retain a borrowed shared-geometry
map pointer or reuse a previous epoch's source buffers/pose metadata.

`RaytracingGIScene::retained_groups` keeps unchanged dense Hit/AS/Context ranges in
place after current resource refresh. Full identity/count/order, parent metadata,
shader/next-pass state, geometry/pose revisions and native base Context must match.
Changed groups reconstruct their slots; membership changes and final cursor
truncation preserve dense GPU IDs. Source emitter batches/ranges can also remain
in place because they contain geometry/IDs, not evaluated emission. Their batch
and triangle prefixes and emissive-sampling state must match; earlier emitter
membership changes or sampling toggles reconstruct affected offsets.
Record disjoint emitter updates together. See the [buffer lifetime and validation
requirements](rt-materials.md) before changing the dispatch layout.
Failed preparation invalidates group reuse before partial writes can be published.
Live material uniforms, textures, `TIME`, offscreen texture usage and pruning
touches remain active. See [material reuse contracts](rt-materials.md#implemented-cpu-reuse). Measure high-churn cases separately.

`update_raytracing_scene` brackets **both** shadow and GI updates with shared
`RaytracingGeometry::UpdateScope`. GI has separate transport records
and TLAS, while mesh BLAS/deformation are shared. Releasing GI must not evict a
shadow consumer's geometry. Dynamic skinning, BLAS writes, TLAS instance-buffer
reads, and ray queries must depend on the same frame's data through RD's graph.
Preserve explicit build-input reads, indirect arguments and storage writes in the RD graph. See the [shared ownership contract](shared-raytracing.md).

## Material and light identity

Native source-material contexts permit material/resource updates independently
of mesh BLAS identity. Shader layout changes revise the source-program signature;
uniforms/textures/instance data update the appropriate bindings rather than
forcing all geometry to rebuild. See [material implementation](rt-materials.md)
for supported shader semantics, material sharing, resource changes, alpha queries,
and lifetime invariants. Unsupported semantics must remain diagnosed exclusions.

Emitter classification follows whether the shader writes EMISSION, not whether
its current evaluated RGB is nonzero. Muzzle-flash dark phases must not repeatedly
reclassify geometry or recompile a global material layout. Dynamic lights retain
logical light counts independently of storage capacity. Sampling masks, Godot
attenuation/energy, emitter coordinates, and indirect multipliers must reach the
native transport boundary. Negative lights remain excluded from GI feedback and
sampling while native direct lighting stays intact.

The GPU prepares triangle emitters and GridStream light proposals. Fresh proposals
remain active with `light_resampling=false`; that switch controls optional temporal
reservoir reuse only. Historical indices are validated against the current logical
light list. A flat grid axis is one cell; do not invent thickness. Supported affine
emitter coordinates feed AMD's existing filtering formula; unsupported nonlinear
mapping retains a diagnosed fallback, not a promise of arbitrary shader support.

## Per-view data and pass flow

Probe filtering shares the six spatial neighbors and the 64 local hemisphere directions within each 8x8 workgroup. All lanes must reach the barrier. Preserve per-direction rejection and accumulation order, including hit-distance averaging.

Keep the 64-byte trace record at binding 38 separate from the 16-byte full-size history at 39/40. Both spatial denoisers pack half4 color/count and half4 deviation/distance. The temporal pass reads both, stores new half4 color/count and repurposes the auxiliary words for diagnostic roughness. Only color/count crosses frames. Update both the C++ allocation and the glossy history readback together with the shader layout.

`ViewData` owns screen/probe, reconstruction, feedback, and reflection histories
and holds a strong reference to `WorldData`, which owns world-cache, light and
reservoir state. Native rendering has one such world per logical view; the
regional batch shares one world across its screen regions. Stored probes use
an 8x8 screen grid and 64 directions; update spacing
8/16/32 changes the budget, with partial tiles rounded up. World hash buckets hold
16 tiles; each tile has 85 cells (64 + 16 + 4 + 1 mip cells). Optional retained
probes, indirect caches, hit lists, and reservoirs have real storage costs.
Disabled resources retain valid tiny bindings where required; inactive shaders
must not access those placeholders.

`Pass` values must match shader defines and descriptor layouts. The current C++
ABI asserts a 128-byte push constant and 544-byte frame uniform. Preserve packing,
integer widths, texture formats, and compile-time pass selection when translating.

`BindingReuse` compares the complete current uniform list once per render: type,
binding, and every full resource RID, including entries unused by a shader variant.
`ViewData` retains per-pass descriptor handles separately for each set-0 history
parity and one common material set. A newly published full shader-version RID
clears all snapshots/handles; changed binding lists clear the affected cache.
Handles are borrowed from `UniformSetCacheRD`: `free_data` discards them without
freeing them, and each reuse must pass RD's `uniform_set_is_valid` check before
binding. Reuse never replaces dispatches, barriers, or explicit graph buffer reads.

The render loop's dependency phases are:

1. Reset/purge caches and optional reservoirs; reproject probes; bin retained
   probes, select updates, patch, compact, and gather update work.
   Once PATCH finishes, reuse its hole and reusable-slot queues for block
   counts and seeds. Compact locally in groups of 64, barrier, scan block
   counts in tile order, then gather and clear the unused tail. Preserve
   per-view counts across the regional batch join. Reordering live seeds
   changes ray IDs and the random sequence.
2. Prepare and trace primary probe rays; allocate/register world-cache hits.
   Optional continuation population allocates/registers secondary hits.
3. Prepare lights and light masks **before** light-grid dispatch; build GridStream
   proposals, shade hit records, and update cache cells. Optional reservoir
   compaction/prefix scans preserve the same contribution ordering.
4. Build direct-cache mips. Optional indirect update/mips and secondary shading
   propagate weighted contributions; compacted hit and parent indices must agree.
5. Resolve probes, store/order retained probes, generate masks, filter/project SH,
   reconstruct near-field/interpolated GI, then temporal and spatial denoise.
   Dispatch both probe filters indirectly from each view's live list. X writes
   scratch only for updated probes. Y reads older neighbors from untouched
   radiance and fresh ones from scratch. Only exactly equal normals permit
   direct reuse of the angular cell and direction. Keep SH mask generation
   on the dense grid.
6. Classify glossy samples; optionally compact and dispatch tracing indirectly.
   Mark/clean fireflies, reconstruct with split X/Y or a-trous, apply temporal
   processing as selected, and produce glossy output.
7. Run requested debug display/statistics passes. Disabled diagnostics must not
   add regular readbacks or scans.

Near-field pass 39 uses signed UV radii in `frame.near_field.xy`, the live
`near_field/sampling_mode` in Z and exposure enable in W. Mode 0 uses the
original larger projection scale on both axes. Mode 1 uses 0.1 times each
projection diagonal independently (20 cm radius, NDC to UV). Mode 2 also
squares the two jittered fractions per side, covering 0â€“5 and 5â€“20 cm,
and reconstructs distinct valid depth texel centers. Preserve the reference
falloff, horizon integral and previous lighting weights. For HybridPiP use the
parent projection, divide by crop extent once and check bounds in parent UV.
A tap beyond the crop can still hit the other region. View 37 shows the
visibility cone weight (white open), before temporal filtering. Switching
does not invalidate the world cache or discard history.

The default mode 3 keeps mode 2's sampling and local light sum. A single slice can tilt
the direction and clip visibility even on an open plane. Evaluate the same
slice without blockers analytically at horizons n Â± Ï€/2. For projected length
L and signed angle n the reference weight is L(cos n + n sin n). The open
moment in slice space is L times (4/3 sin n along the slice, 2/3 cos n toward
the eye). Apply the same world rotation as the measured moment. Add measured
minus open to the shading normal and unit visibility **before** normalization
and clamping. A degenerate projection supplies no evidence of a blocker.
This is a deliberate approximation for AMD's single-slice default. Avoid a
scalar gain or a blanket bypass of blocker response. Keep both normal and
regional variants covered by pass 39 tests. See the [lighting lab](../validation/amd-gi/BOUNCE_LAB.md).

Capsaicin starts screen-probe and glossy rays on the rasterized triangle using
its visibility buffer and barycentrics. Forward+ reconstructs a point from depth,
which can place it just behind the triangle as the camera moves. The GI prepass
stores the current camera-relative plane distance in the previous-position
attachment's W channel, using the interpolated vertex and the same RGB10 geometric
normal the tracing shader reads. XYZ still holds the previous world position.
Geometry-normal alpha marks coverage. Project the primary ray start onto that
plane before applying AMD's normal offset. A regression shows up as moving black
patches in raw diffuse lighting even with valid probes on an unlit wall.

`mark_reflection_fireflies` skips neighbor ranking only when the low/high
thresholds are exactly 0/1: nonnegative integer counts make both upstream rank
tests false. The supported radius bounds keep those counts finite and exact.
Preserve roughness admission, negative-distance marking, raw diagnostic recording,
the mask write, and the following cleanup pass. Custom thresholds (including
nonfinite values) retain the original rank path. When porting, recheck count/weight
semantics against the original ranking path before retaining this shortcut.

Trace/light passes declare geometry and source-material buffer reads. Barriers
between dependent compute dispatches and both storage/indirect usage on work
buffers are part of correctness. Preserve primary/secondary compacted shadow-ray
RNG domains and BRDF/PDF weights; seemingly equivalent reordering can change them.

Resource-layout changes (internal resolution, probe spacing, cache capacity,
retained pool, multibounce/reservoir/all-hit mode, reflection resolution/filter)
recreate affected state. Sampling/filter changes reset appropriate history;
light-order changes also invalidate history. Debug view selection alone does not.
Normal dynamic geometry uses AMD's cache update behavior; there is no blanket
swept-box/history reset to add during a port.

## Sky, receiver inputs, and final shading

Forward+ supplies normals/material data, motion/depth, Environment sky orientation,
ambient/reflected energy, background color, and exposure normalization. Rebuild
these against the later Godot version's actual coordinate and exposure conventions;
copying field names without confirming their meaning is unsafe.

Luminance sky sampling uses separate ordinary box-mean cubemap mips, not the native
GGX-prefiltered radiance mip chain. Keep Vulkan face orientation, zero-mass face/CDF
endpoint handling, and stored world-direction identity. The signed-half2 octahedral
payload preserves identity during resampling; it still has finite quantization.
Uniform, cosine, and luminance sky modes do not change diffuse probe guiding.

Native forward shading applies the authored material response to diffuse and glossy
outputs. Previous opaque outgoing lighting includes direct, emission, and indirect
terms for near-field and reflection-hit feedback even when optional diffuse
`screen_feedback` is off. Capture complete feedback **before** debug display
isolation, or debug view changes will alter the estimator. Native SSR suppression
must wait for ready AMD reflection pipelines. Normal transforms, motion conventions,
and first-person geometry are critical validation surfaces, not cosmetic details.

## Failed preparation and teardown

Read [material preparation, loading and cache reuse](amd-gi-preparation.md) for the worker, revision, fallback, persistent-cache and shutdown contracts. That component is required for a complete port of this version.

## Porting sequence and acceptance

1. Pin the new Godot revision and preserve this AMD revision/license. Map changed
   RD limits, shader layouts, scene APIs, and forward material/exposure contracts.
2. Port shared ray-query/device-address/AS tracking and RD-owned geometry.
   Validate same-frame skinning/BLAS/TLAS behavior before cached GI obscures errors.
3. Port native source-material compilation and dynamic bindings, GI collection,
   MultiMesh records, lights/emitters, and diagnostics. Validate independent material
   changes, deletion/recreation, dynamic light counts, and exclusions.
4. Port the AMD shader library and ABI, then the ordered dispatch/resource history
   logic. Rebuild pipeline preprocessing, preparation recovery, sky conversion,
   native forward composite, and full feedback capture.
5. Compile every pass and run CPU/layout/source proofs, then authorized GPU fixtures.
   Start with static lighting, moving geometry, normals, materials/opacity/emission,
   light changes, sky/exposure, and cache behavior; then MultiMesh, live mode changes,
   view resizing, nonmultiple-of-eight sizes, failure recovery, and shutdown.
6. Compare native/AMD transport under motion and difficult reflective faces, not just
   a stationary average image. Profile CPU collection/preparation/AS and GPU phases
   separately with diagnostic readbacks disabled. Record hardware, build, scene,
   internal resolution, options, frame range, and source revision.

## Combining the 4.8 branches

The regional gate adds minima of 41 storage buffers and 32 textures per stage and per uniform set, plus 34 samplers per stage and 32 per set. A working ordinary view alone cannot establish regional support.

- In Forward+, keep both client overrides on the same renderer. Call both pre-opaque helpers after their depth inputs are available. Preserve GI retirement when shadows stay on and shadow fallback when GI stays on. Preserve `LightStorage` shadow slots and the separate GI feedback light list. Do not change native light-record strides.
- Carry both scene-data flags through the C++ and GLSL definitions and uploads. Bit 9 marks the alpha pass for RT shadows and bit 10 selects triangle material capture. In the separate screen-effects flags, bit 5 marks GI reflections and bit 6 controls enhanced contact fading.
- Merge the Forward+ variant tables, pipeline keys and checks together. When combining restricted contacts with GI, fill prepass slot 1 in the combined variant, adjust clears and enable the matching shader output. Keep the unused slot for unrestricted GI. Preserve VBAO's normal and depth inputs. Recheck the prepass framebuffer formats against the shader outputs for each combination.
- Test a combined build with GI only, shadows only, both and neither. Include transparency, moving casters, native contact shadows, texture streaming and changing material sets.

## Verification

- SCons runs `misc/scripts/check_forward_plus.py` for material sampler bindings, native light packing, flags, GI outputs, feedback varyings and set 1 binding 42. Preserve 37 for native contacts, 38 for streaming, and 39â€“40 for RT shadows.
- Run `python docs/validation/amd-gi/check_shaders.py` with glslang on PATH. It compiles shader variants with a placeholder material switch. Check generated material programs separately with real project content. Run the CPU preparation test in `tests/servers/rendering/test_amd_gi_pipeline_preparation.cpp`.
- The GI prepass uses eight color slots. Slot 0 carries normal/roughness. Slot 1 remains unused until restricted contact casters are integrated. Keep velocity at 2, previous position at 3, geometric normal at 4, primary material at 5, shading normal at 6 and roughness at 7. An opaque color pass separately writes unfogged feedback at 3. Clear the feedback flag for transparent draws.
- Check both feature switches together, then disable each independently. Test first draw, empty views, environment conflicts, sky revisions, supplemental preview cameras and resource reclamation. Verify fallback during compilation and injected failures. Never sample old SSR when the current view omitted native SSR.
- Compare CPU and GPU measurements under matched conditions. Include static reuse, changing poses, MultiMesh and light churn, buffer updates, cold loads, repeated loading and clean shutdown. Offline tests cannot establish visual or timing parity.

## Bounded live tuning

See [the panel integration contract](../../GodotForkDocs/features/amd-gi-tuning.md).
The owner authorized exposing narrow experimental controls on 2026-10-27;
reference defaults remain unchanged. `FrameUniform::tuning` (matching GLSL vec4)
contains cache count, diffuse history scale, distance angular scale, reserved.
Runtime reads occur inside the existing enabled GI render path. Nonfinite values
use defaults; finite values are clamped, and cache count is rounded.

Reference evidence at pinned Capsaicin 914b9159:
- `gi1.h`: `gi1_hash_grid_cache_max_sample_count=16` and
  `gi1_hash_grid_cache_cell_size=32` are already upstream options.
- `gi1.comp` cache accumulation and `hash_grid_cache.hlsl` filtered lookup use
  the SAME max sample count. Our accumulation, lookup, and debug lookup remain linked.
- `gi1.cpp` converts the cache pixel footprint to an angle using FOV and internal
  resolution. Scale that 32-pixel footprint inside tan; do not change the separate
  screen-probe footprint or minimum world-cell size. All cache keys and thin-wall
  bypass consumers use the shared `cache_cell_size` function.
- `gi1.comp::ReprojectGI` blends the history allowance from 4 to as much as 64,
  depending on detected brightness change and screen position. The new scale
  multiplies that allowance before its minimum-one clamp. It does not alter the
  brightness-change detector, spatial rejection, or reflection denoiser.

The limits 12â€“16 and 0.75â€“1 are conservative engineering bounds (at most a quarter
reduction), NOT an AMD-documented optimal range. Lower cache count also permits
fine mip use earlier; lower denoiser allowance can increase spatial filtering while
history is short. Lower angular footprint can cross a quantization boundary and
halve actual cell size locally, despite a small slider movement. It also changes
cache bypass distances. These coupled effects require scene testing.

Response changes are deliberately absent from `configuration_changed`: counts
adapt through normal accumulation, with no blanket reset. Distance scale joins
that comparison and is stored per ViewData. Effective changes use the existing
full history-reset path, invalidating cache, retained probes, screen and reflection
history together; they do not change buffer sizes or force pipeline compilation.
Equal effective settings (including clamped values) do not trigger another reset.
Shader defaults keep the original equations; no probe/ray budget is increased.

## Tuning visualization capture

Modes 32â€“37 are documented in the portable debug guide. Mode 34 writes the existing
binding-64 debug output in INTERPOLATE, before pixels is overwritten by temporal
and spatial filtering. The final DEBUG_VIEW pass leaves that capture intact.
Other modes read completed buffers in DEBUG_VIEW. Existing inter-pass barriers
order these accesses; no added buffer, readback, reset or transport changes.
The debug image remains full-size only while a compute view is selected. A disabled
view binds the existing tiny placeholder, which the capture branch must never index.
Raw/final displays use the same irradiance/PI and debug exposure transfer, excluding
native material/ambient/glossy terms. The history heatmap uses a fixed 64-sample scale.
The cell checker is deliberately a geometric visualization, not a guessed directional
cache lookup. Green compares the current footprint against the default 32-pixel angle.

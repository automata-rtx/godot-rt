# AMD GI material preparation, loading and cache reuse

This is a required part of the current GI integration, not an optional lighting
algorithm. Implement after the [shared RT foundation](shared-raytracing.md) and
[native material/scene adapter](rt-materials.md), alongside [AMD GI](amd-gi.md).
It touches ShaderRD, RenderingDevice and scenario/viewport interfaces; coordinate
those shared-file changes with the port integrator. Game-facing API:
[loading preparation](../../GodotForkDocs/features/amd-gi-loading.md).

## Preparation and teardown contract

`update_material_pipelines` starts preparation after GI scene collection. The
render thread polls the bytecode compilation group. On threaded builds, a
dedicated low-priority thread and up to three child workers create the driver
pipelines from pinned shader RIDs. A shared atomic work cursor schedules the nine
material-heavy passes first. Each worker owns disjoint output slots; publication
waits for all workers. The default is `clamp(logical_processors / 2, 1, 4)`;
`GODOT_AMD_GI_PIPELINE_WORKERS=1..4` is a diagnostic override. Main and regional pipelines
share the driver worker budget. Speculation takes one slot. Forward+ uses native
lighting for cold start. One immutable build continues through ordinary additions,
with only the latest requested layout queued per owner. Cancel on hold, invalid
layout or registry retirement. Project a candidate against this frame before
swapping all passes on the render thread. A useful intermediate may publish
before the newest request finishes. Never block for a queued driver job.

An empty scene invalidates the scene/revision key. While GI stays enabled, one
completed version can be reused across scenes after comparing the entire generated
source, including material case numbering and texture array capacities. An inactive
worker retires without blocking the level transition. Final renderer shutdown
joins it before device teardown. Matching failures retry after 1/2/4/8/16/30
seconds (capped), with warnings limited to the first three. Retry state is keyed by registry
epoch so streaming edits cannot defeat backoff. Speculation has its own backoff. Verbose logs identify registered material IDs, shader paths,
code hashes, descriptor/source revisions, per-pass driver time, and bytecode or
resident cache hits. Bytecode hits alone do not guarantee quick driver compilation.
`RaytracingMaterialSource` uses content-hash shader IDs with collision rejection,
sorted shader definitions, and sampler-type-based descriptor bindings. This makes
an identical material set independent of normal discovery order; a hash collision
can change cache ordering but never aliases shaders. Descriptor capacities remain
part of the source identity. Do not restore discovery-order IDs when porting.

Keep `amd_gi_texture_budget.h` and the RenderingDevice aggregate stage limit
with the material source adapter. In `end_frame` count live images (at least one
per declared type) before reserving 2D slots. Preserve capacity across frames
unless device pressure forces reclamation. Main and regional layouts have
separate limits and high water marks. At 80% 2D use for 30 updates with reserve
enabled, predict the next tier within the remaining descriptor budget. Keep a
warmed tier through shader changes where it still fits. Real overflow is bounded.
Recheck fixed bindings against all variants when changing layouts.

Each AMDGI owner projects current inputs onto its published layout, keyed by
registry epoch and frame. Use current dense buffers directly when compatible.
Otherwise repack whole visible materials into per-owner typed tables and a
separate context/index buffer. Preserve incumbents first, then favor cutouts and
emission within each priority. Roll back every type on a failed admission. Keep
index-buffer device-address dependencies in grouped and individual dispatches.
Never bind a wider table or stale device addresses to an old program.

Shader ID UINT32_MAX bypasses source dereferences. Zero alpha rejects unresolved
cutout hits. Opaque triangles retain occlusion and neutral bounce. The negative
emission marker suppresses feedback and emitter classification while preserving
light indices. Keep the GI prepass, motion vectors, screen and world history
active during compatible draws. A version swap invalidates descriptor reuse.
Keep `rendering` (actual draw) separate from `ready` (full coverage plus draw).

`scenario_set_amd_gi_preparation` stores material RIDs and a compilation hold on
the scenario. Scene collection stages those materials using the same transport
eligibility helper as visible surfaces, before native surface contexts. Screen
effects must never enter the compute material program. The caller owns material
lifetime. The hold cancels superseded jobs without blocking a render frame.
`viewport_get_amd_gi_preparation_status` reads a detached per-render-buffer snapshot;
Forward+ gates readiness on the actual GI render result, independent of diagnostics.
See the [game-facing contract](../../GodotForkDocs/features/amd-gi-loading.md).

Publication requests `RenderingDevice::request_pipeline_cache_checkpoint()`.
Checkpoint requests survive an in-flight save and retry on subsequent frames.
Disk writes use a process-specific temporary file and rename only after flushing.
Keep a completed `.previous` copy because Windows' generic directory rename is
remove-then-move; load the previous copy if interruption left the main file absent.
The worker copies and hashes the Vulkan cache without holding the device mutex.
Only one save may run at a time. Skip size queries during that save and join it
before freeing the cache. Shutdown must release the device mutex while joining
because a failed save takes that mutex to mark the cache for retry. Keep Vulkan's
internally synchronized cache and preserve the device/cache checks on load.
Only fixed-frame image fixture launchers set
`GODOT_AMD_GI_FIXTURE_WAIT_FOR_PIPELINES=1`. Leave it unset for timing and for
tests of loading, material transitions or asynchronous recovery.

Compile with `AMD_GI_PASS` preprocessing that removes unrelated pass functions
**before SPIR-V generation**. Specialization alone previously retained native
material trees in every pass and caused Windows driver freezes. A successful
C++ build is insufficient evidence for replacing this approach.

`GODOT_AMD_GI_FAIL_MATERIAL_PIPELINE=once:last` or `always:last` exercises preparation
failure/recovery in a controlled fixture. Verify no partially ready output replaces
native lighting and that the complete compatible set resumes after recovery.
Forward+ joins compilation workers and releases GI users before the shared geometry cache and device retire.

## Port completion checks

Stage hidden and emission-enabled variants; reorder identical material discovery;
mutate uniforms without changing source; replace a scene during compilation;
inject failure/retry; exit while workers are active. Require uninterrupted GI after startup,
zero temporary surfaces after convergence, and no false readiness on failures.
See the [continuity fixture](../validation/amd-gi/continuity/README.md). Test cold and separate-process cached launches and backup-cache recovery.
Shader bytecode reuse is not proof of a driver pipeline cache hit. See [test coverage](amd-gi.md#verification).
Do not import one project's loading overlay,
pause policy or eight-frame settle count as an engine requirement.

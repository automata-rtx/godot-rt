# Preparing AMD GI during loading

The first encounter with a material shader combination can require seconds of
driver compilation. AMD GI builds these programs in the background, using up to
four low-priority driver workers shared across views. Native lighting covers
initial startup. During play, compatible GI keeps updating while replacements build.

A game can hide this transition behind its loading screen:

1. Add the level to its world and immediately call
   `RenderingServer.scenario_set_amd_gi_preparation(world.scenario, [], true)`.
   The hold prevents compiling each intermediate material set during setup.
2. Finish asset loading, actors, equipment, and restoration. Collect the materials
   that the level can use, including invisible meshes and expected material
   variants such as a weapon's emission-enabled state. Keep those Material
   resources alive. Staging does not create geometry or illuminate anything.
3. Submit their RIDs with `hold=false`. Keep rendering the level and its camera
   beneath an opaque CanvasLayer. Pause gameplay separately once setup is ready;
   pausing too early can prevent asynchronous scene setup from finishing.
4. Poll `RenderingServer.viewport_get_amd_gi_preparation_status(viewport_rid)`.
   Require `ready=true` on fresh `rendered_frame` values before uncovering it.
   A few additional GI frames allow initial lighting history to settle.
5. Handle cancellation, a timeout, an empty snapshot, and `disabled`/`unavailable`.
   On `capacity_limited`, accept degraded lighting or reduce simultaneous use.
   Always release the hold. Clear staged materials on unloading; all viewports
   sharing that scenario share the preparation request.

`completed_passes`/`total_passes` indicate driver-pipeline progress after shader
bytecode is available. Show an indeterminate indicator before that.
`material_errors` counts omitted/invalid staged materials; GI-ineligible fog,
screen-reading effects, and other unsupported materials are not made traceable by
preparation. Check `rendering` for actual GI and `ready` for full material coverage.
During `compiling`, `waiting_for_textures` or `failed`, `fallback_count` counts
temporary surface contexts. Opaque substitutes bounce neutral gray, unresolved
cutouts let GI rays through, and unresolved emitters contribute no new emission.
Direct raster materials remain intact. Failures retry with bounded delays.

Shader IDs and texture bindings are stable across discovery order for an identical
material set (hash collisions are resolved safely). Godot's shader cache and
Vulkan pipeline cache are reused across launches. Successful GI preparation
requests an asynchronous disk checkpoint, even below the usual save-size
threshold; replacement preserves the previous file if writing is interrupted.
Keep the project shader-cache and pipeline-cache settings enabled. A different
shader set, texture-array capacity, engine shader source, GPU, or driver can still
require preparation. `bytecode_or_resident_cache_hit` is not a driver-cache-hit
guarantee. Caches cannot generally be shipped from one GPU to another.

`rendering/global_illumination/amd_gi/material_texture_reserve` (Advanced, default
64) sets a target for **total** 2D texture slots. Set it before loading. Reuse
material shaders and check `material_textures_2d` against
`material_texture_capacity_2d` in preparation status during representative play.
Increase the reserve only if needed. Requests round up to a power of two within
device limits. Empty slots reuse a fallback texture but add descriptor work.
With a nonzero reserve, sustained pressure can prewarm a larger table.
Compare live use to `active_texture_capacity_2d` for the drawing program.
Zero selects demand-based growth. A hardware limit can leave temporary shading
in place until demand falls. Pre-stage critical emitters and cutouts.

This prepares GI material programs. First-use raster compilation, loading a mesh
and uploading its textures can still hitch independently.

For engine changes see `docs/internals/amd-gi-preparation.md`, `tests/servers/rendering/test_amd_gi_pipeline_preparation.cpp`, and the RenderingServer class reference in the fork repository.

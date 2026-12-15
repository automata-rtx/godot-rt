# HybridPiP integration and porting contract

The 4.8 port builds on the [Streamline branch](dlss.md). The standalone renderer uses upstream Forward+ lighting. The separate `integration/4.8` branch supplies the optional lighting types described below. Keep the ordinary rendering path available. Legacy preparation uses one region while inactive. Resident preparation returns to the player's ordinary renderer while inactive.

## Combining with the lighting branch

- Preserve the single render list build and camera submission. In 4.8, split moving geometry into another list only when both active regions use temporal upscaling. Mixed paths use ordinary opaque velocity writes where needed. When the integrated GI depth pass writes velocity, keep its existing suppression of the separate motion pass.
- Merge the lighting branch's depth modes and caster mask selection into `_prepare_scene_depth`. Keep the region flags when filling the scene uniform buffer. Use the lighting branch's material and alpha pass fields in both parent and child data. Each child owns its regional depth and normals. Feed VBAO from the existing SSAO dispatch per region. Sample AO with local screen UVs, and use parent coordinates for cluster lookup.
- Keep shadow maps, light selection, cluster construction, decal setup, acceleration structures and material preparation once per logical camera. In the combined renderer, collect contact lights on the parent before updating light buffers. Use the combined light-buffer signature with its RT shadow availability argument. Evaluate the contact and raytraced masks per child. Keep the ordinary RT dispatches in the uniform path, outside the shared light preparation helper.
- The scheduler compiles its combined adapters against the lighting headers' `RB_SCOPE_AMD_GI_BATCH`, `RB_SCOPE_RT_SHADOWS` and `RB_TEX_SSCS_CASTER` definitions. Avoid supplying these definitions by hand. Route viewport GI preparation and diagnostics through `last_drawn_buffers()`. Keep the ray material compiler's independent shader builtin mappings.
- Check both DLSS child dimensions with the installed runtime when input or reconstruction sizes change. Keep the requested target fixed for pixel-aligned composition. Compute a shifted crop's vertical angle from its upper and lower slopes. Regional FSR2 takes radians and the Streamline camera interface takes degrees, converted at the SDK boundary.

## Native-density lens visibility

`HybridPiPMask` uploads a single non-indexed vertex buffer on geometry revision changes. Its fourth component marks glass (1) or housing (0.25), leaving zero for empty space. One double-sided draw uses reverse-Z D32 depth and an R8 visibility target. Draw housing last to win equal-depth ties. Keep these attachments independent of the scene depth and GI. Neither the lens nor the housing goes through a second lighting pass.

Project the lens bounds with the unjittered parent camera. Round the target capacity up in blocks of 64 pixels and retain it through ordinary ADS transitions. Use `HybridPiPRegion::crop_projection` before applying Vulkan Y and depth correction. The target moves on whole output pixels. Scissor to the available source footprint. Outside the mask use zero coverage. Composition and blur read binding 7 and 4 respectively. FG reads binding 7 using the exact destination pixel selected by its guide grid. An empty mask rectangle selects the old polygon path. Geometry changes reset interpolation history.

## Streamline frame generation

The ordinary viewport owns the FG handle and defines the guide dimensions through ADS. Each region still uses its own SR handle and jitter. The uniform warm-up draw prepares persistent R32F depth and RG16F velocity textures. Release them with the scope compositor. Submit one scene color copy after tone mapping, then use the existing HUD coverage and final presentation path.

`MODE_FRAME_GENERATION` selects the region in output coordinates using the same aperture and integer translation as color. Read reverse-Z depth and motion together from the nearest jittered raster texel using each child's valid extent. Motion is previous UV minus current UV. Map it back into output UV using the crop extent for ordinary inner samples or the reconstructed extent for magnified samples. Add the previous display origin minus the current origin in pixels before normalizing. A moving crop is already included in child projection history. Applying another camera correction would double count it.

For a lens-only mesh with HUD masking, reserve 80 output pixels per side in the visibility target instead of 8. This changes mask capacity only. Composition and blur accept only the glass class. Keep the eye-box attenuation and integer source translation on the visible path.

On a direct SDR RGBA8 target with HUD capture, tone-map the already reconstructed lens separately without screen glow. Cache this texture on the regional parent and invalidate its context on size changes. Resolve guides after tone mapping so a missing continuation falls back to the ordinary guide path. In the HUD alpha pass, mark housing as covered and write hidden color into the private HUD-less copy underneath it. The color and guide shaders must share `hybrid_pip_housing_inc.glsl`. Both use the same 16-output-pixel inset and translated source bounds, even at different grid resolutions. Keep the outer silhouette on background guides. Never submit extended guides if HUD composition fails.

Reset FG history across overlay changes, projection switches and discontinuities. A held image or failed guide pass skips interpolation. The SDK receives one parent camera, so high zoom, eye-box darkening and disocclusions along the aperture remain visual validation targets.

## Resident ADS lifecycle

Preserve both preparation entry points. `RendererViewport` owns the ordinary render buffers and an optional `scope_buffers` reference per viewport. Resident preparation records configuration and advances its generation. The first eligible active draw creates the scope parent at viewport output size, with zero parent jitter and target VRS suppressed. `_draw_3d` selects one parent for the logical camera. Keep the ordinary parent and its scaling configuration intact. Reconfiguration can invalidate the scope parent. Disabling drops the optional reference. Prepared child batches share their regional world; hip-fire retains its own buffer state.

On a parent switch, invalidate the previous camera frame and preserve the reset through the ordinary Forward+ pass. Child histories require a consecutive rendered frame. Keep distinct Streamline reconstruction handles. Route GI preparation/diagnostics to the drawn buffers and report `viewport_size` even before the scope parent exists. The engine does not know which weapon is equipped. See the [project integration contract](../../GodotForkDocs/features/hybrid-pip.md) for allocation gates and coverage.

Each resident activation holds its own `HybridPiPAttempt` receipt. Both regional DLSS driver callbacks hold references to that receipt only. Atomic success bits confirm the requested regions and failure bits stay set for the attempt. The viewport selects its ordinary buffers on the next draw after a rejection or warm-up timeout. Only the render thread mutates the timer and decline reason. Keep receipts independent across reconfiguration and teardown so an old callback cannot affect a replacement sight. No callback waits for GPU completion.

## Ownership and schedule

`AMDGI::WorldData` owns persistent world-cache/reservoir/light/environment state;
`ViewData` owns screen/probe/reflection history and a strong world reference.
Parent render buffers own `BatchData`, shared ray/hit/work/origin buffers and a
single logical GI frame. `RenderForwardClustered::HybridPiPData` retains two
child render-buffer sets, their scene-data objects and composition outputs.
It clears borrowed scene pointers after synchronous rendering. Preserve teardown
order; a child must not free another child's world state.

Forward+ extracts ordinary scene stages, then coordinates two regional depth
passes, shared pre-opaque preparation, one GI batch, two regional color passes,
regional TAA when selected, HDR composition/blur and one parent display pass.
Scene collection, source material preparation, BLAS and the existing distinct
GI/shadow TLAS remain shared. Do not call the complete native GI render twice
with a shared cache. Screen probe grids remain regional even though their stored
positions are world-space.

The GI shader's shared-world access qualifier distinguishes read-only regional
screen work from producers. Writer bodies retain prototypes but are compiled
only in producer variants; a newly reachable writer in a read-only pass must
fail compilation. Reflection tracing is an explicit exception for cache-key
lifetime refresh: keys remain writable while cached radiance is read-only.
Keep these declarations synchronized with actual writes and preserve real RD
dependencies. The source-only optimization retained dispatch order and barriers.

The batch shader family compacts live regional probes into contiguous primary
work ranges. The secondary range starts at fixed prepared capacity C, not the
live primary count. Reservoir storage uses this stable capacity ABI. A shared
primary-origin buffer preserves each selected probe's origin. Global cache
maintenance, combined hit registration/update, light-grid work and reservoir
phase advance occur once. Regional probe/reflection/filter stages retain their
own current and previous surfaces. Preserve all-hit and non-all-hit dispatch
bounds and validators when changing this schedule.

One shared source-buffer read group is borrowed by both synchronous region
contexts; its lifetime cannot outlive their stack owner. Descriptor preparation
warms both screen/world parity combinations. The batch family has its own
capability checks (41 storage buffers, 32 sampled textures and 34 samplers per
shader stage, with corresponding per-set checks); native limits
are unchanged. Preparation rollback retains geometry resources but invalidates
failed GI state. Partial dispatch failure never reruns GI as a fallback in the
same frame. The next frame recovers uniformly. Disabling or unsupported fallback
releases batch state and invalidates incompatible native histories.

## Coordinates and histories

The optional per-viewport optic pose decouples the source axis from the projected aperture center. Compute one integer texture translation from the two axes, crop origin and reconstruction ratio. Use its translated footprint for both coverage validation and composition. The aperture uniform begins with a four-float eye-box entry shared by the composition and blur layouts, followed by rim vertices, an integer mask rectangle and the prepared blur kernel. Update the prefix through the rectangle during play. Lens-only composition attenuates reconstructed RGB inside the glass, retaining scene depth and alpha. Ordinary region updates clear the pose.

`hybrid_pip_layout.h` defines bounded integer crop placement, capacity and parent
UV mapping. `RenderSceneDataRD::configure_region_from` copies value state, crops
current/previous projections and transforms jitter without copying UBO ownership.
Keep CPU and `scene_data_inc.glsl` layouts synchronized. Reverse-Z and the existing
surface-plane correction remain unchanged.

Internal depth/GI/AO texture UVs are regional. Cluster lookup and public spatial
`SCREEN_UV`, `FRAGCOORD`, and `VIEWPORT_SIZE` refer to the logical parent view.
The raster compiler uses its coordinate helpers; the ray material compiler must
override inherited raster renames and use its own parent-coordinate provider.
Godot shader builtins still belong in `fragment()`; pass values into user helper
functions rather than assuming they are in global shader-language scope.

World cache/reservoir hashes use the logical parent camera footprint. Regional
probe footprints use sampling density. Current/previous lighting feedback maps
parent UV into the matching region, preferring valid native coverage and falling
back to background coverage. Near-field taps can consult the other region.
Parent-view coordinate mapping and regional history validity are separate
concepts. GI reads unblurred lighting feedback, never presentation blur.

RT shadows prepare analytic-light slots/sample phase once and render both regions
with that token. Invalid regional history uses current-frame visibility and fresh
metadata; it does not change the configured ray sample count. TAA has an explicit
reset path and a logical-density variance reference;
its copies use actual internal extents. The rectangular AA experiment can filter the inner region with FXAA/SMAA and optionally apply outer FXAA before blur. The magnified double-DLSS path resolves each child before composition.
Temporal child reconstruction uses separate render buffers, history and jitter sequences per region. DLSS also needs distinct Streamline viewport handles, motion-vector updates while the parent runs without temporal AA, and separate color and depth extents during composition. For arbitrary ratios the lens-only raster extent rounds the product of target size and requested input fraction to the nearest pixel. The lens-only composition maps reconstructed texels to output pixels by an integer translation about the optical axis. Validate the visible aperture against that translated reconstructed footprint; the source rectangle may be smaller than the glass. See [the runtime controls](../../GodotForkDocs/features/hybrid-pip.md).

In rectangular composition mode the native crop covers the outward-rounded protected scope, with pixel-aligned
placement and zero required padding. Existing screen-space passes operate on the
child texture extent. Regional near-field and shared-world feedback still have
access to both views. A larger prepared capacity creates optional overlap for
depth-aware blending. Composition uses native color throughout the protected
rectangle and reconstructs the background outside. The current-depth aperture
blur uses a prepared color mip pyramid and 16 weighted disk samples, with
fourfold angular symmetry and four-point radial quadrature. Small radii use mip
zero; larger radii select continuous LOD with variance compensation. Aperture
pixels retain the sharp base image. The near/far curve remains 2/10.72 pixels
at 720p over 0.12/25 meters. The aperture UBO is 528 bytes (one 16-byte eye-box entry, 16 vertices and 16
samples, each 16 bytes). Shader and C++ layouts must stay paired.

Composition writes pyramid mip zero; each downsample reads one prepared mip
view and writes the next, in separate compute lists. The blur reads the chain
and writes the borrowed parent HDR target directly. That target is never freed
by the compositor. Preparation warms all levels; ADS does not allocate them.
Keep/Canvas/CameraFeed backgrounds are rejected before warming, which can write
the parent's color before its uniform preparation frame overwrites it. Use the [validation fixtures](../validation/hybrid_pip/README.md) to check behavior on the target hardware.

## Source map and acceptance

- `renderer_viewport_hybrid_pip.cpp` owns configuration, motion-vector demand,
  resident buffer selection and status. Reprepare increments a generation.
  Ordinary ADS toggles retain allocations. Keep the single camera submission
  in `renderer_viewport.cpp` with the 4.8 camera signature. It must
  use the selected buffers, their internal size and the corresponding jitter.
- `forward_clustered/render_hybrid_pip.cpp` owns compatibility gates, child
  resources, warm-up, regional scheduling, composition and recovery. Its route
  returns ordinary rendering, ordinary rendering with a history reset, or
  already presented. A late failure after advancing GI counts as presented.
- `forward_clustered/render_forward_clustered.*` owns shared depth, lighting,
  color and presentation stages. Keep the ordinary and regional schedules on
  the same GI environment inputs. Review each new 4.8 pre-opaque operation
  for whether it runs once per camera or once per region. Account for the
  stable depth-prepass decisions and texture streaming feedback in both paths.
- `environment/amd_gi.*`, `shaders/effects/amd_gi*_inc.glsl`: world/screen split,
  batch dispatch ABI, feedback and footprint adapters.
- `storage_rd/render_scene_data_rd.*`, `scene_data_inc.glsl`, Forward+ shaders
  and `rt_material_source*`: projection and public/internal coordinate contract.
- `effects/rt_shadows.*`, `effects/taa.*`: shared light token and history reset.
- `effects/hybrid_pip.*`, its compute shader: prepared composition/blur resources.

Porting gates: feature-off control; enabled uniform; no-AA regional images;
moving crop/camera, TAA and fallback histories; all-hit/non-all-hit and multibounce
queue bounds; material/emitter/light mutation; deformation/MultiMesh; odd resize;
independent viewport lifetimes; preparation failure and live-resource shutdown.
Run layout tests, offline shader compilation, editor/template development builds
and actual GPU fixtures. Check total viewport GPU time, CPU span, memory and ADS
transition distributions. Texture preallocation alone does not establish absence
of driver first-use work. Test evidence belongs in the validation report, not in
an unconditional claim of compatibility or performance.

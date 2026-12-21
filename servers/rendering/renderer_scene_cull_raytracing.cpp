/**************************************************************************/
/*  renderer_scene_cull_raytracing.cpp                                    */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "renderer_scene_cull.h"

#include "core/os/os.h"
#include "servers/rendering/rendering_server_default.h"

// What the raytraced shadow path costs the CPU, averaged so that one slow frame
// does not read as the steady state and one fast one does not hide it.
//
// The two halves answer different questions. Gathering scales with how much of
// the world is within reach of a light, and is the half that grows with world
// size; building scales with how many surfaces reach the structure and whether
// any of them moved, and is the half that grows with instance count. Reporting
// them apart is what makes it possible to tell which one a slow scene is paying
// for. Peaks alongside the averages because a build spike lands on one frame and
// is felt as a hitch rather than as a lower average.
static void _rt_report_cpu_cost(uint64_t p_gather_usec, uint64_t p_build_usec) {
	constexpr uint32_t REPORT_EVERY = 120;
	static uint32_t frames = 0;
	static uint64_t gather_total = 0, build_total = 0, gather_peak = 0, build_peak = 0;

	frames++;
	gather_total += p_gather_usec;
	build_total += p_build_usec;
	gather_peak = MAX(gather_peak, p_gather_usec);
	build_peak = MAX(build_peak, p_build_usec);

	if (frames < REPORT_EVERY) {
		return;
	}
	print_line(vformat("RT_DEBUG cpu over %d frames: gather avg %.3f ms peak %.3f | build avg %.3f ms peak %.3f | total avg %.3f ms",
			(int)frames,
			double(gather_total) / double(frames) / 1000.0, double(gather_peak) / 1000.0,
			double(build_total) / double(frames) / 1000.0, double(build_peak) / 1000.0,
			double(gather_total + build_total) / double(frames) / 1000.0));
	frames = 0;
	gather_total = build_total = gather_peak = build_peak = 0;
}

bool RendererSceneCull::InstanceGeometryData::RTMultiMeshExpansion::prepare(RID p_multimesh, RID p_mesh, uint64_t p_revision, const Transform3D &p_transform, const AABB &p_bounds, uint32_t p_count) {
	if (multimesh == p_multimesh && mesh == p_mesh && revision == p_revision && parent_transform == p_transform && mesh_bounds == p_bounds && elements.size() == p_count) {
		return true;
	}
	elements.resize(p_count);
	// Global monotonic identity also distinguishes destroyed/recreated parent
	// expansion caches, and stays unchanged across repeated same-frame passes.
	static SafeNumeric<uint64_t> next_generation;
	generation = next_generation.increment();
	for (uint32_t element = 0; element < p_count; element++) {
		elements[element].transform = p_transform * RSG::mesh_storage->multimesh_instance_get_transform(p_multimesh, element);
		elements[element].bounds = elements[element].transform.xform(p_bounds);
	}
	multimesh = p_multimesh;
	mesh = p_mesh;
	revision = p_revision;
	parent_transform = p_transform;
	mesh_bounds = p_bounds;
	return false;
}

static _FORCE_INLINE_ bool _casts_into_acceleration_structure(const RendererSceneCull::Instance *p_instance) {
	if (p_instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_OFF) {
		return false;
	}
	if (p_instance->base_type != RSE::INSTANCE_MESH && p_instance->base_type != RSE::INSTANCE_MULTIMESH) {
		return false;
	}
	// The same test the shadow map path makes, so that glass, a material whose
	// shader discards its depth, and anything else Godot already considers a non
	// caster does not start casting a solid shadow just because the light became
	// raytraced.
	const RendererSceneCull::InstanceGeometryData *geom = static_cast<const RendererSceneCull::InstanceGeometryData *>(p_instance->base_data);
	return geom != nullptr && geom->can_cast_shadows;
}

void RendererSceneCull::_collect_raytracing_scene(Scenario *scenario, const RendererSceneRender::CameraData *p_camera_data, const Ref<RenderSceneBuffers> &p_render_buffers, uint32_t p_visible_layers, const RendererSceneRender::RaytracingView &p_view) {
	RENDER_TIMESTAMP("Update RT Acceleration Structures");
	const Vector3 &camera_position = p_camera_data->main_transform.origin;

	static const bool rt_debug = !OS::get_singleton()->get_environment("GODOT_RT_DEBUG").is_empty();
	static const bool rt_profile = OS::get_singleton()->get_environment("GODOT_RT_CPU_PROFILE") == "1";
	static const bool disable_shadow_reuse = OS::get_singleton()->get_environment("GODOT_RT_DISABLE_SHADOW_REUSE") == "1";
	static const bool validate_shadow_reuse = OS::get_singleton()->get_environment("GODOT_RT_VALIDATE_SHADOW_REUSE") == "1";
	const bool rt_time = rt_debug || rt_profile;
	const uint64_t rt_started = rt_time ? OS::get_singleton()->get_ticks_usec() : 0;
	uint64_t rt_multimesh_usec = 0;
	uint32_t rt_multimesh_reused = 0, rt_multimesh_prepared = 0;

	// A multimesh contributes one entry per element, so a single GridMap
	// octant can be worth hundreds. Bounded so that a pathological scene
	// degrades instead of stalling.
	constexpr uint32_t MAX_RT_CASTERS = 65536;

	rt_instance_scratch.clear();
	rt_caster_scratch.clear();
	rt_light_bounds_scratch.clear();
	rt_caster_pass_counter++;

	uint32_t dbg_visited = 0, dbg_skinned = 0, dbg_multimesh = 0, dbg_noncaster = 0;

	for (uint32_t i = 0; p_view.shadows && i < (uint32_t)scene_cull_result.lights.size(); i++) {
		Instance *light_instance = scene_cull_result.lights[i];
		const RSE::LightType type = RSG::light_storage->light_get_type(light_instance->base);
		if ((type == RSE::LIGHT_OMNI || type == RSE::LIGHT_SPOT) && RSG::light_storage->light_has_shadow(light_instance->base)) {
			rt_light_bounds_scratch.push_back(light_instance->transformed_aabb);
		}
	}

	// A directional light has no range, so nothing bounds its casters the way
	// a lamp's own sphere does. What has to be in the structure is whatever
	// can throw a shadow onto the part of the world the camera can see: the
	// visible frustum, cut off at the light's shadow distance, swept back
	// towards the light. How far back is a setting, because how far a ridge
	// or a building should reach is a look decision and a cost decision at
	// once, not a constant.
	rt_directional_bounds_scratch.clear();
	const RendererSceneRender::RaytracedScatterMode rt_scatter_mode = p_view.scatter_mode;
	const real_t rt_scatter_distance = p_view.scatter_distance;
	const bool rt_directional = p_view.shadows && p_view.directional;
	for (Instance *directional : scenario->directional_lights) {
		if (!rt_directional) {
			break;
		}
		if (!directional->visible || !(directional->layer_mask & p_visible_layers)) {
			continue;
		}
		InstanceLightData *light = static_cast<InstanceLightData *>(directional->base_data);
		if (light == nullptr || !RSG::light_storage->light_has_shadow(directional->base)) {
			continue;
		}

		// The same derivation _light_instance_setup_directional_shadow() makes, so
		// the casters end exactly where the cascades do. A shadow max distance of
		// zero means "as far as the camera sees", and an orthogonal camera ignores
		// the setting entirely.
		const real_t shadow_max = RSG::light_storage->light_get_param(directional->base, RSE::LIGHT_PARAM_SHADOW_MAX_DISTANCE);
		real_t far_distance = p_camera_data->main_projection.get_z_far();
		if (shadow_max > 0 && !p_camera_data->is_orthogonal) {
			far_distance = MIN(shadow_max, far_distance);
		}
		far_distance = MAX(far_distance, (real_t)p_camera_data->main_projection.get_z_near() + (real_t)0.001);

		const Transform3D &cam = p_camera_data->main_transform;
		const real_t near_distance = p_camera_data->main_projection.get_z_near();
		const Vector2 near_extents = p_camera_data->main_projection.get_viewport_half_extents();
		// An orthogonal camera's frustum does not widen with distance; a
		// perspective one grows in proportion to it.
		const Vector2 far_extents = p_camera_data->is_orthogonal
				? near_extents
				: near_extents * (far_distance / MAX(near_distance, (real_t)0.001));

		AABB volume;
		bool first = true;
		for (int corner = 0; corner < 8; corner++) {
			const bool use_far = (corner & 4) != 0;
			const Vector2 extents = use_far ? far_extents : near_extents;
			const real_t depth = use_far ? far_distance : near_distance;
			const Vector3 view_corner(
					((corner & 1) ? extents.x : -extents.x),
					((corner & 2) ? extents.y : -extents.y),
					-depth);
			const Vector3 world_corner = cam.xform(view_corner);
			if (first) {
				volume.position = world_corner;
				first = false;
			} else {
				volume.expand_to(world_corner);
			}
		}

		// Sweep the whole thing towards the light. Anything inside the swept
		// volume can put itself between the light and something visible.
		const Vector3 towards_light = directional->transform.basis.xform(Vector3(0, 0, 1)).normalized();
		const real_t sweep = far_distance * p_view.caster_scale;
		AABB swept = volume;
		swept.position += towards_light * sweep;
		volume.merge_with(swept);

		rt_directional_bounds_scratch.push_back(volume);
	}

	struct CullRTCasters {
		LocalVector<Instance *> *result;
		uint64_t pass;
		uint32_t *visited;
		uint32_t *rejected;

		_FORCE_INLINE_ bool operator()(void *p_data) {
			Instance *instance = (Instance *)p_data;
			(*visited)++;

			// Queried once per light, and lights overlap.
			if (instance->rt_caster_pass == pass) {
				return false;
			}
			instance->rt_caster_pass = pass;

			if (!instance->visible || instance->base.is_null()) {
				return false;
			}
			if (!_casts_into_acceleration_structure(instance)) {
				// Counts every non-caster reason rather than only a failed
				// can_cast_shadows, which is what the name said all along.
				(*rejected)++;
				return false;
			}

			result->push_back(instance);
			return false;
		}
	};

	// A light whose bounds already sit inside a volume that is about to be
	// queried anyway contributes nothing but a second descent through the same
	// part of the index: every instance it would reach is reached by the
	// enclosing volume, and the pass counter throws the duplicate away at the
	// leaf. Not querying it changes which casters are gathered not at all.
	//
	// It is worth the test because this is the common case and not a corner
	// one. A raytraced sun's volume is the camera frustum swept towards the
	// light, and in an interior, a street or a town square that swallows every
	// lamp in the scene; those lamps' queries then account for most of the
	// index visits and find nothing the sun had not already found.
	//
	// The enclosed volumes are moved to the back rather than dropped, because
	// the per-element multimesh test below asks a DIFFERENT question of this
	// same list: whether one element of a multimesh is reached, and it only
	// consults the directional volumes when scatter_casters allows it to. A
	// list with the enclosed lamps missing would lose elements those lamps
	// were the only reason to include.
	uint32_t rt_light_query_count = rt_light_bounds_scratch.size();
	if (!rt_directional_bounds_scratch.is_empty()) {
		uint32_t front = 0;
		for (uint32_t i = 0; i < rt_light_bounds_scratch.size(); i++) {
			bool enclosed = false;
			for (const AABB &directional_bounds : rt_directional_bounds_scratch) {
				if (directional_bounds.encloses(rt_light_bounds_scratch[i])) {
					enclosed = true;
					break;
				}
			}
			if (!enclosed) {
				SWAP(rt_light_bounds_scratch[front], rt_light_bounds_scratch[i]);
				front++;
			}
		}
		rt_light_query_count = front;
	}

	CullRTCasters cull_casters;
	cull_casters.result = &rt_caster_scratch;
	cull_casters.pass = rt_caster_pass_counter;
	cull_casters.visited = &dbg_visited;
	cull_casters.rejected = &dbg_noncaster;

	for (uint32_t i = 0; i < rt_light_query_count; i++) {
		scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(rt_light_bounds_scratch[i], cull_casters);
	}
	for (const AABB &light_bounds : rt_directional_bounds_scratch) {
		scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(light_bounds, cull_casters);
	}

	for (Instance *instance : rt_caster_scratch) {
		if (rt_instance_scratch.size() >= MAX_RT_CASTERS) {
			WARN_PRINT_ONCE(vformat("Raytraced shadows: more than %d shadow casters are within range of a light; the rest will not cast.", MAX_RT_CASTERS));
			break;
		}

		InstanceGeometryData *caster_geom = static_cast<InstanceGeometryData *>(instance->base_data);

		if (instance->base_type == RSE::INSTANCE_MESH) {
			RendererSceneRender::RaytracingInstance rt_instance;
			rt_instance.mesh = instance->base;
			rt_instance.mesh_instance = instance->mesh_instance;
			rt_instance.transform = instance->transform;
			rt_instance.layer_mask = instance->layer_mask;
			rt_instance.surface_mask = caster_geom->shadow_caster_surface_mask;
			rt_instance_scratch.push_back(rt_instance);

			if (rt_instance.mesh_instance.is_valid()) {
				// The skeleton pass only runs for instances that survived frustum
				// culling, so a character behind the camera would otherwise be
				// frozen at whatever pose it held when it was last on screen, and
				// cast that stale shadow. Casters are deliberately not frustum
				// culled here, so each one is marked for skinning explicitly.
				RSG::mesh_storage->mesh_instance_check_for_update(rt_instance.mesh_instance);
				dbg_skinned++;
			}
			continue;
		}

		// A multimesh is one instance in the scene but many in the structure.
		// Every element shares the mesh, so they also share its acceleration
		// structure and only differ by transform; that is exactly what the top
		// level structure is for, and it is how a GridMap or a field of
		// scattered props casts shadows at all.
		const RID multimesh = instance->base;
		const RID mesh = RSG::mesh_storage->multimesh_get_mesh(multimesh);
		if (mesh.is_null() || !RSG::mesh_storage->multimesh_uses_3d_transforms(multimesh)) {
			continue;
		}

		const int total = RSG::mesh_storage->multimesh_get_instance_count(multimesh);
		const int visible = RSG::mesh_storage->multimesh_get_visible_instances(multimesh);
		const int count = visible >= 0 ? MIN(visible, total) : total;
		if (count <= 0) {
			continue;
		}

		const AABB mesh_aabb = RSG::mesh_storage->mesh_get_aabb(mesh, RID());
		dbg_multimesh++;
		const uint64_t mm_started = rt_profile ? OS::get_singleton()->get_ticks_usec() : 0;
		// Do not eagerly allocate a huge expansion for a shadow-only field
		// whose original gather stops as soon as the caster ceiling is met.
		const uint64_t element_revision = !disable_shadow_reuse && count <= int(MAX_RT_CASTERS) ? RSG::mesh_storage->multimesh_get_buffer_revision(multimesh) : 0;
		InstanceGeometryData::RTMultiMeshExpansion *expansion = nullptr;
		bool expansion_reused = false;
		if (element_revision != 0) {
			expansion = caster_geom->get_rt_multimesh_expansion();
			expansion_reused = expansion->prepare(multimesh, mesh, element_revision, instance->transform, mesh_aabb, count);
			if (expansion_reused) {
				rt_multimesh_reused += count;
			} else {
				rt_multimesh_prepared += count;
			}
		} else {
			rt_multimesh_prepared += count;
		}

		for (int element = 0; element < count; element++) {
			if (rt_instance_scratch.size() >= MAX_RT_CASTERS) {
				break;
			}

			const Transform3D element_transform = expansion ? expansion->elements[element].transform : instance->transform * RSG::mesh_storage->multimesh_instance_get_transform(multimesh, element);

			// The instance's own bounds cover the whole multimesh, so an element
			// of it can still be far outside every light. Culling per element
			// keeps a large GridMap octant from filling the structure.
			bool reached = false;
			const AABB element_bounds = expansion ? expansion->elements[element].bounds : element_transform.xform(mesh_aabb);
			if (validate_shadow_reuse && expansion) {
				const Transform3D reference = instance->transform * RSG::mesh_storage->multimesh_instance_get_transform(multimesh, element);
				ERR_FAIL_COND_MSG(element_transform != reference || element_bounds != reference.xform(mesh_aabb), "RT shadow MultiMesh expansion differs from full reconstruction.");
				static bool reported = false;
				if (!reported && expansion_reused) {
					print_line("RT shadow MultiMesh oracle: checked=true");
					reported = true;
				}
			}
			for (const AABB &light_bounds : rt_light_bounds_scratch) {
				if (light_bounds.intersects(element_bounds)) {
					reached = true;
					break;
				}
			}

			// A scattered field under a directional light is the one case
			// that can flood the structure: the light reaches the whole
			// level, and every blade of grass is its own entry. How far
			// scatter casts for such a light is therefore a setting, not a
			// constant, so it can be scaled with the rest of the graphics
			// options.
			if (!reached && rt_scatter_mode != RendererSceneRender::RAYTRACED_SCATTER_DISABLED &&
					!rt_directional_bounds_scratch.is_empty()) {
				const bool near_enough =
						rt_scatter_mode == RendererSceneRender::RAYTRACED_SCATTER_FULL_DISTANCE ||
						element_bounds.get_center().distance_to(camera_position) <= rt_scatter_distance;
				if (near_enough) {
					for (const AABB &light_bounds : rt_directional_bounds_scratch) {
						if (light_bounds.intersects(element_bounds)) {
							reached = true;
							break;
						}
					}
				}
			}

			if (!reached) {
				continue;
			}

			RendererSceneRender::RaytracingInstance rt_instance;
			rt_instance.mesh = mesh;
			rt_instance.transform = element_transform;
			rt_instance.layer_mask = instance->layer_mask;
			rt_instance.surface_mask = caster_geom->shadow_caster_surface_mask;
			rt_instance_scratch.push_back(rt_instance);
		}
		if (rt_profile) {
			rt_multimesh_usec += OS::get_singleton()->get_ticks_usec() - mm_started;
		}
	}

	if (dbg_skinned > 0) {
		// Flush before the structures are built, so they are built from this
		// frame's skinned vertices rather than last frame's.
		RSG::mesh_storage->update_mesh_instances();
	}

	if (rt_debug) {
		static String last;
		String cur = vformat("RT_DEBUG cull: scenario_instances=%d rt_lights=%d visited=%d non_casters=%d casters=%d multimesh=%d -> tlas_entries=%d (skinned=%d)",
				(int)scenario->instance_data.size(), (int)rt_light_bounds_scratch.size(), (int)dbg_visited,
				(int)dbg_noncaster, (int)rt_caster_scratch.size(), (int)dbg_multimesh,
				(int)rt_instance_scratch.size(), (int)dbg_skinned);
		if (cur != last) {
			last = cur;
			print_line(cur);
		}
	}
	const uint64_t rt_gathered = rt_time ? OS::get_singleton()->get_ticks_usec() : 0;
	if (rt_profile) {
		print_line(vformat("RT_CPU shadow_gather: usec=%d multimesh_usec=%d instances=%d mm_prepared=%d mm_reused=%d", rt_gathered - rt_started, rt_multimesh_usec, rt_instance_scratch.size(), rt_multimesh_prepared, rt_multimesh_reused));
	}
	LocalVector<RendererSceneRender::RaytracingGIInstance> &gi_instances = gi_instance_scratch;
	LocalVector<RID> &gi_lights = gi_light_scratch;
	gi_lights.clear();
	const bool rtgi_requested = p_view.gi_enabled && p_view.gi_eligible;
	if (!rtgi_requested || scene_cull_result.voxel_gi_instances.size() > 0) {
		gi_instances.clear();
	}
	scene_render->set_amd_gi_collection_diagnostics(p_render_buffers, Dictionary());
	if (rtgi_requested && scene_cull_result.voxel_gi_instances.size() > 0) {
		WARN_PRINT_ONCE("RT GI requires VoxelGI disabled; native settings have not been changed.");
	}
	if (rtgi_requested && scene_cull_result.voxel_gi_instances.size() == 0) {
		// One camera-centered query, independent of both the frustum and shadow
		// caster predicates. Reflectors behind the camera still contribute.
		const bool amd_requested = p_view.source_materials;
		const bool exclusion_reports = amd_requested && p_view.exclusion_reports;
		Dictionary exclusion_counts;
		Array exclusion_entries;
		uint32_t exclusion_truncated = 0;
		const real_t distance = MAX(p_view.gi_distance, real_t(1.0));
		const AABB bounds(p_camera_data->main_transform.origin - Vector3(distance, distance, distance), Vector3(distance, distance, distance) * 2);
		struct GIInstanceSort {
			bool operator()(const RendererSceneRender::RaytracingGIInstance &p_a, const RendererSceneRender::RaytracingGIInstance &p_b) const {
				return p_a.instance == p_b.instance ? p_a.element < p_b.element : p_a.instance < p_b.instance;
			}
		};
		struct CollectGI {
			LocalVector<RendererSceneRender::RaytracingGIInstance> &instances;
			LocalVector<RID> &lights;
			uint32_t layers;
			AABB bounds;
			bool source_materials;
			Dictionary *exclusion_counts = nullptr;
			Array *exclusion_entries = nullptr;
			uint32_t *exclusion_truncated = nullptr;
			bool reuse_expansion = true;
			bool reuse_inputs = false;
			uint32_t instance_count = 0;
			uint32_t retained_inputs = 0;
			uint32_t reused_elements = 0;
			uint32_t prepared_elements = 0;
			void emit_instance(const RendererSceneRender::RaytracingGIInstance &p_instance) {
				if (instance_count < instances.size()) {
					instances[instance_count] = p_instance;
				} else {
					instances.push_back(p_instance);
				}
				instance_count++;
			}
			void record_exclusion(Instance *p_instance, const char *p_reason) {
				if (!exclusion_counts) {
					return;
				}
				const String reason(p_reason);
				(*exclusion_counts)[reason] = int64_t(exclusion_counts->get(reason, 0)) + 1;
				if (exclusion_entries->size() >= 4096) {
					(*exclusion_truncated)++;
					return;
				}
				Dictionary entry;
				entry["instance"] = p_instance->self;
				entry["object_id"] = uint64_t(p_instance->object_id);
				entry["resource"] = p_instance->base;
				entry["reason"] = reason;
				exclusion_entries->push_back(entry);
			}
			bool operator()(void *p_data) {
				Instance *instance = static_cast<Instance *>(p_data);
				if (!instance->visible || !(instance->layer_mask & layers)) {
					if (instance->base_type == RSE::INSTANCE_LIGHT || ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK)) {
						record_exclusion(instance, !instance->visible ? "hidden" : "camera_layer_mask");
					}
					return false;
				}
				if (!source_materials && (instance_count > RendererSceneRender::MAX_RT_GI_INSTANCES || lights.size() > RendererSceneRender::MAX_RT_GI_LIGHTS)) {
					return true; // Keep one overflow entry so the renderer rejects the scene.
				}
				if (instance->base_type == RSE::INSTANCE_LIGHT) {
					// A direct-only flash must not change the GI light list or invalidate
					// its history. Native lighting and RT shadows keep their own lists.
					if (source_materials && RSG::light_storage->light_get_param(instance->base, RSE::LIGHT_PARAM_INDIRECT_ENERGY) == 0.0f) {
						record_exclusion(instance, "zero_indirect_energy");
						return false;
					}
					lights.push_back(static_cast<InstanceLightData *>(instance->base_data)->instance);
				} else if ((1 << instance->base_type) & RSE::INSTANCE_GEOMETRY_MASK) {
					// Match the authored GI participation flag. Ordinary geometry
					// defaults to STATIC; explicitly disabled objects (for example
					// procedural grass) remain screen-space receivers without adding
					// unsupported/deforming geometry to this transport scene.
					if (!instance->baked_light && !instance->dynamic_gi) {
						record_exclusion(instance, "gi_mode_disabled");
						return false;
					}
					RendererSceneRender::RaytracingGIInstance gi;
					gi.instance = instance->self;
					gi.world_bounds = instance->transformed_aabb;
					// Unsupported inputs deliberately invalidate this validation
					// render instead of producing an attractive but incomplete scene.
					if (instance->base_type == RSE::INSTANCE_MESH && instance->material_overlay.is_null() && instance->lightmap == nullptr) {
						gi.mesh = instance->base;
					}
					gi.mesh_instance = instance->mesh_instance;
					gi.transform = instance->transform;
					gi.material_override = instance->material_override;
					gi.materials = instance->materials;
					gi.uniforms_offset = instance->instance_uniforms.location();
					gi.layer_mask = instance->layer_mask;
					gi.shadow_surface_mask = instance->cast_shadows == RSE::SHADOW_CASTING_SETTING_OFF ? 0 : static_cast<InstanceGeometryData *>(instance->base_data)->shadow_caster_surface_mask;
					if (instance->base_type == RSE::INSTANCE_MULTIMESH && instance->material_overlay.is_null() && instance->lightmap == nullptr && RSG::mesh_storage->multimesh_uses_3d_transforms(instance->base)) {
						gi.multimesh = instance->base;
						gi.mesh = RSG::mesh_storage->multimesh_get_mesh(gi.multimesh);
						if (gi.mesh.is_null()) {
							record_exclusion(instance, "multimesh_without_mesh");
							return false;
						}
						const int total = RSG::mesh_storage->multimesh_get_instance_count(gi.multimesh);
						const int visible = RSG::mesh_storage->multimesh_get_visible_instances(gi.multimesh);
						const int count = visible < 0 ? total : MIN(visible, total);
						if (count == 0) {
							record_exclusion(instance, "multimesh_zero_visible_instances");
						}
						const AABB mesh_bounds = RSG::mesh_storage->mesh_get_aabb(gi.mesh, RID());
						const uint64_t element_revision = source_materials && reuse_expansion ? RSG::mesh_storage->multimesh_get_buffer_revision(gi.multimesh) : 0;
						InstanceGeometryData::RTMultiMeshExpansion *expansion = nullptr;
						if (element_revision != 0) {
							expansion = static_cast<InstanceGeometryData *>(instance->base_data)->get_rt_multimesh_expansion();
							if (expansion->prepare(gi.multimesh, gi.mesh, element_revision, instance->transform, mesh_bounds, count)) {
								reused_elements += count;
							} else {
								prepared_elements += count;
							}
						} else {
							prepared_elements += count;
						}
						if (reuse_inputs && expansion && expansion->generation != 0 && count > 0 && uint32_t(count) <= instances.size() - instance_count) {
							const RendererSceneRender::RaytracingGIInstance &previous = instances[instance_count];
							// All eligibility and shared fields above are current. The
							// globally unique expansion generation also covers every
							// child transform/bounds and the complete visible count.
							// Only [0, instance_count) has been overwritten this pass:
							// the remaining suffix is intact. An offset into the middle
							// of an old group cannot pass the element-zero guard.
							if (previous.element == 0 && previous.group_count == uint32_t(count) && previous.group_generation == expansion->generation &&
									previous.instance == gi.instance && previous.multimesh == gi.multimesh && previous.mesh == gi.mesh && previous.mesh_instance == gi.mesh_instance &&
									previous.material_override == gi.material_override && previous.materials == gi.materials && previous.uniforms_offset == gi.uniforms_offset &&
									previous.shadow_surface_mask == gi.shadow_surface_mask && previous.layer_mask == gi.layer_mask) {
								instance_count += count;
								retained_inputs += count;
								return false;
							}
						}
						for (int element = 0; element < count; element++) {
							gi.element = element;
							gi.group_generation = expansion ? expansion->generation : 0;
							gi.group_count = expansion && element == 0 ? uint32_t(count) : 1;
							if (expansion) {
								gi.transform = expansion->elements[element].transform;
								gi.world_bounds = expansion->elements[element].bounds;
							} else {
								gi.transform = instance->transform * RSG::mesh_storage->multimesh_instance_get_transform(gi.multimesh, element);
								gi.world_bounds = gi.transform.xform(mesh_bounds);
							}
							if (!source_materials && !bounds.intersects(gi.world_bounds)) {
								continue;
							}
							emit_instance(gi);
							if (!source_materials && instance_count > RendererSceneRender::MAX_RT_GI_INSTANCES) {
								return true;
							}
						}
					} else {
						emit_instance(gi);
					}
				}
				return false;
			}
		} collect{ gi_instances, gi_lights, p_visible_layers, bounds, amd_requested, exclusion_reports ? &exclusion_counts : nullptr, exclusion_reports ? &exclusion_entries : nullptr, exclusion_reports ? &exclusion_truncated : nullptr };
		static const bool disable_scene_reuse = OS::get_singleton()->get_environment("GODOT_AMD_GI_DISABLE_SCENE_REUSE") == "1";
		static const bool disable_input_reuse = OS::get_singleton()->get_environment("GODOT_AMD_GI_DISABLE_INPUT_REUSE") == "1";
		collect.reuse_expansion = !disable_scene_reuse;
		collect.reuse_inputs = amd_requested && !disable_scene_reuse && !disable_input_reuse;
		if (!collect.reuse_inputs) {
			gi_instances.clear();
		}
		if (amd_requested) {
			// Reference GI traces the participating scene, including off-screen
			// secondary receivers. A camera-centered box clips valid bounces.
			if (scenario->gi_order_dirty) {
				scenario->gi_ordered_instances.clear();
				for (SelfList<Instance> *entry = scenario->instances.first(); entry; entry = entry->next()) {
					scenario->gi_ordered_instances.push_back(entry->self());
				}
				struct InstanceRIDSort {
					bool operator()(const Instance *p_a, const Instance *p_b) const { return p_a->self < p_b->self; }
				};
				scenario->gi_ordered_instances.sort_custom<InstanceRIDSort>();
				scenario->gi_order_dirty = false;
			}
			for (Instance *instance : scenario->gi_ordered_instances) {
				collect(instance);
			}
		} else {
			scenario->indexers[Scenario::INDEXER_GEOMETRY].aabb_query(bounds, collect);
			scenario->indexers[Scenario::INDEXER_VOLUMES].aabb_query(bounds, collect);
			for (Instance *light : scenario->directional_lights) {
				if (collect(light)) {
					break;
				}
			}
		}
		// Publish only this pass's complete prefix, including empty scenes.
		gi_instances.resize(collect.instance_count);
		// BVH traversal order changes during balancing, even in a static
		// scene. Stable instance/light order preserves hit IDs, material page
		// layout, and temporal history; traversal order is not a scene change.
		// AMD membership is already RID-sorted; each MultiMesh emits elements
		// in ascending order. The bounded diagnostic still uses BVH traversal.
		if (!amd_requested) {
			gi_instances.sort_custom<GIInstanceSort>();
		}
		gi_lights.sort();
		if (exclusion_reports) {
			Dictionary diagnostics;
			diagnostics["enabled"] = true;
			diagnostics["scope"] = "scene_collection_objects";
			diagnostics["exclusion_counts"] = exclusion_counts;
			diagnostics["exclusions"] = exclusion_entries;
			diagnostics["exclusions_truncated"] = exclusion_truncated;
			scene_render->set_amd_gi_collection_diagnostics(p_render_buffers, diagnostics);
		}
		static const bool validate_gi_cache = OS::get_singleton()->get_environment("GODOT_AMD_GI_VALIDATE_SCENE_CACHE") == "1";
		static const bool trace_scene_reuse = OS::get_singleton()->get_environment("GODOT_AMD_GI_TRACE_SCENE_REUSE") == "1";
		if (amd_requested && trace_scene_reuse) {
			print_line(vformat("AMD GI MultiMesh reuse: reused=%d prepared=%d retained_inputs=%d", collect.reused_elements, collect.prepared_elements, collect.retained_inputs));
		}
		if (amd_requested && validate_gi_cache) {
			LocalVector<RendererSceneRender::RaytracingGIInstance> reference_instances;
			LocalVector<RID> reference_lights;
			CollectGI reference{ reference_instances, reference_lights, p_visible_layers, bounds, true };
			reference.reuse_expansion = false;
			for (SelfList<Instance> *entry = scenario->instances.first(); entry; entry = entry->next()) {
				reference(entry->self());
			}
			reference_instances.sort_custom<GIInstanceSort>();
			reference_lights.sort();
			bool matches = reference_instances.size() == gi_instances.size() && reference_lights.size() == gi_lights.size();
			for (uint32_t i = 0; matches && i < gi_instances.size(); i++) {
				const RendererSceneRender::RaytracingGIInstance &a = gi_instances[i];
				const RendererSceneRender::RaytracingGIInstance &b = reference_instances[i];
				matches = a.instance == b.instance && a.multimesh == b.multimesh && a.element == b.element && a.world_bounds == b.world_bounds && a.mesh == b.mesh && a.mesh_instance == b.mesh_instance && a.transform == b.transform && a.material_override == b.material_override && a.materials == b.materials && a.uniforms_offset == b.uniforms_offset && a.shadow_surface_mask == b.shadow_surface_mask && a.layer_mask == b.layer_mask;
			}
			for (uint32_t i = 0; matches && i < gi_lights.size(); i++) {
				matches = gi_lights[i] == reference_lights[i];
			}
			ERR_FAIL_COND_MSG(!matches, "AMD GI collection cache differs from full scene reconstruction.");
		}
		// GI also traces off-screen non-casters. Their pose may not have been
		// requested by either the visible list or the shadow collection.
		bool update_gi_poses = false;
		for (const RendererSceneRender::RaytracingGIInstance &gi : gi_instances) {
			if (gi.mesh_instance.is_valid()) {
				RSG::mesh_storage->mesh_instance_check_for_update(gi.mesh_instance);
				update_gi_poses = true;
			}
		}
		if (update_gi_poses) {
			RSG::mesh_storage->update_mesh_instances();
		}
	}
	scene_render->update_raytracing_scene(p_view, rt_instance_scratch, gi_instances, gi_lights, scenario->amd_gi_preparation_materials, scenario->amd_gi_preparation_hold);
	if (rt_time) {
		_rt_report_cpu_cost(rt_gathered - rt_started, OS::get_singleton()->get_ticks_usec() - rt_gathered);
	}
}

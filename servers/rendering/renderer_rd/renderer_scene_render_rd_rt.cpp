/**************************************************************************/
/*  renderer_scene_render_rd_rt.cpp                                       */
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

#include "renderer_scene_render_rd.h"

#include "core/os/os.h"

bool RendererSceneRenderRD::get_raytracing_view(RID p_environment, const Ref<RenderSceneBuffers> &p_buffers, bool p_orthogonal, RaytracingView &r_view) {
	r_view = RaytracingView();
	if (!rt_buffers_available) {
		return false;
	}

	RTShadowClient *shadows = _get_rt_shadow_client();
	RTGIClient *gi_client = _get_rt_gi_client();
	if (shadows) {
		shadows->configure_shadows(r_view);
	}
	if (gi_client) {
		gi_client->configure_gi(r_view);
	}
	if (!r_view.shadows && !r_view.gi_enabled && !rt_gi_has_scene) {
		if (gi_client) {
			gi_client->poll_idle_pipelines();
		}
		return false;
	}

	if (r_view.gi_enabled) {
		Ref<RenderSceneBuffersRD> rb = p_buffers;
		r_view.gi_eligible = (!p_orthogonal || !r_view.source_materials) && rb.is_valid() &&
				rb->get_view_count() == 1 && rb->get_msaa_3d() == RSE::VIEWPORT_MSAA_DISABLED &&
				p_environment.is_valid() && !environment_get_sdfgi_enabled(p_environment) &&
				!environment_get_ssil_enabled(p_environment) && RD::get_singleton()->get_device_api_name() == "Vulkan";
	}
	if (!rt_geometry) {
		rt_geometry = memnew(RendererRD::RaytracingGeometry);
		rt_geometry->initialize();
		if (!rt_geometry->is_ready()) {
			ERR_PRINT("Failed to initialize shared ray tracing geometry. Keeping raster lighting.");
		}
	}
	return rt_geometry->is_ready();
}

void RendererSceneRenderRD::update_raytracing_scene(const RaytracingView &p_view, const LocalVector<RaytracingInstance> &p_instances, const LocalVector<RaytracingGIInstance> &p_gi_instances, const LocalVector<RID> &p_gi_lights, const Vector<RID> &p_preparation_materials, bool p_preparation_hold) {
	ERR_FAIL_COND(!rt_geometry || !rt_geometry->is_ready());
	RTShadowClient *shadows = _get_rt_shadow_client();
	RTGIClient *gi_client = _get_rt_gi_client();
	RendererRD::RaytracingGeometry &geometry = *rt_geometry;
	static const bool profile_rt_cpu = OS::get_singleton()->get_environment("GODOT_RT_CPU_PROFILE") == "1";
	const uint64_t profile_start = profile_rt_cpu ? OS::get_singleton()->get_ticks_usec() : 0;
	uint64_t profile_shadow_end;
	uint64_t profile_gi_end;
	{
		RendererRD::RaytracingGeometry::UpdateScope update(geometry);
		if (shadows && p_view.shadows) {
			shadows->update_shadows(geometry, p_instances);
		}
		profile_shadow_end = profile_rt_cpu ? OS::get_singleton()->get_ticks_usec() : 0;
		if (gi_client && p_view.gi_enabled && p_view.gi_eligible && !p_gi_instances.is_empty()) {
			gi_client->update_gi(geometry, p_gi_instances, p_gi_lights, p_preparation_materials, p_preparation_hold);
			rt_gi_has_scene = true;
		} else if (gi_client && p_view.gi_enabled && !p_view.gi_eligible && p_view.source_materials && rt_gi_has_scene) {
			// Keep the main view's resources across an incompatible auxiliary view.
			gi_client->suspend_gi();
		} else if (rt_gi_has_scene) {
			if (gi_client) {
				gi_client->release_gi();
			}
			geometry.release_gi_only();
			rt_gi_has_scene = false;
		}
		if (gi_client) {
			gi_client->poll_idle_pipelines();
		}
		profile_gi_end = profile_rt_cpu ? OS::get_singleton()->get_ticks_usec() : 0;
	}
	if (profile_rt_cpu) {
		static uint32_t profile_count = 0;
		static uint64_t shadow_usec = 0;
		static uint64_t gi_usec = 0;
		static uint64_t eviction_usec = 0;
		shadow_usec += profile_shadow_end - profile_start;
		gi_usec += profile_gi_end - profile_shadow_end;
		eviction_usec += OS::get_singleton()->get_ticks_usec() - profile_gi_end;
		if (++profile_count == 120) {
			print_line(vformat("RT CPU scene: samples=%d shadow_us=%d gi_us=%d eviction_us=%d shadow_instances=%d gi_instances=%d", profile_count, shadow_usec / profile_count, gi_usec / profile_count, eviction_usec / profile_count, p_instances.size(), p_gi_instances.size()));
			profile_count = 0;
			shadow_usec = gi_usec = eviction_usec = 0;
		}
	}
}

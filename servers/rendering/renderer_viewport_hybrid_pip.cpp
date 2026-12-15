/**************************************************************************/
/*  renderer_viewport_hybrid_pip.cpp                                      */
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

#include "core/config/project_settings.h"
#include "core/os/os.h"
#include "servers/rendering/renderer_viewport.h"
#include "servers/rendering/rendering_method.h"
#include "servers/rendering/rendering_server_globals.h"

void RendererViewport::_update_hybrid_pip_motion(Viewport *p_viewport) {
	// Geometry that supplies a scope temporal resolve needs previous transforms,
	// even when the parent viewport has no temporal AA or upscaler.
	if (p_viewport->hybrid_pip_configuration.enabled) {
		const int mode = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/native_aa", 0);
		const int background = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/background_reconstruction", 0);
		const bool temporal = (mode >= 3 && mode <= 5) || background == 2;
		if (temporal != p_viewport->hybrid_pip_temporal_motion) {
			const bool before = _viewport_requires_motion_vectors(p_viewport);
			p_viewport->hybrid_pip_temporal_motion = temporal;
			if (before != _viewport_requires_motion_vectors(p_viewport)) {
				num_viewports_with_motion_vectors += temporal ? 1 : -1;
			}
		}
	}
}

bool RendererViewport::_select_hybrid_pip_buffers(Viewport *p_viewport) {
	auto &scope = p_viewport->hybrid_pip_configuration;
	const bool requested = scope.enabled && scope.resident_parent && scope.active;
	if (requested) {
		if (scope.attempt.is_null()) {
			scope.attempt.instantiate();
			if (p_viewport->use_xr || p_viewport->view_count != 1 || p_viewport->render_buffers.is_null() || OS::get_singleton()->get_current_rendering_method() != "forward_plus") {
				scope.attempt->decline("requires_forward_plus_single_view");
			}
			if (p_viewport->scope_buffers.is_valid()) {
				p_viewport->scope_buffers->set_hybrid_pip_configuration(scope);
			}
		}
		scope.attempt->update_warmup(OS::get_singleton()->get_ticks_msec());
	}
	const bool draw_scope = requested && !scope.attempt->failed();
	if (draw_scope && p_viewport->scope_buffers.is_null()) {
		RenderSceneBuffersConfiguration config;
		config.set_render_target(p_viewport->render_target);
		config.set_internal_size(p_viewport->size);
		config.set_allow_target_vrs(false);
		config.set_target_size(p_viewport->size);
		config.set_texture_mipmap_bias(p_viewport->texture_mipmap_bias);
		config.set_anisotropic_filtering_level(p_viewport->anisotropic_filtering_level);
		config.set_fsr_sharpness(p_viewport->fsr_sharpness);
		config.set_use_debanding(p_viewport->use_debanding);
		p_viewport->scope_buffers = RSG::scene->render_buffers_create();
		p_viewport->scope_buffers->set_hybrid_pip_configuration(scope);
		p_viewport->scope_buffers->configure(&config);
	}
	if (draw_scope != p_viewport->drew_scope_buffers) {
		// The returning upscaler owns textures from an older view of the world.
		p_viewport->prev_camera_data_frame = 0;
	}
	p_viewport->drew_scope_buffers = draw_scope;
	return draw_scope;
}

void RendererViewport::viewport_prepare_hybrid_pip(RID p_viewport, Size2i p_native_capacity) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	ERR_FAIL_COND(p_native_capacity != Size2i() && (p_native_capacity.x <= 0 || p_native_capacity.y <= 0));
	viewport->scope_buffers.unref();
	viewport->hybrid_pip_configuration.resident_parent = false;
	_prepare_hybrid_pip(viewport, p_native_capacity);
}

void RendererViewport::viewport_prepare_resident_hybrid_pip(RID p_viewport, Size2i p_native_capacity) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	ERR_FAIL_COND(p_native_capacity != Size2i() && (p_native_capacity.x <= 0 || p_native_capacity.y <= 0));
	if (!viewport->hybrid_pip_configuration.resident_parent && viewport->render_buffers.is_valid()) {
		viewport->render_buffers->set_hybrid_pip_configuration({});
	}
	viewport->hybrid_pip_configuration.resident_parent = true;
	_prepare_hybrid_pip(viewport, p_native_capacity);
}

void RendererViewport::_prepare_hybrid_pip(Viewport *viewport, Size2i p_native_capacity) {
	auto &configuration = viewport->hybrid_pip_configuration;
	configuration.attempt.unref();
	configuration.native_capacity = p_native_capacity;
	configuration.enabled = true;
	configuration.preparation_generation++;
	if (configuration.preparation_generation == 0) {
		configuration.preparation_generation = 1;
	}
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(configuration);
	}
}

void RendererViewport::viewport_set_hybrid_pip_enabled(RID p_viewport, bool p_enabled) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	const bool required_before = _viewport_requires_motion_vectors(viewport);
	viewport->hybrid_pip_configuration.enabled = p_enabled;
	if (!p_enabled) {
		viewport->hybrid_pip_configuration.attempt.unref();
		viewport->hybrid_pip_temporal_motion = false;
		viewport->hybrid_pip_configuration.mask_lens.clear();
		viewport->hybrid_pip_configuration.mask_housing.clear();
		viewport->hybrid_pip_configuration.mask_to_view = Transform3D();
		viewport->hybrid_pip_configuration.mask_revision++;
		viewport->scope_buffers.unref();
	}
	if (required_before != _viewport_requires_motion_vectors(viewport)) {
		num_viewports_with_motion_vectors += p_enabled ? 1 : -1;
	}
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(viewport->hybrid_pip_configuration);
	}
}

void RendererViewport::viewport_set_hybrid_pip_active(RID p_viewport, bool p_active) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	if (viewport->hybrid_pip_configuration.active == p_active) {
		return;
	}
	viewport->hybrid_pip_configuration.attempt.unref();
	viewport->hybrid_pip_configuration.active = p_active;
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(viewport->hybrid_pip_configuration);
	}
}

void RendererViewport::viewport_set_hybrid_pip_blur_enabled(RID p_viewport, bool p_enabled) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	viewport->hybrid_pip_configuration.blur_enabled = p_enabled;
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(viewport->hybrid_pip_configuration);
	}
}

void RendererViewport::viewport_set_hybrid_pip_mask_geometry(RID p_viewport, const PackedVector3Array &p_lens, const PackedVector3Array &p_housing) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	ERR_FAIL_COND(p_lens.is_empty() && !p_housing.is_empty());
	// Explicit local-space triangle lists. Keep the per-frame path free of mesh
	// readback, instance lookups and repeated uploads.
	for (const PackedVector3Array *faces : { &p_lens, &p_housing }) {
		ERR_FAIL_COND(faces->size() % 3 != 0 || faces->size() > 3 * 262144);
		for (const Vector3 &point : *faces) {
			ERR_FAIL_COND(!point.is_finite());
		}
	}
	auto &scope = viewport->hybrid_pip_configuration;
	scope.mask_lens = p_lens;
	scope.mask_housing = p_housing;
	scope.mask_revision++;
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(scope);
	}
}

void RendererViewport::viewport_set_hybrid_pip_mask_transform(RID p_viewport, const Transform3D &p_mask_to_view) {
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	ERR_FAIL_COND(!p_mask_to_view.is_finite());
	auto &scope = viewport->hybrid_pip_configuration;
	if (scope.mask_to_view == p_mask_to_view) {
		return;
	}
	scope.mask_to_view = p_mask_to_view;
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(scope);
	}
}

void RendererViewport::viewport_set_hybrid_pip_region(RID p_viewport, const Rect2 &p_native_region, const PackedVector2Array &p_aperture) {
	viewport_set_hybrid_pip_optic_pose(p_viewport, p_native_region, p_aperture, Vector2(), Vector3());
}

void RendererViewport::viewport_set_hybrid_pip_optic_pose(RID p_viewport, const Rect2 &p_native_region, const PackedVector2Array &p_aperture, const Vector2 &p_source_offset, const Vector3 &p_eye_box) {
	ERR_FAIL_COND(!p_source_offset.is_finite() || Math::abs(p_source_offset.x) > 1.0 || Math::abs(p_source_offset.y) > 1.0);
	ERR_FAIL_COND(!p_eye_box.is_finite() || p_eye_box.z < 0.0);
	Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL(viewport);
	ERR_FAIL_COND(!p_native_region.position.is_finite() || !p_native_region.size.is_finite() || p_native_region.size.x <= 0 || p_native_region.size.y <= 0);
	ERR_FAIL_COND(p_aperture.size() < 3 || p_aperture.size() > 16);
	for (const Vector2 &point : p_aperture) {
		ERR_FAIL_COND(!point.is_finite());
	}
	viewport->hybrid_pip_configuration.native_region = p_native_region;
	viewport->hybrid_pip_configuration.aperture = p_aperture;
	viewport->hybrid_pip_configuration.source_offset = p_source_offset;
	viewport->hybrid_pip_configuration.eye_box = p_eye_box;
	if (viewport->hybrid_buffers().is_valid()) {
		viewport->hybrid_buffers()->set_hybrid_pip_configuration(viewport->hybrid_pip_configuration);
	}
}

Dictionary RendererViewport::viewport_get_hybrid_pip_status(RID p_viewport) const {
	const Viewport *viewport = viewport_owner.get_or_null(p_viewport);
	ERR_FAIL_NULL_V(viewport, Dictionary());
	const auto &scope = viewport->hybrid_pip_configuration;
	Dictionary result;
	if (viewport->hybrid_buffers().is_valid()) {
		result = viewport->hybrid_buffers()->get_hybrid_pip_status();
	} else {
		result["ready"] = false;
		result["active"] = false;
		result["reason"] = "no_render_buffers";
	}
	result["enabled"] = scope.enabled;
	result["requested_active"] = scope.active;
	result["viewport_size"] = viewport->size;
	result["preparation_generation"] = scope.preparation_generation;
	if (scope.resident_parent) {
		const bool requested = scope.enabled && scope.active;
		const bool fallback = requested && scope.attempt.is_valid() && scope.attempt->failed();
		const bool confirmed = requested && scope.attempt.is_valid() && scope.attempt->confirmed();
		result["active"] = confirmed;
		if (!requested) {
			result["resident_state"] = "idle";
		} else if (fallback) {
			result["resident_state"] = "fallback";
			result["ready"] = false;
			result["reason"] = scope.attempt->failure_reason();
		} else if (confirmed) {
			result["resident_state"] = "active";
		} else {
			result["resident_state"] = "warming";
			result["ready"] = false;
		}
	}
	return result;
}

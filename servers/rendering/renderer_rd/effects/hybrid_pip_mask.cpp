/**************************************************************************/
/*  hybrid_pip_mask.cpp                                                   */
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

#include "hybrid_pip_mask.h"

#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/hybrid_pip_layout.h"
#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"

using namespace RendererRD;

HybridPiPMask::~HybridPiPMask() {
	clear();
	if (version.is_valid()) {
		shader.version_free(version);
	}
}

void HybridPiPMask::free_geometry() {
	if (vertices.is_valid()) {
		// The vertex array depends on this buffer.
		RD::get_singleton()->free_rid(vertices);
		vertices = RID();
		array = RID();
	}
}

void HybridPiPMask::free_targets() {
	for (RID texture : { color, depth }) {
		if (texture.is_valid()) {
			RD::get_singleton()->free_rid(texture);
		}
	}
	color = RID();
	depth = RID();
	capacity = Size2i();
}

void HybridPiPMask::clear() {
	free_targets();
	free_geometry();
}

bool HybridPiPMask::upload(const RenderSceneBuffers::HybridPiPConfiguration &p_config) {
	if (array.is_valid() && revision == p_config.mask_revision) {
		return true;
	}
	free_geometry();
	RD *rd = RD::get_singleton();
	if (version.is_null()) {
		Vector<String> modes;
		modes.push_back("");
		shader.initialize(modes);
		version = shader.version_create();
		RD::VertexAttribute position;
		position.location = 0;
		position.stride = 4 * sizeof(float);
		position.format = RD::DATA_FORMAT_R32G32B32A32_SFLOAT;
		format = rd->vertex_format_create(Vector<RD::VertexAttribute>{ position });
	}
	const uint32_t count = p_config.mask_lens.size() + p_config.mask_housing.size();
	Vector<uint8_t> data;
	data.resize(count * 4 * sizeof(float));
	float *dst = reinterpret_cast<float *>(data.ptrw());
	lens_bounds = AABB(p_config.mask_lens[0], Vector3());
	for (const PackedVector3Array *faces : { &p_config.mask_lens, &p_config.mask_housing }) {
		const bool glass = faces == &p_config.mask_lens;
		for (const Vector3 &vertex : *faces) {
			if (glass) {
				lens_bounds.expand_to(vertex);
			}
			*dst++ = vertex.x;
			*dst++ = vertex.y;
			*dst++ = vertex.z;
			// R8 classes: clear = scene, 1/4 = housing, 1 = visible glass.
			*dst++ = glass ? 1.0f : 0.25f;
		}
	}
	vertices = rd->vertex_buffer_create(data.size(), data);
	if (vertices.is_null()) {
		return false;
	}
	array = rd->vertex_array_create(count, format, Vector<RID>{ vertices });
	revision = p_config.mask_revision;
	return array.is_valid();
}

bool HybridPiPMask::ensure_targets(Size2i p_size) {
	if (capacity == p_size) {
		return true;
	}
	free_targets();
	RD *rd = RD::get_singleton();
	RD::TextureFormat desc;
	desc.width = p_size.x;
	desc.height = p_size.y;
	desc.format = RD::DATA_FORMAT_R8_UNORM;
	desc.usage_bits = RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RD::TEXTURE_USAGE_SAMPLING_BIT;
	if (!rd->texture_is_format_supported_for_usage(desc.format, desc.usage_bits)) {
		return false;
	}
	color = rd->texture_create(desc, RD::TextureView());
	desc.format = RD::DATA_FORMAT_D32_SFLOAT;
	desc.usage_bits = RD::TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if (color.is_null() || !rd->texture_is_format_supported_for_usage(desc.format, desc.usage_bits)) {
		free_targets();
		return false;
	}
	depth = rd->texture_create(desc, RD::TextureView());
	if (depth.is_null()) {
		free_targets();
		return false;
	}
	rd->set_resource_name(color, "HybridPiP glass visibility");
	rd->set_resource_name(depth, "HybridPiP housing depth");
	capacity = p_size;
	return true;
}

bool HybridPiPMask::draw(const RenderSceneBuffers::HybridPiPConfiguration &p_config, const Projection &p_camera, Size2i p_output, Rect2i p_coverage, bool p_extend_housing, Rect2i &r_rect) {
	r_rect = Rect2i();
	if (p_config.mask_lens.is_empty() || !upload(p_config)) {
		return false;
	}
	const Rect2i visible = p_coverage.intersection(Rect2i(Point2i(), p_output));
	if (!visible.has_area()) {
		return false;
	}
	// Bound only the glass. The GPU clips the housing to the same target.
	// A box crossing the eye plane needs conservative bounds until rasterization.
	const Projection model(p_config.mask_to_view);
	const Projection clip = p_camera * model;
	Vector2 lower = Vector2(visible.get_end());
	Vector2 upper = Vector2(visible.position);
	for (int i = 0; i < 8; i++) {
		const Vector3 v = lens_bounds.get_endpoint(i);
		const Vector4 q = clip.xform(Vector4(v.x, v.y, v.z, 1));
		if (!q.is_finite()) {
			return false;
		}
		if (q.w <= CMP_EPSILON) {
			lower = visible.position;
			upper = visible.get_end();
			break;
		}
		const Vector2 uv = Vector2(q.x, -q.y) * (real_t(0.5) / q.w) + Vector2(0.5, 0.5);
		const Vector2 pixel = (uv * Vector2(p_output)).clamp(visible.position, visible.get_end());
		lower = lower.min(pixel);
		upper = upper.max(pixel);
	}

	// Grow in blocks and keep the high-water mark for movement and repeated ADS.
	// An offscreen lens still draws an empty mask rather than exposing the fallback.
	const Point2i begin = Point2i(lower.floor());
	const Size2i span = Point2i(upper.ceil()) - begin;
	// Extra mask coverage only, never enlarge the rendered view. Leave room
	// under the housing for the FG continuation and its outer safety margin.
	const int margin = p_extend_housing ? 80 : 8;
	Size2i size = capacity;
	for (int axis = 0; axis < 2; axis++) {
		size[axis] = MIN(p_output[axis], MAX(size[axis], ((span[axis] + 2 * margin + 63) / 64) * 64));
	}
	if (!ensure_targets(size)) {
		return false;
	}
	const Point2i origin = (begin - (size - span) / 2).clamp(Point2i(), p_output - size);
	const HybridPiPRegion region{ p_output, Rect2i(origin, size), size, size };
	Projection correction;
	correction.set_depth_correction(true);
	float transform[16];
	MaterialStorage::store_camera(correction * region.crop_projection(p_camera) * model, transform);

	RD *rd = RD::get_singleton();
	RID fb = FramebufferCacheRD::get_singleton()->get_cache(color, depth);
	if (fb.is_null()) {
		return false;
	}
	if (pipeline.is_null()) {
		const RID compiled = shader.version_get_shader(version, 0);
		if (compiled.is_null()) {
			return false;
		}
		RD::PipelineRasterizationState raster;
		raster.cull_mode = RD::POLYGON_CULL_DISABLED;
		RD::PipelineDepthStencilState state;
		state.enable_depth_test = true;
		state.enable_depth_write = true;
		// Godot uses reverse Z. The housing follows the glass and wins ties.
		state.depth_compare_operator = RD::COMPARE_OP_GREATER_OR_EQUAL;
		pipeline = rd->render_pipeline_create(compiled, rd->framebuffer_get_format(fb), format, RD::RENDER_PRIMITIVE_TRIANGLES, raster, RD::PipelineMultisampleState(), state, RD::PipelineColorBlendState::create_disabled());
		if (pipeline.is_null()) {
			return false;
		}
	}

	RD::DrawListID list = rd->draw_list_begin(fb, RD::DRAW_CLEAR_ALL, Vector<Color>{ Color(0, 0, 0, 0) }, 0.0f);
	rd->draw_list_bind_render_pipeline(list, pipeline);
	// Capacity includes spare pixels for motion. Keep those pixels zero where
	// no reconstructed source is available, including for the blur consumer.
	const Rect2i covered = region.output_rect.intersection(visible);
	if (covered.has_area()) {
		rd->draw_list_enable_scissor(list, Rect2i(covered.position - origin, covered.size));
		rd->draw_list_bind_vertex_array(list, array);
		rd->draw_list_set_push_constant(list, transform, sizeof(transform));
		rd->draw_list_draw(list, false);
	}
	rd->draw_list_end();
	r_rect = region.output_rect;
	return true;
}

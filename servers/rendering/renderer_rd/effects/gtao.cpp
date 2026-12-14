/**************************************************************************/
/*  gtao.cpp                                                              */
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

#include "gtao.h"

#include "ss_effects.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

GTAO::GTAO() {
	Vector<String> single;
	single.push_back("");

	prefilter_shader.initialize(single);
	prefilter_shader_version = prefilter_shader.version_create();
	RID prefilter_compiled = prefilter_shader.version_get_shader(prefilter_shader_version, 0);
	if (prefilter_compiled.is_valid()) {
		prefilter_pipeline = RD::get_singleton()->compute_pipeline_create(prefilter_compiled);
	}

	gather_shader.initialize(single);
	gather_shader_version = gather_shader.version_create();
	RID gather_compiled = gather_shader.version_get_shader(gather_shader_version, 0);
	if (gather_compiled.is_valid()) {
		gather_pipeline = RD::get_singleton()->compute_pipeline_create(gather_compiled);
	}

	Vector<String> filter_modes;
	filter_modes.push_back("\n#define MODE_DENOISE\n");
	filter_modes.push_back("\n#define MODE_UPSAMPLE\n");

	filter_shader.initialize(filter_modes);
	filter_shader_version = filter_shader.version_create();
	for (int i = 0; i < FILTER_MODE_MAX; i++) {
		RID compiled = filter_shader.version_get_shader(filter_shader_version, i);
		if (compiled.is_valid()) {
			filter_pipeline[i] = RD::get_singleton()->compute_pipeline_create(compiled);
		}
	}

	if (prefilter_pipeline.is_null() || gather_pipeline.is_null() ||
			filter_pipeline[FILTER_MODE_DENOISE].is_null() || filter_pipeline[FILTER_MODE_UPSAMPLE].is_null()) {
		// Leave the effect invalid rather than half working; the renderer then
		// keeps using the screen space occlusion it has always had.
		ERR_PRINT("GTAO: shaders failed to compile; falling back to the existing screen space occlusion.");
		return;
	}

	valid = true;
}

GTAO::~GTAO() {
	if (prefilter_shader_version.is_valid()) {
		prefilter_shader.version_free(prefilter_shader_version);
	}
	if (gather_shader_version.is_valid()) {
		gather_shader.version_free(gather_shader_version);
	}
	if (filter_shader_version.is_valid()) {
		filter_shader.version_free(filter_shader_version);
	}
}

int GTAO::filter_radius_for(const Settings &p_settings) {
	// The march's on-screen reach relative to the slice count, normalized so that
	// the smallest useful radius comes out at one -- a three by three, which is
	// right where there is little noise to remove and a wider filter only costs
	// contact detail. The shipped radius asks for two and the top of
	// the range for three, which is where the variance actually needs it.
	//
	// With distance scaling off there is no on-screen reach to read, so a constant
	// stands in and the width follows the slice count alone. At the shipped four
	// slices that comes out at one -- three by three -- so turning distance scaling
	// off narrows the filter rather than holding it wherever it was.
	const float reach = p_settings.scale_radius_with_distance
			? p_settings.screen_radius * MAX(p_settings.radius, 0.0f)
			: 0.05f;
	const float noise = reach * 4.0f / float(MAX(p_settings.slice_count, 1));
	return CLAMP(int(Math::round(noise / 0.06f)), 1, 3);
}

Size2i GTAO::gather_size_for(const Size2i &p_full_size, bool p_half_resolution, bool p_checkerboard) {
	if (!p_half_resolution) {
		return p_full_size;
	}
	// Rounded up so a resolution with an odd dimension still covers every pixel
	// once the result is weighted back up.
	if (p_checkerboard) {
		// Half the width and the FULL height: the checkerboard is packed two
		// full resolution pixels to a texel along x, one row to a row. Dispatching
		// full resolution threads and exiting half of them instead would give the
		// saving back to wave divergence. At an odd width the last texel of every
		// odd row addresses a pixel past the right edge; the gather clamps it and
		// nothing reads it, which costs one lane per odd row.
		return Size2i(MAX((p_full_size.x + 1) / 2, 1), MAX(p_full_size.y, 1));
	}
	return Size2i(MAX((p_full_size.x + 1) / 2, 1), MAX((p_full_size.y + 1) / 2, 1));
}

bool GTAO::process(const Ref<RenderSceneBuffersRD> &p_render_buffers, RID p_normal_roughness, const Projection &p_projection, const Settings &p_settings) {
	const Size2i size = p_render_buffers->get_internal_size();
	const RID depth = p_render_buffers->get_depth_texture(0);
	if (!valid || depth.is_null() || p_normal_roughness.is_null()) {
		return false;
	}

	// Render buffers own the scratch textures. A quality change can resize the gather
	// without resizing the viewport. Keep the shared SSAO output alive in either case.
	Buffers buffers;
	buffers.gather_size = gather_size_for(size, p_settings.half_resolution, p_settings.checkerboard);
	if (p_render_buffers->has_texture(RB_SCOPE_GTAO, SNAME("ao_a"))) {
		const RD::TextureFormat format = p_render_buffers->get_texture_format(RB_SCOPE_GTAO, SNAME("ao_a"));
		if (Size2i(format.width, format.height) != buffers.gather_size) {
			p_render_buffers->clear_context(RB_SCOPE_GTAO);
		}
	}

	const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT;
	buffers.depth_pyramid = p_render_buffers->create_texture(RB_SCOPE_GTAO, RB_TEX_GTAO_DEPTH, RD::DATA_FORMAT_R32_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, size, 1, DEPTH_MIP_COUNT);
	buffers.ao_a = p_render_buffers->create_texture(RB_SCOPE_GTAO, SNAME("ao_a"), RD::DATA_FORMAT_R16G16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, buffers.gather_size, 1);
	buffers.ao_b = p_render_buffers->create_texture(RB_SCOPE_GTAO, SNAME("ao_b"), RD::DATA_FORMAT_R16G16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, buffers.gather_size, 1);
	if (buffers.depth_pyramid.is_null() || buffers.ao_a.is_null() || buffers.ao_b.is_null()) {
		p_render_buffers->clear_context(RB_SCOPE_GTAO);
		return false;
	}
	for (uint32_t i = 0; i < DEPTH_MIP_COUNT; i++) {
		buffers.depth_mips[i] = p_render_buffers->get_texture_slice(RB_SCOPE_GTAO, RB_TEX_GTAO_DEPTH, 0, i);
		if (buffers.depth_mips[i].is_null()) {
			p_render_buffers->clear_context(RB_SCOPE_GTAO);
			return false;
		}
	}

	// Use exactly the same visibility texture as SSEffects::ssao_allocate_buffers().
	const RID output = p_render_buffers->create_texture(RB_SCOPE_SSAO, RB_FINAL, RD::DATA_FORMAT_R8_UNORM, usage, RD::TEXTURE_SAMPLES_1);
	if (output.is_null()) {
		return false;
	}
	render(buffers, depth, p_normal_roughness, output, size, p_projection, p_settings);
	return true;
}

void GTAO::render(const Buffers &p_buffers, RID p_depth_texture, RID p_normal_roughness,
		RID p_dest_ao, const Size2i &p_full_size, const Projection &p_projection,
		const Settings &p_settings) {
	MaterialStorage *material_storage = MaterialStorage::get_singleton();
	RID nearest = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID nearest_mips = material_storage->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST_WITH_MIPMAPS, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);

	auto make_texture = [](uint32_t p_binding, RID p_sampler, RID p_texture) {
		RD::Uniform u;
		u.uniform_type = RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE;
		u.binding = p_binding;
		u.append_id(p_sampler);
		u.append_id(p_texture);
		return u;
	};
	auto make_image = [](uint32_t p_binding, RID p_texture) {
		RD::Uniform u;
		u.uniform_type = RD::UNIFORM_TYPE_IMAGE;
		u.binding = p_binding;
		u.append_id(p_texture);
		return u;
	};

	// The same two terms the other screen space effects fold out of the
	// projection, so both depth pyramids describe identical distances.
	Projection correction;
	correction.set_depth_correction(false);
	Projection corrected = correction * p_projection;

	float linearize_mul = -corrected.columns[3][2];
	float linearize_add = corrected.columns[2][2];
	if (linearize_mul * linearize_add < 0) {
		linearize_add = -linearize_add;
	}

	// Turns a screen UV into a view space ray. Derived from the raw projection,
	// not the depth corrected one, and expressed for a UV in zero to one --
	// exactly the form the other screen space effects use. Both the gather and
	// the filter reconstruct view positions with it, so it lives out here.
	const float tan_half_fov_x = 1.0f / p_projection.columns[0][0];
	const float tan_half_fov_y = 1.0f / p_projection.columns[1][1];

	// A cropped or asymmetric frustum has its optical center away from UV (0.5, 0.5).
	const float view_offset_x = (p_projection.columns[2][0] - 1.0f) * tan_half_fov_x;
	const float view_offset_y = (p_projection.columns[2][1] + 1.0f) * tan_half_fov_y;

	const bool orthogonal = p_projection.is_orthogonal();
	if (orthogonal) {
		linearize_mul = p_projection.get_z_near();
		linearize_add = p_projection.get_z_far();
	}

	RD::get_singleton()->draw_command_begin_label("GTAO");

	// Pass 1: the depth pyramid.
	{
		LocalVector<RD::Uniform> source;
		source.push_back(make_texture(0, nearest, p_depth_texture));

		LocalVector<RD::Uniform> dest;
		for (uint32_t i = 0; i < DEPTH_MIP_COUNT; i++) {
			dest.push_back(make_image(i, p_buffers.depth_mips[i]));
		}

		RID compiled = prefilter_shader.version_get_shader(prefilter_shader_version, 0);
		RID source_set = UniformSetCacheRD::get_singleton()->get_cache_vec(compiled, 0, source);
		RID dest_set = UniformSetCacheRD::get_singleton()->get_cache_vec(compiled, 1, dest);

		PrefilterPushConstant push = {};
		push.screen_size[0] = p_full_size.x;
		push.screen_size[1] = p_full_size.y;
		push.linearize_mul = linearize_mul;
		push.linearize_add = linearize_add;
		// A sample more than the effect radius in front of the farthest of its
		// four belongs to a surface too far from it to be a neighbor at all. This
		// is a depth continuity threshold and not the march's reach, which under
		// distance scaling follows the depth instead.
		const float falloff_range = MAX(p_settings.radius, 0.0001f);
		push.falloff_mul = -1.0f / falloff_range;
		push.falloff_add = 1.0f;
		push.orthogonal = orthogonal ? 1 : 0;

		RD::ComputeListID list = RD::get_singleton()->compute_list_begin();
		RD::get_singleton()->compute_list_bind_compute_pipeline(list, prefilter_pipeline);
		RD::get_singleton()->compute_list_bind_uniform_set(list, source_set, 0);
		RD::get_singleton()->compute_list_bind_uniform_set(list, dest_set, 1);
		RD::get_singleton()->compute_list_set_push_constant(list, &push, sizeof(PrefilterPushConstant));
		// One thread per 2x2 of full resolution pixels.
		RD::get_singleton()->compute_list_dispatch_threads(list, (p_full_size.x + 1) / 2, (p_full_size.y + 1) / 2, 1);
		RD::get_singleton()->compute_list_end();
	}

	// Pass 2: the gather.
	{
		LocalVector<RD::Uniform> uniforms;
		uniforms.push_back(make_texture(0, nearest_mips, p_buffers.depth_pyramid));
		uniforms.push_back(make_image(1, p_normal_roughness));
		uniforms.push_back(make_image(2, p_buffers.ao_a));

		RID compiled = gather_shader.version_get_shader(gather_shader_version, 0);
		RID uniform_set = UniformSetCacheRD::get_singleton()->get_cache_vec(compiled, 0, uniforms);

		GatherPushConstant push = {};
		push.gather_size[0] = p_buffers.gather_size.x;
		push.gather_size[1] = p_buffers.gather_size.y;
		push.full_size[0] = p_full_size.x;
		push.full_size[1] = p_full_size.y;

		push.uv_to_view_mul[0] = tan_half_fov_x * 2.0f;
		push.uv_to_view_mul[1] = tan_half_fov_y * -2.0f;
		push.uv_to_view_add[0] = view_offset_x;
		push.uv_to_view_add[1] = view_offset_y;

		push.radius = MAX(p_settings.radius, 0.0001f);
		push.thickness = MAX(p_settings.thickness, 0.0f);
		push.power = MAX(p_settings.power, 0.0f);
		push.intensity = MAX(p_settings.intensity, 0.0f);
		push.fade_from = p_settings.fade_from;
		push.fade_inv_span = 1.0f / MAX(p_settings.fade_to - p_settings.fade_from, 0.0001f);
		push.slice_count = CLAMP(p_settings.slice_count, 1, 8);
		push.steps_per_slice = CLAMP(p_settings.steps_per_slice, 1, 16);
		push.scale_radius_with_distance = p_settings.scale_radius_with_distance ? 1 : 0;
		push.screen_radius = CLAMP(p_settings.screen_radius, 0.001f, 0.5f);
		push.orthogonal = orthogonal ? 1 : 0;
		push.use_bitmask = p_settings.use_bitmask ? 1 : 0;
		const bool checkerboard = p_settings.half_resolution && p_settings.checkerboard;
		push.gather_stride[0] = p_settings.half_resolution ? 2 : 1;
		push.gather_stride[1] = (p_settings.half_resolution && !checkerboard) ? 2 : 1;
		push.checkerboard = checkerboard ? 1 : 0;

		RD::ComputeListID list = RD::get_singleton()->compute_list_begin();
		RD::get_singleton()->compute_list_bind_compute_pipeline(list, gather_pipeline);
		RD::get_singleton()->compute_list_bind_uniform_set(list, uniform_set, 0);
		RD::get_singleton()->compute_list_set_push_constant(list, &push, sizeof(GatherPushConstant));
		RD::get_singleton()->compute_list_dispatch_threads(list, p_buffers.gather_size.x, p_buffers.gather_size.y, 1);
		RD::get_singleton()->compute_list_end();
	}

	// Passes 3 and 4: a separable edge-aware blur, across then down, at the
	// gather's own resolution. Separable so the width can follow the noise: up
	// to seven taps per pass at the top of the radius range, where a fixed 3x3
	// absorbs only a fraction of what the gather hands it.
	//
	// Pass 5 weights the result up into the buffer the forward shader samples.
	// At matching resolutions every weight collapses onto the pixel's own texel,
	// so it is a straight copy rather than a filter.
	{
		const int filter_radius = filter_radius_for(p_settings);
		const bool checkerboard = p_settings.half_resolution && p_settings.checkerboard;
		const int32_t stride = p_settings.half_resolution ? 2 : 1;

		auto fill_common = [&](FilterPushConstant &push) {
			push.full_size[0] = p_full_size.x;
			push.full_size[1] = p_full_size.y;
			push.uv_to_view_mul[0] = tan_half_fov_x * 2.0f;
			push.uv_to_view_mul[1] = tan_half_fov_y * -2.0f;
			push.uv_to_view_add[0] = view_offset_x;
			push.uv_to_view_add[1] = view_offset_y;
			// A neighbor two percent of THIS pixel's depth off its plane is taken
			// to be another surface. Measured against a plane rather than
			// against raw depth, so a surface seen at a glancing angle keeps its
			// own neighbors and a shallow silhouette still separates.
			push.plane_tolerance = 0.02f;
			push.filter_radius = filter_radius;
		};

		struct Pass {
			FilterMode mode;
			RID source;
			RID dest;
			Size2i size;
			int32_t stride;
			int32_t dir_x;
			int32_t dir_y;
		};
		const Pass passes[3] = {
			{ FILTER_MODE_DENOISE, p_buffers.ao_a, p_buffers.ao_b, p_buffers.gather_size, stride, 1, 0 },
			{ FILTER_MODE_DENOISE, p_buffers.ao_b, p_buffers.ao_a, p_buffers.gather_size, stride, 0, 1 },
			{ FILTER_MODE_UPSAMPLE, p_buffers.ao_a, p_dest_ao, p_full_size, stride, 0, 0 },
		};

		for (const Pass &pass : passes) {
			LocalVector<RD::Uniform> uniforms;
			uniforms.push_back(make_texture(0, nearest, pass.source));
			uniforms.push_back(make_texture(1, nearest_mips, p_buffers.depth_pyramid));
			uniforms.push_back(make_image(2, p_normal_roughness));
			uniforms.push_back(make_image(3, pass.dest));

			RID compiled = filter_shader.version_get_shader(filter_shader_version, pass.mode);
			RID uniform_set = UniformSetCacheRD::get_singleton()->get_cache_vec(compiled, 0, uniforms);

			FilterPushConstant push = {};
			push.source_size[0] = p_buffers.gather_size.x;
			push.source_size[1] = p_buffers.gather_size.y;
			push.dest_size[0] = pass.size.x;
			push.dest_size[1] = pass.size.y;
			// Every pass that reads it needs the real stride. It is not the tap
			// step -- taps walk the gather's own grid -- it is how a gather texel
			// finds the full resolution pixel it answers for, which is where its
			// normal and its view position come from. Handing the blur a stride of
			// one pointed it at an unrelated pixel's normal at half resolution.
			//
			// The upsample ignores it entirely under the checkerboard, which has no
			// uniform stride. The value below is still the honest one for the
			// denoise passes, which do read it: a checkerboard row is full width, so
			// its vertical stride really is one.
			push.gather_stride[0] = pass.stride;
			push.gather_stride[1] = checkerboard ? 1 : pass.stride;
			push.checkerboard = checkerboard ? 1 : 0;
			fill_common(push);
			push.direction[0] = pass.dir_x;
			push.direction[1] = pass.dir_y;

			RD::ComputeListID list = RD::get_singleton()->compute_list_begin();
			RD::get_singleton()->compute_list_bind_compute_pipeline(list, filter_pipeline[pass.mode]);
			RD::get_singleton()->compute_list_bind_uniform_set(list, uniform_set, 0);
			RD::get_singleton()->compute_list_set_push_constant(list, &push, sizeof(FilterPushConstant));
			RD::get_singleton()->compute_list_dispatch_threads(list, pass.size.x, pass.size.y, 1);
			RD::get_singleton()->compute_list_end();
		}
	}

	RD::get_singleton()->draw_command_end_label();
}

/**************************************************************************/
/*  render_hybrid_pip.cpp                                                 */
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
#include "servers/rendering/render_jitter.h"
#include "servers/rendering/renderer_rd/effects/hybrid_pip.h"
#include "servers/rendering/renderer_rd/effects/hybrid_pip_mask.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"
#include "servers/rendering/renderer_rd/framebuffer_cache_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/light_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/texture_storage.h"
#include "servers/rendering/rendering_server_default.h"

using namespace RendererSceneRenderImplementation;

class RenderForwardClustered::HybridPiPData : public RenderBufferCustomDataRD {
	GDCLASS(HybridPiPData, RenderBufferCustomDataRD);

public:
#ifdef STREAMLINE_ENABLED
	// Query supported sizes only when a profile or output changes. Rebuilding
	// child resources must not discard these answers on an ordinary ADS toggle.
	struct Reconstruction {
		Size2i output;
		Size2i requested;
		Size2i input;

		Size2i resolve(const Size2i &p_output, const Size2i &p_requested) {
			if (output != p_output || requested != p_requested) {
				output = p_output;
				requested = p_requested;
				input = StreamlineVK::get_singleton()->supported_input_size(output, requested);
			}
			return input;
		}
	} background_dlss, lens_dlss;
#endif
	Ref<RenderSceneBuffersRD> regions[2];
	RenderSceneDataRD scene_data[2];
	RenderDataRD render_data[2];
	Ref<RendererRD::HybridPiP::HybridPiPViewData> compositor;
	Vector<Vector2> aperture;
	RendererRD::HybridPiPLayout previous_layout;
	RendererRD::HybridPiP::Outputs outputs;
	RendererRD::HybridPiPMask mask;
	Size2i output_size;
	Size2i native_capacity;
	uint64_t preparation_generation = 0;
	uint64_t last_mask_revision = 0;
	bool last_geometry_mask = false;
	uint64_t last_frame[3] = {};
	bool composition_warmed = false;
	bool screen_effects_warmed = false;
	bool prepared = false;
	bool recovering = false;
	bool produced_parent = false;
	void clear_borrowed_frame();
	void configure(RenderSceneBuffersRD *) override { free_data(); }
	void free_data() override;
	~HybridPiPData() { free_data(); }
};

RenderForwardClustered::SceneRoute RenderForwardClustered::_route_hybrid_pip(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	if (!p_render_data || p_render_data->render_buffers.is_null()) {
		return SceneRoute::UNIFORM;
	}
	const Ref<RenderSceneBuffersRD> &buffers = p_render_data->render_buffers;
#ifdef RB_SCOPE_AMD_GI_BATCH
	const bool had_batch = buffers->has_custom_data(RB_SCOPE_AMD_GI_BATCH);
#endif
	if (buffers->get_hybrid_pip_configuration().enabled) {
		if (_render_hybrid_scene(p_render_data, p_default_bg_color)) {
			// This also covers a late failure after advancing the shared GI cache.
			return SceneRoute::PRESENTED;
		}
	} else if (buffers->has_custom_data(SNAME("hybrid_pip"))) {
		// Explicit disable releases capacity. Inactive ADS keeps it for reuse.
		buffers->set_custom_data(SNAME("hybrid_pip"), Ref<RenderBufferCustomDataRD>());
		buffers->clear_context(SNAME("hybrid_pip"));
#ifdef RB_SCOPE_AMD_GI_BATCH
		buffers->set_custom_data(RB_SCOPE_AMD_GI_BATCH, Ref<RenderBufferCustomDataRD>());
		buffers->clear_context(RB_SCOPE_AMD_GI_BATCH);
		RendererRD::AMDGI::clear(buffers);
		return had_batch ? SceneRoute::RESET_UNIFORM_HISTORY : SceneRoute::UNIFORM;
#else
		return SceneRoute::RESET_UNIFORM_HISTORY;
#endif
	}

#ifdef RB_SCOPE_AMD_GI_BATCH
	// A declined frame may have created or rolled back a batch during setup.
	// Release its world before the ordinary renderer allocates a replacement.
	if (had_batch || buffers->has_custom_data(RB_SCOPE_AMD_GI_BATCH)) {
		RendererRD::AMDGI::clear(buffers);
		buffers->set_custom_data(SNAME("hybrid_pip"), Ref<RenderBufferCustomDataRD>());
		buffers->clear_context(SNAME("hybrid_pip"));
		return SceneRoute::RESET_UNIFORM_HISTORY;
	}
#endif
	return SceneRoute::UNIFORM;
}

void RenderForwardClustered::_free_hybrid_pip() {
#ifdef RB_SCOPE_AMD_GI_BATCH
	if (hybrid_gi) {
		memdelete(hybrid_gi);
		hybrid_gi = nullptr;
	}
#endif
	if (hybrid_compositor) {
		memdelete(hybrid_compositor);
		hybrid_compositor = nullptr;
	}
}

void RenderForwardClustered::HybridPiPData::clear_borrowed_frame() {
	for (uint32_t i = 0; i < 2; i++) {
		render_data[i].instances = nullptr;
		render_data[i].lights = nullptr;
		render_data[i].reflection_probes = nullptr;
		render_data[i].voxel_gi_instances = nullptr;
		render_data[i].decals = nullptr;
		render_data[i].lightmaps = nullptr;
		render_data[i].fog_volumes = nullptr;
		render_data[i].render_info = nullptr;
		render_data[i].render_shadows = nullptr;
		render_data[i].render_shadow_count = 0;
		render_data[i].render_sdfgi_regions = nullptr;
		render_data[i].render_sdfgi_region_count = 0;
		render_data[i].sdfgi_update_data = nullptr;
	}
}

void RenderForwardClustered::HybridPiPData::free_data() {
	clear_borrowed_frame();
	for (uint32_t i = 0; i < 2; i++) {
		render_data[i].render_buffers.unref();
		render_data[i].scene_data = nullptr;
		regions[i].unref();
	}
	compositor.unref();
	aperture.clear();
	outputs = RendererRD::HybridPiP::Outputs();
	mask.clear();
	previous_layout = RendererRD::HybridPiPLayout();
	output_size = Size2i();
	native_capacity = Size2i();
	preparation_generation = 0;
	for (uint64_t &frame : last_frame) {
		frame = 0;
	}
	composition_warmed = false;
	screen_effects_warmed = false;
	prepared = false;
	recovering = false;
	produced_parent = false;
}

void RenderForwardClustered::_hybrid_region_data(RenderDataRD *p_parent, HybridPiPData &p_data, uint32_t p_region, const RendererRD::HybridPiPRegion &p_current, const RendererRD::HybridPiPRegion &p_previous) {
	RenderDataRD &data = p_data.render_data[p_region];
	p_data.scene_data[p_region].configure_region_from(*p_parent->scene_data, p_current, p_previous);
	data.render_buffers = p_data.regions[p_region];
	data.scene_data = &p_data.scene_data[p_region];
	data.instances = p_parent->instances;
	data.lights = p_parent->lights;
	data.reflection_probes = p_parent->reflection_probes;
	data.voxel_gi_instances = p_parent->voxel_gi_instances;
	data.decals = p_parent->decals;
	data.lightmaps = p_parent->lightmaps;
	data.fog_volumes = p_parent->fog_volumes;
	data.environment = p_parent->environment;
	data.camera_attributes = p_parent->camera_attributes;
	data.compositor = RID(); // Unsupported callbacks are rejected before this point.
	data.shadow_atlas = p_parent->shadow_atlas;
	data.occluder_debug_tex = RID();
	data.reflection_atlas = p_parent->reflection_atlas;
	data.reflection_probe = RID();
	data.reflection_probe_pass = 0;
	data.cluster_buffer = p_parent->cluster_buffer;
	data.cluster_size = p_parent->cluster_size;
	data.cluster_max_elements = p_parent->cluster_max_elements;
	data.directional_light_count = p_parent->directional_light_count;
	data.directional_light_soft_shadows = p_parent->directional_light_soft_shadows;
	data.lightmap_bicubic_filter = p_parent->lightmap_bicubic_filter;
	data.window_output_max_value = p_parent->window_output_max_value;
	data.render_info = p_parent->render_info;
	data.transparent_bg = p_parent->transparent_bg;
	data.render_region = Rect2i();
	data.render_shadows = nullptr;
	data.render_shadow_count = 0;
	data.render_sdfgi_regions = nullptr;
	data.render_sdfgi_region_count = 0;
	data.sdfgi_update_data = nullptr;
	data.voxel_gi_count = 0;
}

namespace {
enum HybridNativeAA {
	HYBRID_AA_OFF,
	HYBRID_AA_FXAA,
	HYBRID_AA_SMAA,
	HYBRID_AA_TAA,
	HYBRID_AA_FSR2_NATIVE,
	HYBRID_AA_DLAA,
};

enum HybridBackgroundMode {
	HYBRID_BACKGROUND_DEFAULT,
	HYBRID_BACKGROUND_BILINEAR,
	HYBRID_BACKGROUND_DLSS,
};

// Motion and reprojection use the region's actual input pixels. Reset the
// previous sample on a skipped frame, including the first frame after ADS.
void set_region_jitter(RenderSceneDataRD &r_scene, Size2i p_input_size, uint64_t p_frame, uint32_t p_phases, bool p_history) {
	const uint32_t phase = p_frame % p_phases;
	const uint32_t previous = p_history ? (phase + p_phases - 1) % p_phases : phase;
	r_scene.taa_frame_count = phase;
	r_scene.taa_jitter = Vector2(render_halton_value(phase, 2), render_halton_value(phase, 3)) / Vector2(p_input_size);
	r_scene.prev_taa_jitter = Vector2(render_halton_value(previous, 2), render_halton_value(previous, 3)) / Vector2(p_input_size);
}

Size2i hybrid_half_size(Size2i p_size) {
	return Size2i(p_size.x / 2 + p_size.x % 2, p_size.y / 2 + p_size.y % 2);
}
} // namespace

RID RenderForwardClustered::_hybrid_depth_fb(const Ref<RenderBufferDataForwardClustered> &p_forward, bool p_motion) {
#ifdef RB_SCOPE_AMD_GI_BATCH
	const bool restricted = GLOBAL_GET_CACHED(bool, "rendering/lights_and_shadows/contact_shadow/enabled") &&
			GLOBAL_GET_CACHED(bool, "rendering/lights_and_shadows/contact_shadow/restrict_casters");
	return p_forward->get_depth_fb(restricted ? RenderBufferDataForwardClustered::DEPTH_FB_GI_MOTION_SSCS_CASTER : RenderBufferDataForwardClustered::DEPTH_FB_GI_MOTION, p_motion);
#else
	return p_forward->get_depth_fb(RenderBufferDataForwardClustered::DEPTH_FB_ROUGHNESS);
#endif
}

void RenderForwardClustered::_pre_opaque_contact_region(RenderDataRD *p_region, RenderDataRD *p_parent, bool p_enabled) {
	if (p_enabled && ss_effects) {
		// Shadow maps and the chosen lights belong to the parent. Depth, output
		// and projection must all belong to this specific region.
#ifdef RB_TEX_SSCS_CASTER
		if (p_region != p_parent) {
			p_region->contact_shadows = p_parent->contact_shadows;
		}
		_process_sscs(p_region);
#else
		_process_sscs(p_region->render_buffers, p_region->scene_data->view_projection, p_region->scene_data->cam_transform,
				p_parent->contact_shadows, p_parent->render_shadows, p_region->scene_data->taa_frame_count);
#endif
	}
}

bool RenderForwardClustered::_prepare_hybrid_resources(RenderDataRD *p_render_data, HybridPiPData &p_data, const RendererRD::HybridPiPLayout &p_layout, Size2i p_native_target, int p_native_aa, int p_background_mode) {
	const Ref<RenderSceneBuffersRD> &parent = p_render_data->render_buffers;
	const auto &configuration = parent->get_hybrid_pip_configuration();
	const auto native_scaling = p_native_aa == HYBRID_AA_DLAA ? RSE::VIEWPORT_SCALING_3D_MODE_DLSS : (p_native_aa == HYBRID_AA_FSR2_NATIVE ? RSE::VIEWPORT_SCALING_3D_MODE_FSR2 : RSE::VIEWPORT_SCALING_3D_MODE_OFF);
	const bool native_taa = p_native_aa == HYBRID_AA_TAA || (native_scaling == RSE::VIEWPORT_SCALING_3D_MODE_OFF && parent->get_use_taa());
	const bool background_dlss = p_background_mode == HYBRID_BACKGROUND_DLSS;
	bool force_motion = parent->get_use_taa();
#ifdef STREAMLINE_ENABLED
	force_motion |= frame_generation_requested;
#endif
	const auto background_scaling = background_dlss ? RSE::VIEWPORT_SCALING_3D_MODE_DLSS : RSE::VIEWPORT_SCALING_3D_MODE_OFF;
	const bool background_changed = p_data.regions[0].is_valid() && (p_data.regions[0]->get_scaling_3d_mode() != background_scaling || p_data.regions[0]->get_internal_size() != p_layout.background.render_size);
	const bool temporal_changed = p_data.regions[1].is_valid() && (p_data.regions[1]->get_scaling_3d_mode() != native_scaling || p_data.regions[1]->get_use_taa() != native_taa);
	if (background_changed || temporal_changed || p_data.preparation_generation != configuration.preparation_generation || p_data.output_size != p_layout.output_size || p_data.native_capacity != p_layout.native.output_rect.size || (p_data.regions[1].is_valid() && (p_data.regions[1]->get_internal_size() != p_layout.native.render_size || p_data.regions[1]->get_target_size() != p_native_target))) {
		p_data.free_data();
		parent->clear_context(SNAME("hybrid_pip"));
		p_data.output_size = p_layout.output_size;
		p_data.native_capacity = p_layout.native.output_rect.size;
		p_data.preparation_generation = configuration.preparation_generation;
		const Size2i sizes[2] = { p_layout.background.render_size, p_layout.native.render_size };
		for (uint32_t i = 0; i < 2; i++) {
			p_data.regions[i] = render_buffers_create();
			RenderSceneBuffersConfiguration config;
			config.set_render_target(parent->get_render_target());
			config.set_internal_size(sizes[i]);
			config.set_allow_target_vrs(false);
			config.set_target_size(i == 1 ? p_native_target : hybrid_half_size(p_layout.output_size));
			config.set_view_count(1);
			config.set_scaling_3d_mode(i == 1 ? native_scaling : background_scaling);
			config.set_msaa_3d(RSE::VIEWPORT_MSAA_DISABLED);
			config.set_screen_space_aa(RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED);
			config.set_use_taa(i == 1 ? native_taa : (!background_dlss && parent->get_use_taa()));
			// Samplers already contain TAA's automatic -0.5 bias; child configure
			// reapplies it. Retain FXAA's bias because parent presentation still
			// performs FXAA once after composition, although child screen AA is off.
			config.set_texture_mipmap_bias(parent->get_samplers().mipmap_bias + (parent->get_use_taa() ? 0.5f : 0.0f));
			config.set_anisotropic_filtering_level(RSE::ViewportAnisotropicFiltering(parent->get_samplers().anisotropic_filtering_level));
			p_data.regions[i]->configure(&config);
			p_data.regions[i]->set_fsr_sharpness(parent->get_fsr_sharpness());
		}
	}
	if (p_data.regions[0].is_null() || p_data.regions[1].is_null() || !hybrid_compositor->prepare(p_data.compositor)) {
		return false;
	}
	const uint32_t usage = RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_CAN_COPY_FROM_BIT | RD::TEXTURE_USAGE_CAN_COPY_TO_BIT;
	const uint32_t blur_levels = RendererRD::HybridPiP::get_blur_mip_count(p_layout.output_size);
	p_data.outputs.color_pyramid = parent->create_texture(SNAME("hybrid_pip"), SNAME("composed_color"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, p_layout.output_size, 1, blur_levels);
	p_data.outputs.color_mips.resize(blur_levels);
	for (uint32_t mip = 0; mip < blur_levels; mip++) {
		p_data.outputs.color_mips.write[mip] = parent->get_texture_slice(SNAME("hybrid_pip"), SNAME("composed_color"), 0, mip);
	}
	p_data.outputs.composed_color = p_data.outputs.color_mips[0];
	p_data.outputs.composed_depth = parent->create_texture(SNAME("hybrid_pip"), SNAME("composed_depth"), RD::DATA_FORMAT_R32_SFLOAT, usage, RD::TEXTURE_SAMPLES_1, p_layout.output_size);
	p_data.outputs.blurred_color = parent->get_internal_texture();
	if (p_data.outputs.composed_color.is_null() || p_data.outputs.composed_depth.is_null() || p_data.outputs.blurred_color.is_null()) {
		return false;
	}
	const RendererRD::MaterialStorage::Samplers parent_samplers = parent->get_samplers();
	for (uint32_t i = 0; i < 2; i++) {
		// These viewport settings can change without reconfiguring render buffers.
		// Keep both sampling domains consistent, but avoid rebuilding samplers on
		// ordinary frames (and invalidating their dependent descriptor sets).
		const RendererRD::MaterialStorage::Samplers child_samplers = p_data.regions[i]->get_samplers();
		const float parent_temporal_bias = parent->get_use_taa() ? -0.5f : 0.0f;
		const float child_temporal_bias = (p_data.regions[i]->get_use_taa() || p_data.regions[i]->get_scaling_3d_mode() != RSE::VIEWPORT_SCALING_3D_MODE_OFF) ? -0.5f : 0.0f;
		if (parent_samplers.mipmap_bias - parent_temporal_bias + child_temporal_bias != child_samplers.mipmap_bias) {
			p_data.regions[i]->set_texture_mipmap_bias(parent_samplers.mipmap_bias + (parent->get_use_taa() ? 0.5f : 0.0f));
		}
		if (parent_samplers.anisotropic_filtering_level != child_samplers.anisotropic_filtering_level) {
			p_data.regions[i]->set_anisotropic_filtering_level(RSE::ViewportAnisotropicFiltering(parent_samplers.anisotropic_filtering_level));
		}
		Ref<RenderBufferDataForwardClustered> forward = p_data.regions[i]->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
		const bool need_motion = (i == 1 && p_native_aa >= HYBRID_AA_TAA) || (i == 0 && background_dlss) || force_motion;
		if (forward.is_null() || _hybrid_depth_fb(forward, need_motion).is_null()) {
			return false;
		}
#ifdef RB_SCOPE_RT_SHADOWS
		RendererRD::RTShadows::Buffers shadow_buffers;
		if (!_ensure_rt_shadow_buffers(p_data.regions[i], p_data.regions[i]->get_internal_size(), RendererRD::RaytracingScene::is_denoiser_enabled(), shadow_buffers)) {
			return false;
		}
#endif
	}
	if (!p_data.composition_warmed) {
		RendererRD::HybridPiP::Inputs inputs;
		for (uint32_t i = 0; i < 2; i++) {
			Ref<RenderBufferDataForwardClustered> forward = p_data.regions[i]->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
			Vector<Color> clear_colors;
			clear_colors.push_back(Color(0, 0, 0, 0));
			RD::get_singleton()->draw_list_begin(forward->get_color_only_fb(), RD::DRAW_CLEAR_ALL, clear_colors, 0.0f);
			RD::get_singleton()->draw_list_end();
			clear_colors.resize(8);
			for (Color &color : clear_colors) {
				color = Color(0, 0, 0, 0);
			}
			RD::get_singleton()->draw_list_begin(_hybrid_depth_fb(forward, (i == 1 && p_native_aa >= HYBRID_AA_TAA) || (i == 0 && background_dlss) || force_motion), RD::DRAW_CLEAR_ALL, clear_colors, 0.0f);
			RD::get_singleton()->draw_list_end();
		}
		inputs.background_color = p_data.regions[0]->get_internal_texture();
		inputs.background_depth = p_data.regions[0]->get_depth_texture();
		inputs.native_color = p_data.regions[1]->get_internal_texture();
		inputs.native_depth = p_data.regions[1]->get_depth_texture();
		inputs.background_color_size = inputs.background_depth_size = p_layout.background.render_size;
		inputs.native_color_size = inputs.native_depth_size = p_layout.native.render_size;
		RendererRD::HybridPiP::Settings settings;
		settings.blur_enabled = false;
		if (!hybrid_compositor->render(p_data.compositor, inputs, p_data.outputs, p_layout, p_render_data->scene_data->get_cam_projection().inverse(), Vector<Vector2>(), settings)) {
			return false;
		}
		p_data.composition_warmed = true;
	}
	return true;
}

const char *RenderForwardClustered::_hybrid_view_rejection(RenderDataRD *p_render_data) {
	const Ref<RenderSceneBuffersRD> &parent = p_render_data->render_buffers;
	// These consumers require a single consistent color/depth/velocity image.
	// Until they have explicit regional adapters, retain the native renderer.
	if (p_render_data->reflection_probe.is_valid() || parent->get_view_count() != 1 || p_render_data->scene_data->cam_orthogonal || !p_render_data->scene_data->flip_y || p_render_data->render_region.has_area()) {
		return "requires_one_perspective_view";
	}
	// FXAA/SMAA run in the parent's post-process/tonemap continuation only,
	// after composition. Regional children keep these screen-space AA modes off.
	if (parent->get_internal_size() != parent->get_target_size() || parent->get_scaling_3d_mode() != RSE::VIEWPORT_SCALING_3D_MODE_OFF || parent->get_msaa_3d() != RSE::VIEWPORT_MSAA_DISABLED || parent->get_vrs_mode() != RSE::VIEWPORT_VRS_DISABLED) {
		return "requires_native_scale_no_msaa_vrs_or_upscaler";
	}
#ifdef STREAMLINE_ENABLED
	if (frame_generation_requested && RendererRD::TextureStorage::get_singleton()->render_target_get_override_velocity(parent->get_render_target()).is_valid()) {
		return "external_velocity_requires_uniform_rendering";
	}
#endif
	if (RendererRD::TextureStorage::get_singleton()->render_target_get_override_depth(parent->get_render_target()).is_valid()) {
		return "external_depth_requires_uniform_rendering";
	}
	bool debug_view = get_debug_draw_mode() != RSE::VIEWPORT_DEBUG_DRAW_DISABLED;
#ifdef RB_SCOPE_AMD_GI_BATCH
	debug_view |= rtgi_validation || int(GLOBAL_GET("rendering/global_illumination/amd_gi/debug/view")) != 0;
#endif
	if (debug_view) {
		return "debug_view_requires_uniform_rendering";
	}
	for (int callback = 0; callback < RSE::COMPOSITOR_EFFECT_CALLBACK_TYPE_MAX; callback++) {
		if (_has_compositor_effect(RSE::CompositorEffectCallbackType(callback), p_render_data)) {
			return "compositor_callback_requires_uniform_rendering";
		}
	}
	if (RSG::camera_attributes->camera_attributes_uses_dof(p_render_data->camera_attributes)) {
		return "camera_dof_requires_uniform_depth";
	}
	if (p_render_data->camera_attributes.is_valid() && RSG::camera_attributes->camera_attributes_uses_auto_exposure(p_render_data->camera_attributes)) {
		return "auto_exposure_requires_prepared_luminance_parities";
	}
	if (p_render_data->environment.is_valid()) {
		const RID env = p_render_data->environment;
		const RSE::EnvironmentBG background = environment_get_background(env);
#ifdef RB_SCOPE_AMD_GI_BATCH
		const bool gi_reflections = bool(GLOBAL_GET("rendering/global_illumination/amd_gi/reflections/enabled"));
#else
		const bool gi_reflections = false;
#endif
		if (environment_get_sky_custom_fov(env) != 0.0f) {
			// SkyRD rebuilds a centered projection for custom FOV, losing the crop.
			return "custom_sky_fov_requires_uniform_rendering";
		}
		if (environment_get_sdfgi_enabled(env) || environment_get_ssil_enabled(env) || (environment_get_ssr_enabled(env) && !gi_reflections) || environment_get_volumetric_fog_enabled(env)) {
			return "environment_effect_requires_uniform_rendering";
		}
		if (background == RSE::ENV_BG_KEEP || background == RSE::ENV_BG_CANVAS || background == RSE::ENV_BG_CAMERA_FEED) {
			return "background_requires_uniform_rendering";
		}
	}
	if (p_render_data->voxel_gi_instances && p_render_data->voxel_gi_instances->size() > 0) {
		return "voxel_gi_requires_uniform_rendering";
	}
#ifdef RB_SCOPE_AMD_GI_BATCH
	if (!RendererRD::AMDGI::is_enabled() || !RendererRD::AMDGI::is_regional_supported()) {
		return "amd_gi_disabled_or_unsupported";
	}
#endif
	return nullptr;
}

bool RenderForwardClustered::_render_hybrid_scene(RenderDataRD *p_render_data, const Color &p_default_bg_color) {
	const Ref<RenderSceneBuffersRD> &parent = p_render_data->render_buffers;
	const auto &configuration = parent->get_hybrid_pip_configuration();
	Rect2i native_rect;
	Size2i native_input_size;
	Size2i native_target_size;
	Rect2i lens_only_coverage;
	Rect2i mask_rect;
	Size2i background_input_size;
	const int background_mode = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/background_reconstruction", int(HYBRID_BACKGROUND_DEFAULT));
	bool background_fxaa_applied = false;
	int native_aa_applied = RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED;
	auto status = [&](bool p_ready, bool p_active, const String &p_reason) {
		Dictionary result;
		result["ready"] = p_ready;
		result["active"] = p_active;
		result["reason"] = p_reason;
		result["preparation_generation"] = configuration.preparation_generation;
		result["rendered_frame"] = RSG::rasterizer->get_frame_number();
		const Size2i size = parent->get_internal_size();
		result["output_size"] = size;
		result["background_size"] = p_active ? hybrid_half_size(size) : size;
		result["native_size"] = p_active ? native_rect.size : Size2i();
		result["native_rect"] = p_active ? native_rect : Rect2i();
		result["mask_rect"] = p_active ? mask_rect : Rect2i();
		result["geometry_mask"] = p_active && mask_rect.has_area();
		result["lens_only"] = p_active && lens_only_coverage.has_area();
		result["native_target_size"] = p_active ? native_target_size : Size2i();
		result["native_input_size"] = p_active ? native_input_size : Size2i();
		result["background_input_size"] = p_active ? background_input_size : Size2i();
		result["background_reconstruction"] = p_active ? background_mode : int(HYBRID_BACKGROUND_DEFAULT);
		result["background_fxaa"] = p_active && background_fxaa_applied;
		result["native_aa"] = p_active ? native_aa_applied : int(RSE::VIEWPORT_SCREEN_SPACE_AA_DISABLED);
		result["region_count"] = p_ready ? (p_active ? 2 : 1) : 0;
#ifdef STREAMLINE_ENABLED
		result["frame_generation_guide_size"] = frame_generation_guides.depth.is_valid() ? frame_generation_owner->get_internal_size() : Size2i();
		result["frame_generation_optic_overlay"] = frame_generation_guides.depth.is_valid() && frame_generation_guides.optic.color.is_valid();
#endif
#ifdef RB_SCOPE_AMD_GI_BATCH
		result["gi_frame"] = RendererRD::AMDGI::get_batch_completed_frame(parent);
#else
		result["gi_frame"] = -1;
#endif
		parent->set_hybrid_pip_status(result);
		if (configuration.attempt.is_valid()) {
			uint32_t required = 0;
			if (background_mode == HYBRID_BACKGROUND_DLSS) {
				required |= HybridPiPAttempt::BACKGROUND;
			}
			if (native_aa_applied == HYBRID_AA_DLAA) {
				required |= HybridPiPAttempt::LENS;
			}
			configuration.attempt->set_frame(p_active, required);
		}
	};
	auto decline = [&](const String &p_reason, bool p_preparing = false) {
		if (!p_preparing && configuration.attempt.is_valid()) {
			configuration.attempt->decline(p_reason);
		}
		status(false, false, p_reason);
		return false;
	};
	if (const char *reason = _hybrid_view_rejection(p_render_data)) {
		return decline(reason);
	}
#ifdef RB_SCOPE_AMD_GI_BATCH
	if (!amd_gi || !rtgi_scene || !rtgi_scene->is_ready() || !amd_gi->has_material_pipelines(*rtgi_scene)) {
		return decline("amd_gi_preparing_or_unsupported", true);
	}
#endif
	_update_dirty_geometry_instances();
	for (uint32_t i = 0; i < p_render_data->instances->size(); i++) {
		const GeometryInstanceForwardClustered *instance = static_cast<GeometryInstanceForwardClustered *>((*p_render_data->instances)[i]);
		for (const GeometryInstanceSurfaceDataCache *surface = instance->surface_caches; surface; surface = surface->next) {
			if (surface->flags & (GeometryInstanceSurfaceDataCache::FLAG_USES_SCREEN_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_DEPTH_TEXTURE | GeometryInstanceSurfaceDataCache::FLAG_USES_NORMAL_TEXTURE)) {
				return decline("material_samples_uniform_screen_buffers");
			}
			if (surface->shader && (surface->shader->uses_position || surface->shader->writes_modelview_or_projection || surface->shader->uses_point_size)) {
				return decline("material_requires_clip_space_adapter");
			}
		}
	}
	const Size2i output_size = parent->get_internal_size();
	// Public requests can be finite but much larger than an int32 pixel range.
	// Clip in normalized floating-point space before multiplication/conversion.
	const Vector2 normalized_end = configuration.native_region.get_end();
	if (!configuration.native_region.position.is_finite() || !normalized_end.is_finite() || configuration.native_region.size.x <= 0 || configuration.native_region.size.y <= 0 || output_size.x <= 0 || output_size.y <= 0) {
		return decline("invalid_native_rectangle");
	}
	const Vector2 normalized_begin(CLAMP(configuration.native_region.position.x, real_t(0), real_t(1)), CLAMP(configuration.native_region.position.y, real_t(0), real_t(1)));
	const Vector2 normalized_clipped_end(CLAMP(normalized_end.x, real_t(0), real_t(1)), CLAMP(normalized_end.y, real_t(0), real_t(1)));
	const Vector2 rectangle_begin = normalized_begin * Vector2(output_size);
	const Vector2 rectangle_end = normalized_clipped_end * Vector2(output_size);
	const Point2i begin(Math::floor(rectangle_begin.x), Math::floor(rectangle_begin.y));
	const Point2i end(Math::ceil(rectangle_end.x), Math::ceil(rectangle_end.y));
	RendererRD::HybridPiPLayout layout;
	// Each child owns a complete render target. Its screen-space filters already
	// handle target edges. An exact-fit crop can start on any parent pixel.
	if (RendererRD::HybridPiPLayout::create_fixed(output_size, Rect2i(begin, end - begin), 0, Size2i(1, 1), configuration.native_capacity == Size2i() ? end - begin : configuration.native_capacity, layout) != RendererRD::HybridPiPLayout::Result::OK) {
		return decline("native_capacity_does_not_cover_scope");
	}
	if (background_mode < HYBRID_BACKGROUND_DEFAULT || background_mode > HYBRID_BACKGROUND_DLSS) {
		return decline("unknown_background_reconstruction");
	}
	if (background_mode != HYBRID_BACKGROUND_DEFAULT) {
		layout.background.render_size = hybrid_half_size(layout.background.render_size);
		layout.background.allocation_size = layout.background.render_size;
	}
	background_input_size = layout.background.render_size;
	native_rect = layout.native.output_rect;
	const float scope_scale = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/native_scale", 1.0f);
	if (!layout.native.set_input_scale(scope_scale)) {
		return decline("invalid_scope_render_scale");
	}
	const float resolve_scale = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/native_resolve_scale", 1.0f);
	if (!Math::is_finite(resolve_scale) || resolve_scale < 1.0f || resolve_scale > 4.0f) {
		return decline("invalid_native_resolve_scale");
	}
	native_target_size = Size2i((Vector2(native_rect.size) * resolve_scale).round());
	const bool magnify_aperture = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/magnify_aperture", false);
	const bool lens_only = magnify_aperture && bool(ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/lens_only", false));
	if (native_target_size != native_rect.size) {
		const uint32_t max_extent = RD::get_singleton()->limit_get(RD::LIMIT_MAX_TEXTURE_SIZE_2D);
		if (uint32_t(MAX(native_target_size.x, native_target_size.y)) > max_extent) {
			return decline("native_resolve_exceeds_device_limit");
		}
		const Vector2 input = Vector2(native_target_size) * scope_scale;
		// An arbitrary input/target ratio can multiply back to e.g. 359.99997.
		layout.native.render_size = Size2i(lens_only ? input.round() : input).max(Size2i(1, 1));
		layout.native.allocation_size = layout.native.render_size;
	}
	native_input_size = layout.native.render_size;
	if (configuration.aperture.size() < 3 || configuration.aperture.size() > 16) {
		return decline("requires_aperture_polygon");
	}
	Rect2i aperture_coverage = layout.protected_rect;
	if (lens_only) {
		Vector2 center;
		for (const Vector2 &vertex : configuration.aperture) {
			center += vertex * Vector2(output_size);
		}
		center /= configuration.aperture.size();
		const Vector2 source_axis = center + configuration.source_offset * Vector2(output_size);
		if (!source_axis.is_finite() || !Rect2(native_rect).has_point(source_axis)) {
			return decline("optic_axis_outside_native_source");
		}
		const Vector2 local = source_axis - Vector2(native_rect.position);
		const Vector2 offset = local * (Vector2(native_target_size) / Vector2(native_rect.size)) - (center - Vector2(native_rect.position));
		lens_only_coverage = Rect2i(native_rect.position - Vector2i(offset.round()), native_target_size);
		aperture_coverage = lens_only_coverage;
	}
	real_t aperture_area = 0;
	for (int vertex = 0; vertex < configuration.aperture.size(); vertex++) {
		const Vector2 &point = configuration.aperture[vertex];
		const Vector2 pixel = point * Vector2(output_size);
		if (!pixel.is_finite()) {
			return decline("aperture_contains_non_finite_coordinates");
		}
		aperture_area += point.cross(configuration.aperture[(vertex + 1) % configuration.aperture.size()]);
		for (int axis = 0; axis < 2; axis++) {
			const real_t visible = CLAMP(pixel[axis], real_t(0), real_t(output_size[axis]));
			if (visible < aperture_coverage.position[axis] || visible > aperture_coverage.get_end()[axis]) {
				return decline("scope_rectangle_does_not_cover_aperture");
			}
		}
	}
	if (!Math::is_finite(aperture_area) || Math::abs(aperture_area) <= real_t(1e-12)) {
		return decline("aperture_has_no_area");
	}
#ifdef RB_SCOPE_AMD_GI_BATCH
	if (!hybrid_gi) {
		hybrid_gi = memnew(RendererRD::AMDGI(true));
	}
#endif
	if (!hybrid_compositor) {
		hybrid_compositor = memnew(RendererRD::HybridPiP);
	}
	if (!hybrid_compositor->is_valid()) {
		return decline("composition_pipeline_unavailable");
	}
#ifdef RB_SCOPE_AMD_GI_BATCH
	hybrid_gi->prepare_scene_material_pipelines(*rtgi_scene, false);
	if (!hybrid_gi->has_material_pipelines(*rtgi_scene)) {
		return decline("regional_material_pipelines_preparing", true);
	}
#endif
	Ref<HybridPiPData> owner;
	if (parent->has_custom_data(SNAME("hybrid_pip"))) {
		owner = parent->get_custom_data(SNAME("hybrid_pip"));
	} else {
		owner.instantiate();
		parent->set_custom_data(SNAME("hybrid_pip"), owner);
	}
	struct BorrowedFrameCleanup {
		HybridPiPData *owner;
		~BorrowedFrameCleanup() { owner->clear_borrowed_frame(); }
	} cleanup{ owner.ptr() };
	const int native_aa = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/native_aa", int(HYBRID_AA_OFF));
	if (native_aa < HYBRID_AA_OFF || native_aa > HYBRID_AA_DLAA) {
		return decline("unknown_native_aa_mode");
	}
	if (native_aa == HYBRID_AA_DLAA || background_mode == HYBRID_BACKGROUND_DLSS) {
#ifdef STREAMLINE_ENABLED
		if (!RendererRD::DLSSEffect::is_available()) {
			return decline(background_mode == HYBRID_BACKGROUND_DLSS ? "background_dlss_unavailable" : "native_dlaa_unavailable");
		}
		// The reconstructed dimensions define optic magnification. Let the SDK
		// constrain only the raster workload, never the crop or aperture.
		if (background_mode == HYBRID_BACKGROUND_DLSS) {
			background_input_size = owner->background_dlss.resolve(hybrid_half_size(output_size), background_input_size);
			layout.background.render_size = layout.background.allocation_size = background_input_size;
		}
		if (native_aa == HYBRID_AA_DLAA) {
			native_input_size = owner->lens_dlss.resolve(native_target_size, native_input_size);
			layout.native.render_size = layout.native.allocation_size = native_input_size;
		}
#else
		return decline(background_mode == HYBRID_BACKGROUND_DLSS ? "background_dlss_unavailable" : "native_dlaa_unavailable");
#endif
	}
	if ((native_target_size != native_rect.size || lens_only) && native_aa != HYBRID_AA_DLAA) {
		return decline("larger_native_resolve_requires_dlss");
	}
	if (!_prepare_hybrid_resources(p_render_data, *owner.ptr(), layout, native_target_size, native_aa, background_mode)) {
		return decline("regional_resources_preparing_or_failed", true);
	}
	owner->aperture.resize(configuration.aperture.size());
	for (int i = 0; i < owner->aperture.size(); i++) {
		owner->aperture.write[i] = configuration.aperture[i];
	}
	const uint64_t frame = RSG::rasterizer->get_frame_number();
	// Even an initially active request first completes uniform rendering and
	// inactive-region preparation, so either subsequent mode has warm resources.
	const bool active = configuration.active && owner->screen_effects_warmed && !owner->recovering;
	bool extend_housing = false;
#ifdef STREAMLINE_ENABLED
	extend_housing = lens_only && frame_generation_requested && dlss_effect->supports_optic_overlay() && bool(GLOBAL_GET("rendering/streamline/hud_mask"));
#endif
	if (configuration.mask_lens.is_empty()) {
		owner->mask.clear();
	} else if (configuration.active) {
		// Also prime the raster pipeline during the initial uniform warm-up.
		RENDER_TIMESTAMP("HybridPiP lens visibility");
		if (!owner->mask.draw(configuration, p_render_data->scene_data->cam_projection, output_size, aperture_coverage, extend_housing, mask_rect)) {
			WARN_PRINT_ONCE("HybridPiP lens visibility unavailable. Using the aperture polygon.");
		}
	}
	const bool uniform_history = !p_render_data->scene_data->reset_camera_history && owner->last_frame[0] != 0 && owner->last_frame[0] + 1 == frame;
	const bool background_history = !p_render_data->scene_data->reset_camera_history && owner->last_frame[1] != 0 && owner->last_frame[1] + 1 == frame;
	const bool native_history = !p_render_data->scene_data->reset_camera_history && owner->last_frame[2] != 0 && owner->last_frame[2] + 1 == frame;
	_hybrid_region_data(p_render_data, *owner.ptr(), 0, layout.background, background_history ? owner->previous_layout.background : layout.background);
	_hybrid_region_data(p_render_data, *owner.ptr(), 1, layout.native, native_history ? owner->previous_layout.native : layout.native);
	if (background_mode == HYBRID_BACKGROUND_DLSS) {
		const float ratio = float(owner->regions[0]->get_target_size().x) / background_input_size.x;
		set_region_jitter(owner->scene_data[0], background_input_size, frame, uint32_t(8.0f * ratio * ratio), background_history);
	}
	if (native_aa >= HYBRID_AA_TAA) {
		const float ratio = float(native_target_size.x) / native_input_size.x;
		const uint32_t phases = native_aa == HYBRID_AA_TAA ? 16 : uint32_t(8.0f * ratio * ratio);
		set_region_jitter(owner->scene_data[1], layout.native.render_size, frame, phases, native_history);
	}
	Ref<RenderBufferDataForwardClustered> parent_forward = parent->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
	bool parent_motion = parent->get_use_taa();
#ifdef STREAMLINE_ENABLED
	parent_motion |= frame_generation_requested;
#endif
	if (parent_forward.is_null() || _hybrid_depth_fb(parent_forward, parent_motion).is_null()) {
		return decline("uniform_geometry_buffers_unavailable");
	}
#ifdef RB_SCOPE_AMD_GI_BATCH
	RendererRD::AMDGI::RegionInput uniform;
	uniform.buffers = parent;
	uniform.normals = parent_forward->get_normal_roughness();
	uniform.projection = p_render_data->scene_data->get_cam_projection();
	uniform.history_generation = configuration.preparation_generation;
	uniform.reset_history = !uniform_history;
	RendererRD::AMDGI::RegionInput regions[2];
	for (uint32_t i = 0; i < 2; i++) {
		Ref<RenderBufferDataForwardClustered> forward = owner->regions[i]->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
		const RendererRD::HybridPiPRegion &region = i == 0 ? layout.background : layout.native;
		regions[i].buffers = owner->regions[i];
		regions[i].normals = forward->get_normal_roughness();
		regions[i].projection = owner->scene_data[i].get_cam_projection();
		regions[i].parent_uv_rect = Rect2(Vector2(region.output_rect.position) / Vector2(output_size), Vector2(region.output_rect.size) / Vector2(output_size));
		regions[i].history_generation = configuration.preparation_generation;
		regions[i].reset_history = !(i == 0 ? background_history : native_history);
	}
	RendererRD::AMDGI::LogicalView logical;
	logical.output_size = output_size;
	logical.projection = p_render_data->scene_data->get_cam_projection();
	logical.camera = p_render_data->scene_data->get_cam_transform();
	logical.exposure = p_render_data->camera_attributes.is_valid() ? RSG::camera_attributes->camera_attributes_get_exposure_normalization_factor(p_render_data->camera_attributes) : 1.0f;
	RendererRD::AMDGI::Environment gi_environment = _get_gi_environment(p_render_data, parent, logical.exposure);
	if (!hybrid_gi->prepare_regions(*rtgi_scene, parent, uniform, regions, 2, logical, gi_environment)) {
		return decline("regional_gi_resources_preparing_or_failed", true);
	}
#endif
	if (!owner->screen_effects_warmed) {
		// Preparation initializes these inactive surfaces to empty depth. Warm
		// their allocations/bindings before advertising ADS readiness, without
		// reading the live scene or advancing the GI cache a second time.
		const bool use_ssao = p_render_data->environment.is_valid() && environment_get_ssao_enabled(p_render_data->environment);
		for (uint32_t i = 0; i < 2; i++) {
			Ref<RenderBufferDataForwardClustered> forward = owner->regions[i]->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
			const PreOpaqueView view{ owner->regions[i], forward };
			const RID normal = forward->get_normal_roughness();
			_pre_opaque_render_screen_effects(&owner->render_data[i], view, use_ssao, false, false, false, &normal);
			if (global_surface_data.sss_used) {
				forward->ensure_specular();
				_process_sss(owner->regions[i], owner->scene_data[i].cam_projection);
			}
			if (owner->regions[i]->get_use_taa()) {
				taa->process(owner->regions[i], owner->regions[i]->get_base_data_format(), p_render_data->scene_data->z_near, p_render_data->scene_data->z_far, true, i == 0 ? layout.background.render_size : output_size);
			}
		}
	}
	owner->prepared = true;
	ScenePassContext contexts[2];
	RenderDataRD *active_data[2] = { active ? &owner->render_data[0] : p_render_data, &owner->render_data[1] };
	const uint32_t active_count = active ? 2 : 1;
	const bool split_motion = !active || (background_mode == HYBRID_BACKGROUND_DLSS && native_aa >= HYBRID_AA_FSR2_NATIVE);
	int visible_before[RSE::VIEWPORT_RENDER_INFO_MAX] = {};
	if (active && p_render_data->render_info) {
		for (uint32_t i = 0; i < RSE::VIEWPORT_RENDER_INFO_MAX; i++) {
			visible_before[i] = p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][i];
		}
	}
	for (uint32_t i = 0; i < active_count; i++) {
		if (!_prepare_scene_depth(active_data[i], p_default_bg_color, contexts[i], i > 0, active ? parent : Ref<RenderSceneBuffersRD>(), split_motion)) {
			return decline("regional_depth_preparation_failed");
		}
		contexts[i].reset_history |= active ? !(i == 0 ? background_history : native_history) : !uniform_history;
		if (active) {
			contexts[i].scope_attempt = configuration.attempt;
			contexts[i].scope_region = i == 0 ? HybridPiPAttempt::BACKGROUND : HybridPiPAttempt::LENS;
		}
	}
	if (!owner->screen_effects_warmed && !active && (contexts[0].draw_sky || contexts[0].draw_sky_fog_only)) {
		// A sky shader may own half/quarter-resolution passes. Allocate and warm
		// those per-region targets during the initial uniform frame, not first
		// ADS. update_res_buffers does nothing for skies without those passes.
		for (uint32_t i = 0; i < 2; i++) {
			sky.setup_sky(&owner->render_data[i], owner->regions[i]->get_internal_size());
			sky.update_res_buffers(owner->regions[i], p_render_data->environment, time, contexts[0].sky_luminance_multiplier, contexts[0].sky_brightness_multiplier);
		}
		// SkyRD camera/screen scratch is shared. The pending uniform color pass
		// expects the parent setup performed by its depth/preparation stage.
		sky.setup_sky(p_render_data, contexts[0].screen_size);
	}
	if (active && p_render_data->render_info) {
		// Instance upload/list construction is shared, but both raster passes draw
		// those objects. Keep existing viewport accounting honest about that work.
		for (uint32_t i = 0; i < RSE::VIEWPORT_RENDER_INFO_MAX; i++) {
			int &value = p_render_data->render_info->info[RSE::VIEWPORT_RENDER_INFO_TYPE_VISIBLE][i];
			value += value - visible_before[i];
		}
	}
	p_render_data->cluster_buffer = current_cluster_builder->get_cluster_buffer();
	p_render_data->cluster_size = current_cluster_builder->get_cluster_size();
	p_render_data->cluster_max_elements = current_cluster_builder->get_max_cluster_elements();
	PreOpaqueView parent_view{ parent, parent_forward };
	const RID parent_normal = parent_forward->get_normal_roughness();
	_pre_opaque_render_shadow_maps(p_render_data, parent_view, false, &parent_normal, nullptr);
	PreOpaqueView views[2];
	for (uint32_t i = 0; i < active_count; i++) {
		views[i] = { contexts[i].rb, contexts[i].rb_data };
		const RID normal = contexts[i].rb_data->get_normal_roughness();
		_pre_opaque_render_screen_effects(active_data[i], views[i], contexts[i].using_ssao, false, false, false, &normal);
	}
#ifdef RB_TEX_SSCS_CASTER
	p_render_data->collect_contact_shadows = contexts[0].using_sscs && ss_effects;
#endif
	_pre_opaque_prepare_lighting(p_render_data, parent_view);
#ifdef RB_SCOPE_RT_SHADOWS
	RendererRD::RTShadows::PreparedFrame shadow_frame;
	const bool shadow_prepared = rt_shadows && rt_shadows->prepare_frame(RendererRD::LightStorage::get_singleton()->get_rt_lights(), uint32_t(frame), shadow_frame);
#endif
	for (uint32_t i = 0; i < active_count; i++) {
		active_data[i]->directional_light_count = p_render_data->directional_light_count;
		active_data[i]->directional_light_soft_shadows = p_render_data->directional_light_soft_shadows;
#ifdef RB_SCOPE_RT_SHADOWS
		_pre_opaque_render_rt_shadows(active_data[i], views[i].buffers, views[i].forward_buffers, shadow_prepared ? &shadow_frame : nullptr, !contexts[i].reset_history);
#endif
	}
	if (!owner->screen_effects_warmed && !active) {
		for (uint32_t i = 0; i < 2; i++) {
#ifdef RB_SCOPE_RT_SHADOWS
			Ref<RenderBufferDataForwardClustered> forward = owner->regions[i]->get_custom_data(RB_SCOPE_FORWARD_CLUSTERED);
			const PreOpaqueView view{ owner->regions[i], forward };
			_pre_opaque_render_rt_shadows(&owner->render_data[i], view.buffers, view.forward_buffers, shadow_prepared ? &shadow_frame : nullptr, false);
#endif
			_pre_opaque_contact_region(&owner->render_data[i], p_render_data, contexts[0].using_sscs);
		}
	}
	owner->screen_effects_warmed = true;
#ifdef RB_SCOPE_AMD_GI_BATCH
	gi_environment = _get_gi_environment(p_render_data, parent, logical.exposure);
	RENDER_TIMESTAMP("AMD GI Regional Batch");
	const bool rendered = hybrid_gi->render_regions(*rtgi_scene, parent, active ? regions : &uniform, active_count, logical, gi_environment);
	Dictionary preparation = hybrid_gi->get_preparation_status(*rtgi_scene);
	preparation["ready"] = bool(preparation["ready"]) && rendered;
	preparation["rendered_frame"] = frame;
	parent->set_amd_gi_preparation_status(preparation);
#endif
	ScenePassContext presentation;
	presentation.rb = parent;
	presentation.rb_data = parent_forward;
	auto present_after_failure = [&](const String &p_reason) {
		// GI may already have advanced the shared cache. Never invoke the native
		// renderer again in this frame and advance it a second time.
		for (uint64_t &last : owner->last_frame) {
			last = 0;
		}
		owner->recovering = true;
#ifdef STREAMLINE_ENABLED
		// The held image does not describe this frame's geometry.
		frame_generation_requested = false;
#endif
		if (!owner->produced_parent) {
			RD::get_singleton()->texture_clear(parent->get_internal_texture(), Color(0, 0, 0, 1), 0, 1, 0, 1);
		}
		decline(p_reason);
		_render_scene_present(p_render_data, presentation);
		return true;
	};
#ifdef RB_SCOPE_AMD_GI_BATCH
	if (!rendered) {
		return present_after_failure("regional_gi_failed_uniform_recovery_pending");
	}
#endif
	for (uint32_t i = 0; i < active_count; i++) {
		_pre_opaque_contact_region(active_data[i], p_render_data, contexts[i].using_sscs);
	}
	for (uint32_t i = 0; i < active_count; i++) {
		_render_scene_color(active_data[i], p_default_bg_color, contexts[i]);
	}
	if (active) {
		RendererRD::HybridPiP::Inputs inputs;
		inputs.background_color = owner->regions[0]->get_internal_texture();
		const Ref<RenderSceneBuffersRD> &background = owner->regions[0];
		if (background_mode == HYBRID_BACKGROUND_DLSS) {
			inputs.background_color = background->get_upscaled_texture();
		} else if (background_mode == HYBRID_BACKGROUND_BILINEAR) {
			background->ensure_upscaled();
			const RID target = background->get_upscaled_texture();
			copy_effects->copy_to_fb_rect(inputs.background_color, FramebufferCacheRD::get_singleton()->get_cache(target), Rect2i(Point2i(), background->get_target_size()));
			inputs.background_color = target;
		} else if (ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/background_fxaa", false)) {
			const RID filtered = parent->create_texture(SNAME("hybrid_pip"), SNAME("background_fxaa"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT, RD::TEXTURE_SAMPLES_1, layout.background.render_size);
			const float exposure = p_render_data->environment.is_valid() ? environment_get_exposure(p_render_data->environment) : 1.0f;
			if (!hybrid_compositor->filter_fxaa(inputs.background_color, filtered, layout.background.render_size, exposure * parent->get_luminance_multiplier())) {
				return present_after_failure("background_fxaa_failed");
			}
			inputs.background_color = filtered;
			background_fxaa_applied = true;
		}
		inputs.background_depth = owner->regions[0]->get_depth_texture();
		inputs.native_color = owner->regions[1]->get_internal_texture();
		if (native_aa >= HYBRID_AA_TAA) {
			if (native_aa != HYBRID_AA_TAA) {
				inputs.native_color = owner->regions[1]->get_upscaled_texture();
			}
			native_aa_applied = native_aa;
		}
		if (native_aa == RSE::VIEWPORT_SCREEN_SPACE_AA_FXAA || native_aa == RSE::VIEWPORT_SCREEN_SPACE_AA_SMAA) {
			const Ref<RenderSceneBuffersRD> &native_buffers = owner->regions[1];
			const RID filtered = native_buffers->create_texture(SNAME("hybrid_pip"), SNAME("native_aa"), RD::DATA_FORMAT_R16G16B16A16_SFLOAT, RD::TEXTURE_USAGE_SAMPLING_BIT | RD::TEXTURE_USAGE_STORAGE_BIT | RD::TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
			if (native_aa == RSE::VIEWPORT_SCREEN_SPACE_AA_FXAA) {
				const float exposure = p_render_data->environment.is_valid() ? environment_get_exposure(p_render_data->environment) : 1.0f;
				if (!hybrid_compositor->filter_fxaa(inputs.native_color, filtered, layout.native.render_size, exposure * parent->get_luminance_multiplier())) {
					return present_after_failure("native_fxaa_failed");
				}
			} else {
				const RID framebuffer = FramebufferCacheRD::get_singleton()->get_cache(filtered);
				if (!smaa || framebuffer.is_null()) {
					return present_after_failure("native_smaa_unavailable");
				}
				smaa->process(native_buffers, inputs.native_color, framebuffer, false);
			}
			inputs.native_color = filtered;
			native_aa_applied = native_aa;
		}
		inputs.native_depth = owner->regions[1]->get_depth_texture();
		inputs.background_color_size = background->get_target_size();
		inputs.background_depth_size = layout.background.render_size;
		inputs.native_depth_size = layout.native.render_size;
		inputs.native_color_size = native_aa >= HYBRID_AA_FSR2_NATIVE ? native_target_size : layout.native.render_size;
		if (native_aa < HYBRID_AA_FSR2_NATIVE && native_input_size != native_rect.size && bool(ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/native_fsr1", false))) {
			const Ref<RenderSceneBuffersRD> &buffers = owner->regions[1];
			buffers->ensure_upscaled();
			fsr->process(buffers, inputs.native_color, buffers->get_upscaled_texture());
			inputs.native_color = buffers->get_upscaled_texture();
			inputs.native_color_size = native_rect.size;
		}
		RendererRD::HybridPiP::Settings settings;
		settings.blur_enabled = configuration.blur_enabled;
		if (mask_rect.has_area()) {
			settings.visibility = owner->mask.texture();
			settings.visibility_rect = mask_rect;
		}
		if (native_target_size != native_rect.size || lens_only || (mask_rect.has_area() && magnify_aperture)) {
			settings.magnify_aperture = magnify_aperture;
			settings.lens_only_coverage = lens_only_coverage;
			settings.eye_box = configuration.eye_box;
#ifdef TOOLS_ENABLED
			settings.preview_resolve = ProjectSettings::get_singleton()->get_setting("rendering/hybrid_pip/preview_resolve", false);
#endif
		}
		if (!hybrid_compositor->render(owner->compositor, inputs, owner->outputs, layout, p_render_data->scene_data->get_cam_projection().inverse(), owner->aperture, settings)) {
			return present_after_failure("regional_composition_failed_uniform_recovery_pending");
		}
#ifdef STREAMLINE_ENABLED
		if (extend_housing && mask_rect.has_area()) {
			frame_generation_guides.optic_source = inputs.native_color;
			frame_generation_guides.optic_size = inputs.native_color_size;
			frame_generation_guides.optic.source_origin = lens_only_coverage.position;
			frame_generation_guides.optic.mask = settings.visibility;
			frame_generation_guides.optic.mask_origin = mask_rect.position;
		}
#endif
		owner->last_frame[1] = owner->last_frame[2] = frame;
		owner->previous_layout = layout;
		owner->produced_parent = true;
	} else {
		owner->last_frame[0] = frame;
		owner->recovering = false;
		owner->produced_parent = true;
	}
	// Tone mapping determines whether a matching HUD-less continuation is
	// available. Resolve guides afterwards, before the final FG capture.
	_render_scene_present(p_render_data, presentation);
#ifdef STREAMLINE_ENABLED
	if (frame_generation_requested) {
		RendererRD::HybridPiP::GuideSource sources[2];
		for (uint32_t i = 0; i < active_count; i++) {
			const Ref<RenderSceneBuffersRD> &buffers = contexts[i].rb;
			sources[i].size = buffers->get_internal_size();
			sources[i].depth = buffers->get_depth_texture(0);
			if (buffers->has_velocity_buffer(false)) {
				sources[i].motion = buffers->get_velocity_buffer(false, 0);
			}
			sources[i].jitter_pixels = active_data[i]->scene_data->taa_jitter * Vector2(sources[i].size) * 0.5f;
		}
		frame_generation_guides.regional = active;
		frame_generation_guides.reset = active ? (contexts[0].reset_history || contexts[1].reset_history) : contexts[0].reset_history;
		frame_generation_guides.reset |= active && (owner->last_mask_revision != configuration.mask_revision || owner->last_geometry_mask != mask_rect.has_area());
		// The initial uniform frame primes this same dispatch. A failure may
		// suppress interpolation, but never the already rendered scope image.
		RENDER_TIMESTAMP("HybridPiP FG guides");
		if (!hybrid_compositor->compose_guides(owner->compositor, sources[0], active ? &sources[1] : nullptr,
					frame_generation_owner->get_internal_size(), frame_generation_guides.reset, frame_generation_guides.optic.color.is_valid(),
					frame_generation_guides.depth, frame_generation_guides.velocity)) {
			frame_generation_requested = false;
			WARN_PRINT_ONCE("HybridPiP: unavailable depth or motion guides, skipping frame generation.");
		}
	}
#endif
	owner->last_mask_revision = configuration.mask_revision;
	owner->last_geometry_mask = mask_rect.has_area();
	status(true, active, "ready");
	return true;
}

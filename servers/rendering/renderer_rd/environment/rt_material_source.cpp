/**************************************************************************/
/*  rt_material_source.cpp                                                */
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

#include "rt_material_source.h"

#include "amd_gi_texture_budget.h"
#include "core/config/project_settings.h"
#include "core/os/os.h"
#include "core/templates/safe_refcount.h"
#include "servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.h"
#include "servers/rendering/renderer_rd/renderer_compositor_rd.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/rendering_server.h"

using namespace RendererRD;

static SafeNumeric<uint64_t> material_source_epoch;

RaytracingMaterialSource::RaytracingMaterialSource() :
		epoch(material_source_epoch.increment()) {
}

String RaytracingMaterialSource::texture_expression(void *p_context, const StringName &p_name, const String &p_index) {
	const TextureContext &context = *static_cast<TextureContext *>(p_context);
	ERR_FAIL_COND_V(!context.arrays.has(p_name), String());
	String index = itos(context.offsets[p_name]) + "u";
	if (!p_index.is_empty()) {
		index += " + uint(" + p_index + ")";
	}
	return context.arrays[p_name] + "[nonuniformEXT(GISourceIndices(gi_source_context.texture_address).data[" + index + "])]";
}

Error RaytracingMaterialSource::compile(const ShaderCompiler &p_native_compiler, const SpatialShader &p_shader, uint32_t p_id, Shader &r_shader) {
	ShaderCompiler::DefaultIdentifierActions defaults = p_native_compiler.get_default_actions();
	const String prefix = "rtm" + itos(p_id) + "_";
	const String uniform_type = "RTM" + itos(p_id) + "Uniforms";
	defaults.identifier_prefix = prefix;
	defaults.shared_stage_globals = true;
	defaults.private_varyings = true;
	defaults.base_uniform_string = uniform_type + "(gi_source_context.uniform_address).";
	defaults.global_buffer_array_variable = "gi_global_uniforms.data";
	defaults.instance_uniform_index_variable = "gi_source_context.info.z";
	defaults.check_multiview_samplers = false;
	defaults.renames["INSTANCE_ID"] = "int(gi_source_context.info.y)";
	defaults.renames["VERTEX_ID"] = "int(gi_source_vertex_index)";
	defaults.renames["TIME"] = "gi_source_frame.time";
	defaults.renames["EXPOSURE"] = "gi_source_frame.exposure";
	defaults.renames["MAIN_CAM_INV_VIEW_MATRIX"] = "inv_view_matrix";
	defaults.renames["IN_SHADOW_PASS"] = "false";
	defaults.renames["CAMERA_VISIBLE_LAYERS"] = "gi_source_frame.layer_mask";
	defaults.renames["OUTPUT_IS_SRGB"] = "false";
	defaults.renames["CLIP_SPACE_FAR"] = "0.0";
	defaults.renames["FRAGCOORD"] = "gi_source_fragcoord";
	// Raster coordinate helpers depend on the Forward+ scene UBO. Ray-hit
	// material evaluation supplies its own screen coordinates in compute shaders.
	defaults.renames["SCREEN_UV"] = "screen_uv";
	defaults.renames["FRONT_FACING"] = "gi_source_front_face";
	defaults.renames["DEPTH"] = "gi_source_depth";
	// 4.8's raster feedback output is writable in a material. Keep the same
	// per-invocation value without emitting screen feedback from secondary rays.
	if (defaults.renames.has("STREAMING_LOD")) {
		defaults.renames["STREAMING_LOD"] = "gi_source_streaming_lod";
	}
	defaults.renames["IS_MULTIVIEW"] = "false";
	defaults.renames["VIEW_INDEX"] = "0";
	// There are no raster derivatives at a secondary hit. Ordinary implicit
	// samples use the caller's explicit reference texture/cone LOD; explicit
	// textureLod/textureGrad calls remain authored shader operations.
	defaults.implicit_texture_lod = "gi_source_lod";
	defaults.texture_coordinate_inputs["UV"] = "gi_source_triangle_uv[$CORNER]";
	defaults.texture_coordinate_inputs["UV2"] = "gi_source_triangle_uv2[$CORNER]";
	defaults.texture_coordinate_varying_prefix = "gi_source_corner_";
	defaults.implicit_texture_lod_expression = [](ShaderLanguage::DataType p_type, const String &p_sampler, const String &p_coordinate) -> String {
		if (p_type == ShaderLanguage::TYPE_SAMPLER2D || p_type == ShaderLanguage::TYPE_ISAMPLER2D || p_type == ShaderLanguage::TYPE_USAMPLER2D) {
			if (!p_coordinate.is_empty() && p_coordinate != "gi_source_triangle_uv[$CORNER]") {
				return "gi_source_mapped_texture_lod(vec2(textureSize(" + p_sampler + ", 0)), " + p_coordinate.replace("$CORNER", "0") + ", " + p_coordinate.replace("$CORNER", "1") + ", " + p_coordinate.replace("$CORNER", "2") + ")";
			}
			return "gi_source_texture_lod(vec2(textureSize(" + p_sampler + ", 0)))";
		}
		return "gi_source_lod";
	};
	defaults.discard_code = "gi_source_discarded = true;";
	TextureContext context;
	uint32_t texture_count = 0;
	for (const ShaderCompiler::GeneratedCode::Texture &texture : p_shader.texture_uniforms) {
		context.arrays[texture.name] = "gi_source_" + ShaderLanguage::get_datatype_name(texture.type);
		context.offsets[texture.name] = texture_count;
		texture_count += MAX(texture.array_size, 1);
	}
	defaults.texture_uniform_expression = texture_expression;
	defaults.texture_uniform_userdata = &context;
	ShaderCompiler compiler;
	compiler.initialize(defaults);
	ShaderCompiler::IdentifierActions actions;
	actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
	actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
	bool uses_derivatives = false;
	for (const char *name : { "dFdx", "dFdy", "fwidth", "dFdxCoarse", "dFdyCoarse", "fwidthCoarse", "dFdxFine", "dFdyFine", "fwidthFine", "textureQueryLod" }) {
		actions.usage_flag_pointers[name] = &uses_derivatives;
	}
	HashMap<StringName, ShaderLanguage::ShaderNode::Uniform> uniforms;
	actions.uniforms = &uniforms;
	ShaderCompiler::GeneratedCode generated;
	Error error = compiler.compile(RSE::SHADER_SPATIAL, p_shader.code, &actions, p_shader.path, generated);
	ERR_FAIL_COND_V(error != OK, error);
	if (uses_derivatives) {
		WARN_PRINT_ONCE(vformat("AMD GI source shader requires raster derivatives (%s); its surfaces are omitted from transport.", p_shader.path));
		return ERR_UNAVAILABLE;
	}
	ERR_FAIL_COND_V_MSG(generated.uniform_total_size != p_shader.ubo_size || generated.uniform_offsets != p_shader.ubo_offsets, ERR_BUG, "RT source-material uniforms must match the native material buffer layout.");
	// The generated index buffer follows raster sampler order, including
	// arrays and globals. Check once per shader before publishing its ID.
	ERR_FAIL_COND_V_MSG(generated.texture_uniforms.size() != p_shader.texture_uniforms.size(), ERR_BUG, "AMD GI sampler count differs from the native shader.");
	for (int i = 0; i < generated.texture_uniforms.size(); i++) {
		const auto &hit = generated.texture_uniforms[i];
		const auto &native = p_shader.texture_uniforms[i];
		ERR_FAIL_COND_V_MSG(hit.name != native.name || hit.type != native.type || hit.array_size != native.array_size || hit.global != native.global || hit.use_color != native.use_color || hit.hint != native.hint || hit.filter != native.filter || hit.repeat != native.repeat, ERR_BUG, "AMD GI sampler layout differs from the native shader.");
	}
	if (p_shader.uses_emission && generated.has_unqualified_texture_coordinates) {
		WARN_PRINT(vformat("AMD GI emitter shader '%s' contains implicit texture reads outside the supported 2D affine mapping subset; the existing fallback is retained and filtering for those reads is not qualified. Explicit textureLod/textureGrad reads remain authored.", p_shader.path));
	}

	String source;
	if (generated.uniform_total_size != 0) {
		source += "layout(buffer_reference, std140, buffer_reference_align=16) readonly buffer " + uniform_type + " {\n" + generated.uniforms + "};\n";
	}
	for (const auto &varying : generated.private_varyings) {
		if (varying.array_size == 0) {
			source += ShaderLanguage::get_datatype_name(varying.type) + " gi_source_corner_" + varying.name + "[3];\n";
		}
	}
	source += generated.stage_globals[ShaderCompiler::STAGE_VERTEX];
	for (const char *stage : { "vertex", "fragment" }) {
		source += "void " + prefix + stage + "() {\n";
		if (generated.code.has(stage)) {
			source += generated.code[stage];
		}
		source += "}\n";
	}
	source += "GISourceMaterial " + prefix + "evaluate(uint instance, uint primitive, vec2 barycentrics, bool front_face) {\n";
	for (const auto &varying : generated.private_varyings) {
		source += ShaderLanguage::get_datatype_name(varying.type) + " accumulated_" + varying.name;
		if (varying.array_size > 0) {
			source += "[" + itos(varying.array_size) + "]";
		}
		source += ";\n";
	}
	source += "GIVertex interpolated;\nvec2 triangle_uv[3];\n";
	source += "uvec3 indices = gi_triangle_indices(instance, primitive);\n";
	source += "vec3 weights = vec3(1.0-barycentrics.x-barycentrics.y, barycentrics);\n";
	source += "gi_source_begin(instance, front_face);\n";
	// Vertex texture reads have no raster footprint. Do not let a previous
	// triangle's emitter area, or the fragment cone LOD, leak into them.
	source += "bool emitter_filtered=gi_source_filtered;\nfloat fragment_lod=gi_source_lod;\ngi_source_filtered=false;\ngi_source_lod=0.0;\n";
	source += "for (uint corner=0u; corner<3u; corner++) {\n";
	source += "gi_source_vertex_begin(instance, indices[corner]);\n";
	// Capsaicin's light builder packs each emitter UV into half2 before
	// proposal/target interpolation. Ordinary material hits keep source UVs.
	source += prefix + "vertex();\nif (emitter_filtered) uv_interp = unpackHalf2x16(packHalf2x16(uv_interp));\ntriangle_uv[corner] = uv_interp;\n";
	source += "gi_source_triangle_uv[corner]=uv_interp;\ngi_source_triangle_uv2[corner]=uv2_interp;\n";
	source += "gi_source_vertex_accumulate(interpolated, weights[corner], corner==0u);\n";
	for (const auto &varying : generated.private_varyings) {
		if (varying.array_size == 0) {
			source += "gi_source_corner_" + varying.name + "[corner] = " + varying.name + ";\n";
		}
		for (int i = 0; i < MAX(varying.array_size, 1); i++) {
			String element = varying.name + (varying.array_size > 0 ? "[" + itos(i) + "]" : String());
			if (varying.flat) {
				source += "if (corner==0u) accumulated_" + element + " = " + element + ";\n";
			} else {
				source += "if (corner==0u) accumulated_" + element + " = " + element + " * weights[corner]; else accumulated_" + element + " += " + element + " * weights[corner];\n";
			}
		}
	}
	source += "}\n";
	source += "vec2 edge_uv0=triangle_uv[1]-triangle_uv[0], edge_uv1=triangle_uv[2]-triangle_uv[0];\ngi_source_uv_area=abs(edge_uv0.x*edge_uv1.y-edge_uv1.x*edge_uv0.y);\ngi_source_filtered=emitter_filtered;\ngi_source_lod=fragment_lod;\ngi_source_fragment_begin(interpolated);\n";
	for (const auto &varying : generated.private_varyings) {
		source += varying.name + " = accumulated_" + varying.name + ";\n";
	}
	source += prefix + "fragment();\n";
	source += "return gi_source_fragment_end(" + String(p_shader.uses_normal_map ? "true" : "false") + ");\n}\n";
	r_shader.id = p_id;
	r_shader.source = source;
	r_shader.textures = generated.texture_uniforms;
	r_shader.texture_count = texture_count;
	return OK;
}

void RaytracingMaterialSource::begin_frame() {
	frame++;
	context_cursor = 0;
	prepared_calls = 0;
	prepared_hits = 0;
	prepared_unique = 0;
	for (TextureArray &array : texture_arrays) {
		array.textures.clear();
		array.indices.clear();
	}
	MaterialStorage::get_singleton()->_update_queued_materials();
}

int RaytracingMaterialSource::texture_array(ShaderLanguage::DataType p_type, RID p_fallback) {
	for (int i = 0; i < texture_arrays.size(); i++) {
		if (texture_arrays[i].type == p_type) {
			return i;
		}
	}
	TextureArray array;
	array.type = p_type;
	array.fallback = p_fallback;
	texture_arrays.push_back(array);
	texture_arrays.sort();
	shader_revision++;
	for (int i = 0; i < texture_arrays.size(); i++) {
		if (texture_arrays[i].type == p_type) {
			return i;
		}
	}
	ERR_FAIL_V(-1);
}

bool RaytracingMaterialSource::update_buffer(RID &r_buffer, Vector<uint8_t> &r_previous, const Vector<uint8_t> &p_bytes) {
	if (r_buffer.is_valid() && r_previous == p_bytes) {
		return true;
	}
	RD *rd = RD::get_singleton();
	if (r_buffer.is_null() || r_previous.size() != p_bytes.size()) {
		if (r_buffer.is_valid()) {
			rd->free_rid(r_buffer);
		}
		r_buffer = rd->storage_buffer_create(MAX(p_bytes.size(), 16), {}, 0, RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT);
	}
	ERR_FAIL_COND_V(r_buffer.is_null(), false);
	if (!p_bytes.is_empty()) {
		ERR_FAIL_COND_V(rd->buffer_update(r_buffer, 0, p_bytes.size(), p_bytes.ptr()) != OK, false);
	}
	r_previous = p_bytes;
	return true;
}

Error RaytracingMaterialSource::prepare_surface(RID p_material, RID p_mesh, uint32_t p_surface, Context &r_context) {
	static const bool disabled = !OS::get_singleton()->get_environment("GODOT_AMD_GI_DISABLE_PREPARED_CONTEXTS").is_empty();
	static const bool validate = !OS::get_singleton()->get_environment("GODOT_AMD_GI_VALIDATE_SCENE_CACHE").is_empty();
	static const bool trace = !OS::get_singleton()->get_environment("GODOT_AMD_GI_TRACE_PREPARED_CONTEXTS").is_empty();
	if (disabled) {
		return prepare_surface_uncached(p_material, p_mesh, p_surface, r_context);
	}
	if (trace) {
		prepared_calls++;
	}
	const PreparedSurfaceKey key{ p_material, p_mesh, p_surface };
	const PreparedSurface *prepared = prepared_surfaces.getptr(key);
	if (prepared && prepared->frame == frame) {
		if (validate) {
			Context reference;
			Error error = prepare_surface_uncached(p_material, p_mesh, p_surface, reference);
			ERR_FAIL_COND_V(error != OK, error);
			ERR_FAIL_COND_V_MSG(memcmp(&reference, &prepared->context, sizeof(Context)) != 0, ERR_BUG, "AMD GI prepared surface context differs from current source reconstruction.");
		}
		r_context = prepared->context;
		if (trace) {
			prepared_hits++;
		}
		return OK;
	}
	// Preserve first-use material/texture ordering and native region-write
	// polling. Failures are never cached and retain the original retry path.
	Error error = prepare_surface_uncached(p_material, p_mesh, p_surface, r_context);
	if (error == OK) {
		prepared_surfaces.insert(key, { r_context, frame });
		if (trace) {
			prepared_unique++;
		}
	}
	return error;
}

Error RaytracingMaterialSource::prepare_material(RID p_material, Context &r_context) {
	RD *rd = RD::get_singleton();
	MaterialStorage *storage = MaterialStorage::get_singleton();
	auto *data = static_cast<RendererSceneRenderImplementation::SceneShaderForwardClustered::MaterialData *>(storage->material_get_data(p_material, MaterialStorage::SHADER_TYPE_3D));
	r_context = Context();
	if (data && data->shader_data) {
		Material &material = materials[p_material];
		if (material.frame != frame) {
			const SpatialShader &native = *data->shader_data;
			const uint32_t *id = material.shader && material.code == native.code ? &material.shader : shader_ids.getptr(native.code);
			if (!id) {
				Shader compiled;
				// Stable IDs and source ordering let the same material set reuse its
				// bytecode/driver cache regardless of discovery order. Resolve hash
				// collisions explicitly; a collision must never alias two shaders.
				uint32_t shader_id = native.code.hash();
				bool occupied = true;
				while (occupied) {
					occupied = shader_id == 0 || shader_id == UINT32_MAX;
					for (const Shader &existing : shaders) {
						occupied |= existing.id == shader_id;
					}
					if (occupied) {
						shader_id++;
					}
				}
				Error error = compile(RendererSceneRenderImplementation::RenderForwardClustered::get_singleton()->get_material_shader_compiler(), native, shader_id, compiled);
				if (error == ERR_UNAVAILABLE) {
					shader_ids.insert(native.code, UINT32_MAX);
					return error;
				}
				ERR_FAIL_COND_V(error != OK, error);
				shaders.push_back(compiled);
				shaders.sort();
				shader_ids.insert(native.code, compiled.id);
				id = shader_ids.getptr(native.code);
				shader_revision++;
				if (OS::get_singleton()->is_stdout_verbose()) {
					print_verbose(vformat("AMD GI registered material shader id=%d revision=%d path='%s' code_sha256=%s material_rid=%d", compiled.id, shader_revision, native.path, native.code.sha256_text(), p_material.get_id()));
				}
			}
			if (*id == UINT32_MAX) {
				return ERR_UNAVAILABLE;
			}
			if (material.shader != *id || material.frame + 1 != frame) {
				material.first_frame = 0;
			}
			material.sensitive = native.uses_alpha || native.uses_alpha_clip || native.uses_discard || native.uses_emission;
			material.shader = *id;
			material.code = native.code;
			const MaterialStorage::MaterialData::RaytracingInputs inputs = data->get_raytracing_inputs();
			ERR_FAIL_COND_V(!update_buffer(material.uniforms, material.uniform_bytes, inputs.uniforms), ERR_CANT_CREATE);
			Vector<uint32_t> indices;
			const Vector<RID> &textures = inputs.textures;
			uint32_t index = 0;
			bool missing = false;
			for (const auto &texture : native.texture_uniforms) {
				const int array_index = texture_array(texture.type, data->get_default_texture_id(texture.type, texture.hint));
				TextureArray &array = texture_arrays.write[array_index];
				for (int element = 0; element < MAX(texture.array_size, 1); element++) {
					ERR_FAIL_COND_V(index >= uint32_t(textures.size()), ERR_BUG);
					RID texture_rid = textures[index++];
					// Unset uniforms already carry Godot's authored hint default.
					// A temporarily absent streamed view must not become a live slot.
					uint32_t *slot = array.indices.getptr(texture_rid);
					if (!slot && (texture_rid.is_null() || !rd->texture_is_valid(texture_rid))) {
						missing = true;
						indices.push_back(0);
						continue;
					}
					if (!slot) {
						array.indices.insert(texture_rid, array.textures.size());
						array.textures.push_back(texture_rid);
						slot = array.indices.getptr(texture_rid);
					}
					indices.push_back(*slot);
				}
			}
			ERR_FAIL_COND_V(index != uint32_t(textures.size()), ERR_BUG);
			if (material.indices.is_null() || material.texture_indices != indices) {
				if (material.indices.is_null() || material.texture_indices.size() != indices.size()) {
					if (material.indices.is_valid()) {
						rd->free_rid(material.indices);
					}
					material.indices = rd->storage_buffer_create(MAX(indices.size() * int(sizeof(uint32_t)), 16), {}, 0, RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT);
				}
				ERR_FAIL_COND_V(material.indices.is_null(), ERR_CANT_CREATE);
				if (!indices.is_empty()) {
					ERR_FAIL_COND_V(rd->buffer_update(material.indices, 0, indices.size() * sizeof(uint32_t), indices.ptr()) != OK, ERR_CANT_CREATE);
				}
				material.texture_indices = indices;
			}
			material.context.uniform_address = rd->buffer_get_device_address(material.uniforms);
			material.context.texture_address = rd->buffer_get_device_address(material.indices);
			material.context.info[0] = missing ? UINT32_MAX : material.shader;
			material.context.info[3] = native.uses_world_coordinates ? 4u : 0u;
			static const bool validate = !OS::get_singleton()->get_environment("GODOT_AMD_GI_VALIDATE_SCENE_CACHE").is_empty();
			if (validate) {
				if (!material.uniform_bytes.is_empty()) {
					const Vector<uint8_t> bytes = rd->buffer_get_data(material.uniforms, 0, material.uniform_bytes.size());
					ERR_FAIL_COND_V_MSG(bytes != inputs.uniforms, ERR_BUG, "AMD GI material uniforms differ from native material data.");
				}
				if (!indices.is_empty()) {
					const Vector<uint8_t> bytes = rd->buffer_get_data(material.indices, 0, indices.size() * sizeof(uint32_t));
					ERR_FAIL_COND_V_MSG(bytes.size() != int64_t(indices.size() * sizeof(uint32_t)) || memcmp(bytes.ptr(), indices.ptr(), bytes.size()) != 0, ERR_BUG, "AMD GI texture indices differ from current dense texture order.");
				}
			}
			// Offscreen GI consumers still need live render-target textures.
			data->set_as_used();
			material.frame = frame;
		}
		r_context = material.context;
	}
	return OK;
}

Error RaytracingMaterialSource::prepare_surface_uncached(RID p_material, RID p_mesh, uint32_t p_surface, Context &r_context) {
	Context material_context;
	const Error material_error = prepare_material(p_material, material_context);
	if (material_error != OK) {
		return material_error;
	}
	Context context;
	Error layout_error = surface_context(p_mesh, p_surface, context);
	ERR_FAIL_COND_V(layout_error != OK, layout_error);
	context.uniform_address = material_context.uniform_address;
	context.texture_address = material_context.texture_address;
	// CPU lookup key for compatible projections, also retained with MultiMeshes.
	context.reserved = p_material.get_id();
	if (material_context.info[0] != 0 && material_context.info[0] != UINT32_MAX) {
		// Staging a shader while hidden does not make it an incumbent when
		// competing with surfaces that were already rendered last update.
		Material &material = materials[p_material];
		if (!material.first_frame) {
			material.first_frame = frame;
		}
	}
	context.info[0] = material_context.info[0];
	context.info[3] |= material_context.info[3];
	r_context = context;
	return OK;
}

Error RaytracingMaterialSource::add_surface(RID p_material, const RendererSceneRender::RaytracingGIInstance &p_instance, uint32_t p_surface, const Color &p_color, const Color &p_custom, Context *r_base_context, bool p_validate_retained) {
	Context context;
	Error error = prepare_surface(p_material, p_instance.mesh, p_surface, context);
	if (error != OK) {
		return error;
	}
	if (r_base_context) {
		*r_base_context = context;
	}
	for (uint32_t i = 0; i < 4; i++) {
		context.color[i] = p_color[i];
		context.custom[i] = p_custom[i];
	}
	context.info[1] = p_instance.element;
	context.info[2] = uint32_t(p_instance.uniforms_offset);
	if (p_validate_retained) {
		ERR_FAIL_COND_V_MSG(context_cursor >= contexts.size() || memcmp(&contexts[context_cursor], &context, sizeof(Context)) != 0, ERR_BUG, "AMD GI retained material context differs from full reconstruction.");
	}
	if (context_cursor >= contexts.size() || memcmp(&contexts[context_cursor], &context, sizeof(Context)) != 0) {
		context_dirty_begin = MIN(context_dirty_begin, context_cursor);
		context_dirty_end = MAX(context_dirty_end, context_cursor + 1);
	}
	if (context_cursor == contexts.size()) {
		contexts.push_back(context);
	} else {
		contexts[context_cursor] = context;
	}
	context_cursor++;
	return OK;
}

bool RaytracingMaterialSource::retain_contexts(uint32_t p_count) {
	ERR_FAIL_COND_V(context_cursor > contexts.size() || p_count > contexts.size() - context_cursor, false);
	context_cursor += p_count;
	return true;
}

RaytracingMaterialSource::Context RaytracingMaterialSource::build_surface_context(uint64_t p_format, uint32_t p_count, const Vector4 &p_uv_scale, uint64_t p_attribute_address) {
	Context context;
	context.attribute_address = p_attribute_address;
	if (p_attribute_address) {
		RenderingServer *server = RenderingServer::get_singleton();
		context.attributes[3] = server->mesh_surface_get_format_attribute_stride(p_format, p_count) / sizeof(uint32_t);
		const RSE::ArrayType builtin[] = { RSE::ARRAY_TEX_UV, RSE::ARRAY_TEX_UV2, RSE::ARRAY_COLOR };
		for (uint32_t i = 0; i < 3; i++) {
			if (p_format & (uint64_t(1) << builtin[i])) {
				context.attributes[i] = server->mesh_surface_get_format_offset(p_format, p_count, builtin[i]) / sizeof(uint32_t);
			}
		}
		for (uint32_t i = 0; i < 4; i++) {
			if (p_format & (uint64_t(1) << (RSE::ARRAY_CUSTOM0 + i))) {
				context.custom_offsets[i] = server->mesh_surface_get_format_offset(p_format, p_count, RSE::ARRAY_CUSTOM0 + i) / sizeof(uint32_t);
				context.custom_formats[i] = (p_format >> (RSE::ARRAY_FORMAT_CUSTOM0_SHIFT + i * RSE::ARRAY_FORMAT_CUSTOM_BITS)) & RSE::ARRAY_FORMAT_CUSTOM_MASK;
			}
		}
	}
	for (uint32_t i = 0; i < 4; i++) {
		context.uv_scale[i] = p_uv_scale[i];
	}
	context.info[3] = (p_format & RSE::ARRAY_FORMAT_TANGENT) ? 1u : 0u;
	context.info[3] |= (p_format & RSE::ARRAY_FLAG_COMPRESS_ATTRIBUTES) ? 2u : 0u;
	return context;
}

Error RaytracingMaterialSource::surface_context(RID p_mesh, uint32_t p_surface, Context &r_context) {
	MeshStorage *meshes = MeshStorage::get_singleton();
	RD *rd = RD::get_singleton();
	static const bool validate = !OS::get_singleton()->get_environment("GODOT_AMD_GI_VALIDATE_SCENE_CACHE").is_empty();
	MeshLayouts &mesh = mesh_layouts[p_mesh];
	if (mesh.frame != frame) {
		mesh.surfaces.resize(meshes->mesh_get_surface_count(p_mesh));
		mesh.frame = frame;
	}
	ERR_FAIL_UNSIGNED_INDEX_V(p_surface, uint32_t(mesh.surfaces.size()), ERR_INVALID_PARAMETER);
	SurfaceLayout &layout = mesh.surfaces.write[p_surface];
	if (layout.frame != frame) {
		// Poll each shared surface once per scene update. Native region writes
		// increment data_revision without emitting scene dependency notifications.
		void *surface = meshes->mesh_get_surface(p_mesh, p_surface);
		const uint64_t format = meshes->mesh_surface_get_format(surface);
		const uint32_t count = meshes->mesh_surface_get_vertex_count(surface);
		const Vector4 uv_scale = meshes->mesh_surface_get_uv_scale(surface);
		const RID source = meshes->mesh_surface_get_attribute_buffer_rd_rid(p_mesh, p_surface);
		uint64_t address = 0;
		if (source.is_valid()) {
			const uint32_t stride = RenderingServer::get_singleton()->mesh_surface_get_format_attribute_stride(format, count);
			if (stride > 0) {
				Attributes &copy = attributes[source];
				const uint32_t size = stride * count;
				const uint64_t revision = meshes->mesh_surface_get_data_revision(surface);
				if (copy.buffer.is_null() || copy.size != size) {
					if (copy.buffer.is_valid()) {
						rd->free_rid(copy.buffer);
					}
					copy.buffer = rd->storage_buffer_create(size, {}, 0, RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT);
					ERR_FAIL_COND_V(copy.buffer.is_null(), ERR_CANT_CREATE);
					copy.size = size;
					copy.revision = UINT64_MAX;
				}
				if (copy.revision != revision) {
					ERR_FAIL_COND_V(rd->buffer_copy(source, copy.buffer, 0, 0, size) != OK, ERR_CANT_CREATE);
					copy.revision = revision;
				}
				copy.frame = frame;
				address = rd->buffer_get_device_address(copy.buffer);
				if (validate) {
					ERR_FAIL_COND_V_MSG(rd->buffer_get_data(source, 0, size) != rd->buffer_get_data(copy.buffer, 0, size), ERR_BUG, "AMD GI source attributes differ from native attribute buffer.");
				}
			}
		}
		bool changed = layout.format != format || layout.count != count || layout.source != source || layout.context.attribute_address != address;
		for (uint32_t i = 0; i < 4; i++) {
			changed |= layout.context.uv_scale[i] != uv_scale[i];
		}
		if (changed) {
			layout.context = build_surface_context(format, count, uv_scale, address);
			layout.format = format;
			layout.count = count;
			layout.source = source;
		}
		layout.frame = frame;
	}
	r_context = layout.context;
	if (validate) {
		void *surface = meshes->mesh_get_surface(p_mesh, p_surface);
		const RID source = meshes->mesh_surface_get_attribute_buffer_rd_rid(p_mesh, p_surface);
		const Attributes *copy = attributes.getptr(source);
		const uint64_t format = meshes->mesh_surface_get_format(surface);
		const uint32_t count = meshes->mesh_surface_get_vertex_count(surface);
		const bool has_attributes = RenderingServer::get_singleton()->mesh_surface_get_format_attribute_stride(format, count) > 0;
		const Context reference = build_surface_context(format, count, meshes->mesh_surface_get_uv_scale(surface), copy && has_attributes ? rd->buffer_get_device_address(copy->buffer) : 0);
		ERR_FAIL_COND_V_MSG(memcmp(&reference, &r_context, sizeof(Context)) != 0, ERR_BUG, "AMD GI cached surface layout differs from full reconstruction.");
	}
	return OK;
}

uint32_t RaytracingMaterialSource::texture_limit(bool p_regional) {
	RD *rd = RD::get_singleton();
	const uint64_t sampled = MIN(rd->limit_get(RD::LIMIT_MAX_TEXTURES_PER_SHADER_STAGE), rd->limit_get(RD::LIMIT_MAX_TEXTURES_PER_UNIFORM_SET));
	uint64_t resources = rd->limit_get(RD::LIMIT_MAX_RESOURCES_PER_SHADER_STAGE);
#ifdef TOOLS_ENABLED
	// Exercise constrained layouts on high-end GPUs without overriding device safety.
	static const int64_t test_limit = OS::get_singleton()->get_environment("GODOT_AMD_GI_TEST_STAGE_RESOURCES").to_int();
	if (test_limit > 0) {
		resources = MIN(resources, uint64_t(test_limit));
	}
#endif
	return AMDGITextureBudget::limit(sampled, resources, p_regional);
}

bool RaytracingMaterialSource::end_frame() {
	contexts.resize(context_cursor);
	RD *rd = RD::get_singleton();
	const uint32_t reserve = CLAMP(int64_t(GLOBAL_GET("rendering/global_illumination/amd_gi/material_texture_reserve")), int64_t(0), int64_t(AMDGITextureBudget::MAX_RESERVE));
	update_layout(false, reserve);
	update_layout(true, reserve);
	if (context_buffer.is_null() || contexts.size() > context_capacity) {
		if (context_buffer.is_valid()) {
			rd->free_rid(context_buffer);
		}
		context_capacity = Math::next_power_of_2(MAX(contexts.size(), 1u));
		context_buffer = rd->storage_buffer_create(16 + context_capacity * sizeof(Context));
		uploaded_contexts.clear();
		context_dirty_begin = 0;
		context_dirty_end = contexts.size();
	}
	ERR_FAIL_COND_V(context_buffer.is_null(), false);
	float header[4] = { float(RendererCompositorRD::get_singleton()->get_total_time()), float(contexts.size()), 0, 0 };
	ERR_FAIL_COND_V(rd->buffer_update(context_buffer, 0, sizeof(header), header) != OK, false);
	uint32_t first_changed = MIN(context_dirty_begin, contexts.size());
	uint32_t end_changed = MIN(context_dirty_end, contexts.size());
	static const bool disable_changed_ranges = !OS::get_singleton()->get_environment("GODOT_AMD_GI_DISABLE_CHANGED_RANGES").is_empty();
	if (disable_changed_ranges) {
		first_changed = 0;
		end_changed = contexts.size();
	}
	if (contexts.size() > uploaded_contexts.size()) {
		first_changed = MIN(first_changed, uploaded_contexts.size());
		end_changed = contexts.size();
	}
	while (first_changed < end_changed && first_changed < uploaded_contexts.size() && memcmp(&contexts[first_changed], &uploaded_contexts[first_changed], sizeof(Context)) == 0) {
		first_changed++;
	}
	while (end_changed > first_changed && end_changed <= uploaded_contexts.size() && memcmp(&contexts[end_changed - 1], &uploaded_contexts[end_changed - 1], sizeof(Context)) == 0) {
		end_changed--;
	}
	if (end_changed > first_changed) {
		// One coalesced range bounds transfer-command overhead even if changes
		// are scattered. Dense IDs and source texture order remain unchanged.
		ERR_FAIL_COND_V(rd->buffer_update(context_buffer, sizeof(header) + first_changed * sizeof(Context), (end_changed - first_changed) * sizeof(Context), contexts.ptr() + first_changed) != OK, false);
	}
	static const bool validate = !OS::get_singleton()->get_environment("GODOT_AMD_GI_VALIDATE_SCENE_CACHE").is_empty();
	if (validate) {
		const Vector<uint8_t> uploaded = rd->buffer_get_data(context_buffer, 0, sizeof(header) + contexts.size() * sizeof(Context));
		ERR_FAIL_COND_V_MSG(uploaded.size() != int64_t(sizeof(header) + contexts.size() * sizeof(Context)) || memcmp(uploaded.ptr(), header, sizeof(header)) != 0 || (!contexts.is_empty() && memcmp(uploaded.ptr() + sizeof(header), contexts.ptr(), contexts.size() * sizeof(Context)) != 0), false, "AMD GI context upload differs from full reconstruction.");
	}
	// Never publish the CPU upload snapshot before all transfer calls succeed.
	if (uploaded_contexts.size() != contexts.size()) {
		uploaded_contexts.resize(contexts.size());
	}
	if (end_changed > first_changed) {
		memcpy(uploaded_contexts.ptr() + first_changed, contexts.ptr() + first_changed, (end_changed - first_changed) * sizeof(Context));
	}
	context_dirty_begin = UINT32_MAX;
	context_dirty_end = 0;
	LocalVector<PreparedSurfaceKey> expired_prepared;
	for (const auto &entry : prepared_surfaces) {
		if (entry.value.frame != frame) {
			expired_prepared.push_back(entry.key);
		}
	}
	for (const PreparedSurfaceKey &key : expired_prepared) {
		prepared_surfaces.erase(key);
	}
	static const bool trace_prepared = !OS::get_singleton()->get_environment("GODOT_AMD_GI_TRACE_PREPARED_CONTEXTS").is_empty();
	if (trace_prepared) {
		print_line(vformat("AMD GI prepared contexts: calls=%d hits=%d unique_successful_keys=%d", prepared_calls, prepared_hits, prepared_unique));
	}
	// Remove resources once their source is no longer in the collected scene.
	LocalVector<RID> expired;
	missing_contexts = 0;
	for (const auto &entry : materials) {
		if (entry.value.frame == frame && entry.value.context.info[0] == UINT32_MAX) {
			missing_contexts++;
		}
		if (entry.value.frame != frame) {
			if (entry.value.uniforms.is_valid()) {
				rd->free_rid(entry.value.uniforms);
			}
			if (entry.value.indices.is_valid()) {
				rd->free_rid(entry.value.indices);
			}
			expired.push_back(entry.key);
		}
	}
	for (RID rid : expired) {
		materials.erase(rid);
	}
	expired.clear();
	for (const auto &entry : attributes) {
		if (entry.value.frame != frame) {
			rd->free_rid(entry.value.buffer);
			expired.push_back(entry.key);
		}
	}
	for (RID rid : expired) {
		attributes.erase(rid);
	}
	expired.clear();
	for (const auto &entry : mesh_layouts) {
		if (entry.value.frame != frame) {
			expired.push_back(entry.key);
		}
	}
	for (RID rid : expired) {
		mesh_layouts.erase(rid);
	}
	return true;
}

String RaytracingMaterialSource::get_shader_source(const Layout &p_layout) const {
	String source;
	for (int i = 0; i < p_layout.tables.size(); i++) {
		const Table &array = p_layout.tables[i];
		String type = ShaderLanguage::get_datatype_name(array.type);
		source += "layout(set=1,binding=" + itos(14 + int(array.type)) + ") uniform " + type.replace("sampler", "texture") + " gi_source_" + type + "[" + itos(array.capacity) + "];\n";
	}
	for (const Shader &compiled : p_layout.shaders) {
		source += compiled.source;
	}
	source += "GISourceMaterial gi_source_material_filtered(uint instance, uint primitive, vec2 barycentrics, bool front_face, float lod, bool filtered) {\n gi_source_lod = lod;\n gi_source_filtered = filtered;\n switch (gi_sources.data[instance].info.x) {\n";
	for (const Shader &compiled : p_layout.shaders) {
		source += "case " + itos(compiled.id) + "u: return rtm" + itos(compiled.id) + "_evaluate(instance, primitive, barycentrics, front_face);\n";
	}
	source += "case 4294967295u: return GISourceMaterial(vec4(0.18,0.18,0.18,0.0), vec4(0,0,0,-1), vec4(1,1,0,0));\n";
	source += "default: return GISourceMaterial(vec4(1), vec4(0), vec4(1,1,0,0));\n }\n}\n";
	source += "GISourceMaterial gi_source_material(uint instance, uint primitive, vec2 barycentrics, bool front_face, float lod) { return gi_source_material_filtered(instance, primitive, barycentrics, front_face, lod, false); }\n";
	return source;
}

int RaytracingMaterialSource::Layout::find_table(ShaderLanguage::DataType p_type) const {
	for (int i = 0; i < tables.size(); i++) {
		if (tables[i].type == p_type) {
			return i;
		}
	}
	return -1;
}

const RaytracingMaterialSource::Shader *RaytracingMaterialSource::Layout::find_shader(uint32_t p_id) const {
	Shader key;
	key.id = p_id;
	const int index = shaders.bsearch(key, true);
	return index < shaders.size() && shaders[index].id == p_id ? &shaders[index] : nullptr;
}

bool RaytracingMaterialSource::Layout::covers(const Layout &p_other) const {
	if (!valid || !p_other.valid || epoch != p_other.epoch || shaders.size() < p_other.shaders.size()) {
		return false;
	}
	// IDs are collision-resolved and never reused within a source epoch.
	if (shaders.ptr() != p_other.shaders.ptr()) {
		for (const Shader &shader : p_other.shaders) {
			if (!find_shader(shader.id)) {
				return false;
			}
		}
	}
	for (const Table &table : p_other.tables) {
		const int i = find_table(table.type);
		if (i < 0 || tables[i].capacity < table.capacity) {
			return false;
		}
	}
	return true;
}

const RaytracingMaterialSource::TextureArray *RaytracingMaterialSource::find_array(ShaderLanguage::DataType p_type) const {
	for (const TextureArray &array : texture_arrays) {
		if (array.type == p_type) {
			return &array;
		}
	}
	return nullptr;
}

void RaytracingMaterialSource::update_layout(bool p_regional, uint32_t p_reserve) {
	const uint32_t limit = texture_limit(p_regional);
	Layout next;
	next.epoch = epoch;
	next.valid = limit > 0;
	AMDGITextureBudget budget;
	for (const TextureArray &array : texture_arrays) {
		budget.count(array.textures.size(), array.capacity[p_regional]);
	}
	// Each pipeline owns a separate high water mark, even if a scope is idle.
	// If live use no longer fits, keep the existing split and fill spare slots.
	next.overflow = !budget.fit(limit, limit);
	uint32_t remaining = limit;
	for (int i = 0; i < texture_arrays.size() && remaining > 0; i++) {
		TextureArray &array = texture_arrays.write[i];
		const bool is_2d = array.type == ShaderLanguage::TYPE_SAMPLER2D;
		uint32_t &capacity = array.capacity[p_regional];
		uint32_t slots;
		if (next.overflow) {
			const uint32_t others = MIN(uint32_t(texture_arrays.size() - i - 1), remaining - 1);
			// Reclaim unused padding first. Holding an empty 2D reserve
			// must not crowd out a live array, volume or cube table.
			const uint32_t live = MAX(uint32_t(array.textures.size()), 1u);
			slots = MIN(MIN(capacity, live), remaining - others);
		} else {
			slots = budget.allocate(array.textures.size(), capacity, is_2d ? p_reserve : 0);
		}
		remaining -= slots;
		next.tables.push_back({ array.type, slots });
	}
	if (next.overflow) {
		for (int i = 0; i < next.tables.size() && remaining; i++) {
			Table &table = next.tables.write[i];
			const uint32_t live = texture_arrays[i].textures.size();
			if (live > table.capacity) {
				const uint32_t extra = MIN(remaining, live - table.capacity);
				table.capacity += extra;
				remaining -= extra;
			}
		}
	}
	next.shaders = shaders;
	if (next.tables.size() < texture_arrays.size()) {
		// A small device may lack even one descriptor per type. Only compile
		// cases with all declarations present, leaving other surfaces proxies.
		next.shaders.clear();
		for (const Shader &shader : shaders) {
			bool supported = true;
			for (const auto &texture : shader.textures) {
				supported &= next.find_table(texture.type) >= 0;
			}
			if (supported) {
				next.shaders.push_back(shader);
			}
		}
	}
	for (int i = 0; i < next.tables.size(); i++) {
		const Table &table = next.tables[i];
		TextureArray &array = texture_arrays.write[i];
		if (array.capacity[p_regional] != table.capacity) {
			array.capacity[p_regional] = table.capacity;
			if (!p_regional) {
				shader_revision++;
			}
			print_verbose(vformat("AMD GI material texture table type=%d live=%d capacity=%d limit=%d revision=%d regional=%s", int(array.type), array.textures.size(), table.capacity, limit, shader_revision, p_regional));
		}
		next.texture_capacity += table.capacity;
		if (table.type == ShaderLanguage::TYPE_SAMPLER2D) {
			next.texture_2d_capacity = table.capacity;
			texture_2d_count = array.textures.size();
		}
	}
	next.revision = shader_revision;
	layouts[p_regional] = next;
	const uint32_t cap = next.texture_2d_capacity;
	uint32_t &age = pressure[p_regional];
	const bool busy = p_reserve && cap && remaining && !next.overflow && uint64_t(texture_2d_count) * 5 >= uint64_t(cap) * 4;
	age = busy ? MIN(age + 1, 30u) : 0;
	if (age == 30) {
		const uint32_t extra = MIN(remaining, Math::next_power_of_2(cap + 1) - cap);
		next.tables.write[next.find_table(ShaderLanguage::TYPE_SAMPLER2D)].capacity += extra;
		next.texture_capacity += extra;
		next.texture_2d_capacity += extra;
	}
	predicted[p_regional] = next;
}

RaytracingMaterialSource::Layout RaytracingMaterialSource::get_layout(bool p_regional, bool p_predict) const {
	return p_predict ? predicted[p_regional] : layouts[p_regional];
}

void RaytracingMaterialSource::Projection::inherit(const Projection &p_other) {
	frame = p_other.frame;
	epoch = p_other.epoch;
	admitted = p_other.admitted;
	direct = p_other.direct;
}

void RaytracingMaterialSource::Projection::swap(Projection &p_other) {
	SWAP(layout, p_other.layout);
	SWAP(epoch, p_other.epoch);
	SWAP(frame, p_other.frame);
	SWAP(direct, p_other.direct);
	SWAP(admitted, p_other.admitted);
	SWAP(textures, p_other.textures);
	SWAP(context_buffer, p_other.context_buffer);
	SWAP(index_buffer, p_other.index_buffer);
	SWAP(context_capacity, p_other.context_capacity);
	SWAP(index_capacity, p_other.index_capacity);
	SWAP(fallback_count, p_other.fallback_count);
}

void RaytracingMaterialSource::Projection::clear() {
	if (context_buffer.is_valid()) {
		RD::get_singleton()->free_rid(context_buffer);
	}
	if (index_buffer.is_valid()) {
		RD::get_singleton()->free_rid(index_buffer);
	}
	context_buffer = RID();
	index_buffer = RID();
	context_capacity = index_capacity = fallback_count = 0;
	layout = {};
	textures.clear();
	admitted.clear();
	direct = false;
	epoch = frame = 0;
}

bool RaytracingMaterialSource::project(const Layout &p_layout, Projection &r_projection) const {
	ERR_FAIL_COND_V(!p_layout.valid || p_layout.epoch != epoch || context_buffer.is_null(), false);
	// The registry is append-only within an epoch. Equal lengths here
	// therefore imply identical cases, including when the COW vectors differ.
	bool direct = !missing_contexts && p_layout.shaders.size() == shaders.size();
	for (const TextureArray &array : texture_arrays) {
		const int i = p_layout.find_table(array.type);
		if (i < 0 || uint32_t(array.textures.size()) > p_layout.tables[i].capacity) {
			direct = false;
			break;
		}
	}
	if (direct) {
		// No extra buffer, per-instance walk or GPU upload in steady state.
		if (!r_projection.direct) {
			r_projection.clear();
		}
		r_projection.layout = p_layout;
		r_projection.epoch = epoch;
		r_projection.frame = frame;
		r_projection.direct = true;
		return true;
	}

	struct Candidate {
		RID rid;
		const Material *material;
		bool incumbent;
		bool operator<(const Candidate &p_other) const {
			if (incumbent != p_other.incumbent) {
				return incumbent;
			}
			if (material->sensitive != p_other.material->sensitive) {
				return material->sensitive;
			}
			return rid < p_other.rid;
		}
	};
	// Rebuild from current visible contexts, never an old GPU scene. Prepared
	// but unseen assets may grow the target layout; they cannot evict a hit.
	LocalVector<Candidate> candidates;
	HashMap<RID, uint32_t> offsets;
	for (const Context &context : contexts) {
		if (!context.info[0] || context.info[0] == UINT32_MAX) {
			continue;
		}
		const RID rid = RID::from_uint64(context.reserved);
		if (offsets.has(rid)) {
			continue;
		}
		offsets.insert(rid, UINT32_MAX);
		const Material *material = materials.getptr(rid);
		ERR_FAIL_COND_V(!material || material->frame != frame || material->shader != context.info[0], false);
		const uint32_t *prior = r_projection.admitted.getptr(rid);
		const bool incumbent = epoch == r_projection.epoch && material->first_frame != 0 && material->first_frame <= r_projection.frame && (r_projection.direct || (prior && *prior == material->shader));
		candidates.push_back({ rid, material, incumbent });
	}
	candidates.sort();
	Vector<Vector<RID>> textures;
	textures.resize(p_layout.tables.size());
	LocalVector<HashMap<RID, uint32_t>> slots;
	slots.resize(p_layout.tables.size());
	LocalVector<uint32_t> checkpoint;
	checkpoint.resize(p_layout.tables.size());
	HashMap<RID, uint32_t> admitted;
	LocalVector<uint32_t> indices;
	for (const Candidate &candidate : candidates) {
		const Material &material = *candidate.material;
		const Shader *shader = p_layout.find_shader(material.shader);
		if (!shader) {
			continue;
		}
		const uint32_t offset = indices.size();
		for (int i = 0; i < textures.size(); i++) {
			checkpoint[i] = textures[i].size();
		}
		bool fits = true;
		uint32_t index = 0;
		for (const auto &uniform : shader->textures) {
			const int i = p_layout.find_table(uniform.type);
			const TextureArray *array = find_array(uniform.type);
			ERR_FAIL_COND_V(!array || i < 0, false);
			Vector<RID> &bound = textures.write[i];
			for (int element = 0; element < MAX(uniform.array_size, 1); element++) {
				ERR_FAIL_COND_V(index >= uint32_t(material.texture_indices.size()), false);
				const uint32_t dense = material.texture_indices[index++];
				ERR_FAIL_COND_V(dense >= uint32_t(array->textures.size()), false);
				const RID texture = array->textures[dense];
				const uint32_t *slot = slots[i].getptr(texture);
				if (!slot) {
					if (uint32_t(bound.size()) >= p_layout.tables[i].capacity) {
						fits = false;
						break;
					}
					slot = &slots[i].insert(texture, bound.size())->value;
					bound.push_back(texture);
				}
				indices.push_back(*slot);
			}
			if (!fits) {
				break;
			}
		}
		if (!fits) {
			// Roll back ALL types so a rejected material costs no slots.
			indices.resize(offset);
			for (int i = 0; i < textures.size(); i++) {
				Vector<RID> &bound = textures.write[i];
				for (uint32_t j = checkpoint[i]; j < uint32_t(bound.size()); j++) {
					slots[i].erase(bound[j]);
				}
				bound.resize(checkpoint[i]);
			}
			continue;
		}
		ERR_FAIL_COND_V(index != uint32_t(material.texture_indices.size()), false);
		offsets[candidate.rid] = offset;
		admitted.insert(candidate.rid, material.shader);
	}

	RD *rd = RD::get_singleton();
	auto ensure = [&](RID &r_buffer, uint32_t &r_capacity, uint64_t p_bytes, BitField<RD::BufferCreationBits> p_flags) {
		if (p_bytes > UINT32_MAX) {
			return false;
		}
		if (r_capacity < p_bytes || r_buffer.is_null()) {
			if (r_buffer.is_valid()) {
				rd->free_rid(r_buffer);
			}
			// Grow geometrically so bursts of new materials don't replace
			// both address-bearing buffers every frame.
			const uint32_t requested = MAX(uint32_t(p_bytes), 16u);
			r_capacity = requested > (1u << 31) ? requested : Math::next_power_of_2(requested);
			r_buffer = rd->storage_buffer_create(r_capacity, {}, 0, p_flags);
		}
		return r_buffer.is_valid();
	};
	const uint64_t bytes = indices.size() * sizeof(uint32_t);
	ERR_FAIL_COND_V(!ensure(r_projection.index_buffer, r_projection.index_capacity, bytes, RD::BUFFER_CREATION_DEVICE_ADDRESS_BIT), false);
	if (bytes) {
		ERR_FAIL_COND_V(rd->buffer_update(r_projection.index_buffer, 0, bytes, indices.ptr()) != OK, false);
	}
	const uint64_t base = rd->buffer_get_device_address(r_projection.index_buffer);
	ERR_FAIL_COND_V(!base, false);
	LocalVector<Context> projected;
	projected.resize(contexts.size());
	uint32_t fallback_count = 0;
	for (uint32_t i = 0; i < contexts.size(); i++) {
		Context &context = projected[i];
		context = contexts[i];
		if (!context.info[0]) {
			continue;
		}
		const uint32_t *offset = offsets.getptr(RID::from_uint64(context.reserved));
		if (context.info[0] == UINT32_MAX || !offset || *offset == UINT32_MAX) {
			context.info[0] = UINT32_MAX;
			context.uniform_address = context.texture_address = context.attribute_address = 0;
			fallback_count++;
		} else if (*offset < indices.size()) {
			context.texture_address = base + *offset * sizeof(uint32_t);
		}
	}
	const float header[4] = { float(RendererCompositorRD::get_singleton()->get_total_time()), float(contexts.size()), 0, 0 };
	const uint64_t payload = contexts.size() * sizeof(Context);
	ERR_FAIL_COND_V(!ensure(r_projection.context_buffer, r_projection.context_capacity, sizeof(header) + payload, 0), false);
	ERR_FAIL_COND_V(rd->buffer_update(r_projection.context_buffer, 0, sizeof(header), header) != OK, false);
	if (payload) {
		ERR_FAIL_COND_V(rd->buffer_update(r_projection.context_buffer, sizeof(header), payload, projected.ptr()) != OK, false);
	}
	r_projection.layout = p_layout;
	r_projection.epoch = epoch;
	r_projection.frame = frame;
	r_projection.direct = false;
	r_projection.admitted = std::move(admitted);
	r_projection.textures = std::move(textures);
	r_projection.fallback_count = fallback_count;
	return true;
}

void RaytracingMaterialSource::append_uniforms(LocalVector<RD::Uniform> &r_uniforms, const Projection &p_projection) const {
	MaterialStorage::get_singleton()->samplers_rd_get_default().append_uniforms(r_uniforms, 2);
	RD::Uniform contexts_uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, p_projection.direct ? context_buffer : p_projection.context_buffer);
	r_uniforms.push_back(contexts_uniform);
	r_uniforms.push_back(RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, MaterialStorage::get_singleton()->global_shader_uniforms_get_storage_buffer()));
	for (int i = 0; i < p_projection.layout.tables.size(); i++) {
		const Table &table = p_projection.layout.tables[i];
		const TextureArray *array = find_array(table.type);
		ERR_FAIL_NULL(array);
		const Vector<RID> &bound = p_projection.direct ? array->textures : p_projection.textures[i];
		RD::Uniform textures(RD::UNIFORM_TYPE_TEXTURE, 14 + int(table.type), Vector<RID>());
		for (uint32_t index = 0; index < table.capacity; index++) {
			textures.append_id(index < uint32_t(bound.size()) ? bound[index] : array->fallback);
		}
		r_uniforms.push_back(textures);
	}
}

void RaytracingMaterialSource::add_buffer_reads(RD::ComputeListID p_list, const Projection &p_projection) const {
	RD *rd = RD::get_singleton();
	if (!p_projection.direct) {
		rd->compute_list_add_buffer_read(p_list, p_projection.index_buffer);
	}
	for (const auto &entry : materials) {
		if (entry.value.frame == frame) {
			rd->compute_list_add_buffer_read(p_list, entry.value.uniforms);
			rd->compute_list_add_buffer_read(p_list, entry.value.indices);
		}
	}
	for (const auto &entry : attributes) {
		if (entry.value.frame == frame) {
			rd->compute_list_add_buffer_read(p_list, entry.value.buffer);
		}
	}
}

void RaytracingMaterialSource::append_buffer_reads(LocalVector<RID> &r_buffers, const Projection &p_projection) const {
	if (!p_projection.direct) {
		r_buffers.push_back(p_projection.index_buffer);
	}
	for (const auto &entry : materials) {
		if (entry.value.frame == frame) {
			r_buffers.push_back(entry.value.uniforms);
			r_buffers.push_back(entry.value.indices);
		}
	}
	for (const auto &entry : attributes) {
		if (entry.value.frame == frame) {
			r_buffers.push_back(entry.value.buffer);
		}
	}
}

void RaytracingMaterialSource::clear() {
	RD *rd = RD::get_singleton();
	for (const auto &entry : materials) {
		if (entry.value.uniforms.is_valid()) {
			rd->free_rid(entry.value.uniforms);
		}
		if (entry.value.indices.is_valid()) {
			rd->free_rid(entry.value.indices);
		}
	}
	for (const auto &entry : attributes) {
		rd->free_rid(entry.value.buffer);
	}
	if (context_buffer.is_valid()) {
		rd->free_rid(context_buffer);
	}
	context_buffer = RID();
	context_capacity = 0;
	context_cursor = 0;
	context_dirty_begin = UINT32_MAX;
	context_dirty_end = 0;
	prepared_surfaces.clear();
	materials.clear();
	attributes.clear();
	mesh_layouts.clear();
	texture_arrays.clear();
	epoch = material_source_epoch.increment();
	for (int i = 0; i < 2; i++) {
		layouts[i] = {};
		predicted[i] = {};
		pressure[i] = 0;
	}
	texture_2d_count = 0;
	contexts.clear();
	uploaded_contexts.clear();
	shaders.clear();
	shader_ids.clear();
	shader_revision++;
}

RaytracingMaterialSource::~RaytracingMaterialSource() {
	clear();
}

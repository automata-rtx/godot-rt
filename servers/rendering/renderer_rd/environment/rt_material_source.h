/**************************************************************************/
/*  rt_material_source.h                                                  */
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

#pragma once

#include "servers/rendering/renderer_rd/forward_clustered/scene_shader_forward_clustered.h"
#include "servers/rendering/renderer_scene_render.h"

namespace RendererRD {
// Native shader code evaluated at the source triangle/UV. This code generator
// allocates its attribute/uniform adapters only for an active AMD GI scene.
class RaytracingMaterialSource {
public:
	using SpatialShader = RendererSceneRenderImplementation::SceneShaderForwardClustered::ShaderData;
	struct Shader {
		uint32_t id = 0;
		String source;
		Vector<ShaderCompiler::GeneratedCode::Texture> textures;
		uint32_t texture_count = 0;
		bool operator<(const Shader &p_other) const { return id < p_other.id; }
	};
	static Error compile(const ShaderCompiler &p_native_compiler, const SpatialShader &p_shader, uint32_t p_id, Shader &r_shader);

	// Layout shared with rt_material_source_inc.glsl. Addresses borrow source
	// geometry and own only the small native uniform/attribute copies.
	struct Context {
		uint64_t uniform_address = 0;
		uint64_t texture_address = 0;
		uint64_t attribute_address = 0;
		uint64_t reserved = 0;
		uint32_t attributes[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, 0 };
		uint32_t custom_offsets[4] = { UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX };
		uint32_t custom_formats[4] = {};
		float uv_scale[4] = {};
		float color[4] = { 1, 1, 1, 1 };
		float custom[4] = {};
		uint32_t info[4] = {};
	};
	static_assert(sizeof(Context) == 144);
	// Layout owns immutable COW snapshots. No live scene resources are held by a build.
	struct Table {
		ShaderLanguage::DataType type;
		uint32_t capacity = 0;
	};
	struct Layout {
		uint64_t epoch = 0;
		uint64_t revision = 0;
		Vector<Shader> shaders;
		Vector<Table> tables;
		uint32_t texture_capacity = 0;
		uint32_t texture_2d_capacity = 0;
		bool valid = false;
		bool overflow = false;
		bool covers(const Layout &p_other) const;
		int find_table(ShaderLanguage::DataType p_type) const;
		const Shader *find_shader(uint32_t p_id) const;
	};
	// Per pipeline owner. Only a mismatch needs separate context and index
	// buffers. Geometry, native uniforms and animated attributes stay current.
	struct Projection {
		uint32_t fallback_count = 0;
		Projection() = default;
		Projection(const Projection &) = delete;
		Projection &operator=(const Projection &) = delete;
		~Projection() { clear(); }
		void clear();
		void swap(Projection &p_other);
		void inherit(const Projection &p_other);

	private:
		friend class RaytracingMaterialSource;
		Layout layout;
		uint64_t frame = 0;
		uint64_t epoch = 0;
		bool direct = false;
		HashMap<RID, uint32_t> admitted;
		Vector<Vector<RID>> textures;
		RID context_buffer;
		RID index_buffer;
		uint32_t context_capacity = 0;
		uint32_t index_capacity = 0;
	};
	RaytracingMaterialSource();
	uint64_t get_epoch() const { return epoch; }
	uint64_t get_frame() const { return frame; }
	Layout get_layout(bool p_regional, bool p_predict = false) const;
	bool project(const Layout &p_layout, Projection &r_projection) const;
	void begin_frame();
	void clear();
	Error prepare_surface(RID p_material, RID p_mesh, uint32_t p_surface, Context &r_context);
	Error prepare_material(RID p_material, Context &r_context);
	Error add_surface(RID p_material, const RendererSceneRender::RaytracingGIInstance &p_instance, uint32_t p_surface, const Color &p_color, const Color &p_custom, Context *r_base_context = nullptr, bool p_validate_retained = false);
	bool retain_contexts(uint32_t p_count);
	bool end_frame();
	static uint32_t texture_limit(bool p_regional);
	uint32_t get_texture_2d_count() const { return texture_2d_count; }
	String get_shader_source(const Layout &p_layout) const;
	uint64_t get_shader_revision() const { return shader_revision; }
	void append_uniforms(LocalVector<RD::Uniform> &r_uniforms, const Projection &p_projection) const;
	void add_buffer_reads(RD::ComputeListID p_list, const Projection &p_projection) const;
	void append_buffer_reads(LocalVector<RID> &r_buffers, const Projection &p_projection) const;
	~RaytracingMaterialSource();

private:
	struct PreparedSurfaceKey {
		RID material, mesh;
		uint32_t surface = 0;
		bool operator==(const PreparedSurfaceKey &p_other) const {
			return material == p_other.material && mesh == p_other.mesh && surface == p_other.surface;
		}
	};
	struct PreparedSurfaceHasher {
		static uint32_t hash(const PreparedSurfaceKey &p_key) {
			return hash_murmur3_one_32(p_key.surface, hash_murmur3_one_64(p_key.mesh.get_id(), hash_murmur3_one_64(p_key.material.get_id())));
		}
	};
	struct PreparedSurface {
		Context context;
		uint64_t frame = 0;
	};
	// Successful base contexts only: instance color/custom/uniform offsets are
	// applied later. A new source update must refresh every used source again.
	HashMap<PreparedSurfaceKey, PreparedSurface, PreparedSurfaceHasher> prepared_surfaces;
	uint32_t prepared_calls = 0;
	uint32_t prepared_hits = 0;
	uint32_t prepared_unique = 0;
	Error prepare_surface_uncached(RID p_material, RID p_mesh, uint32_t p_surface, Context &r_context);
	struct Material {
		RID uniforms, indices;
		Vector<uint8_t> uniform_bytes;
		Vector<uint32_t> texture_indices;
		String code;
		Context context;
		uint32_t shader = 0;
		uint64_t first_frame = 0;
		bool sensitive = false;
		uint64_t frame = 0;
	};
	struct SurfaceLayout {
		Context context;
		RID source;
		uint64_t format = UINT64_MAX;
		uint64_t frame = 0;
		uint32_t count = 0;
	};
	struct MeshLayouts {
		Vector<SurfaceLayout> surfaces;
		uint64_t frame = 0;
	};
	struct Attributes {
		RID buffer;
		uint64_t revision = 0;
		uint64_t frame = 0;
		uint32_t size = 0;
	};
	struct TextureArray {
		ShaderLanguage::DataType type;
		Vector<RID> textures;
		HashMap<RID, uint32_t> indices;
		RID fallback;
		uint32_t capacity[2] = { 1, 1 };
		bool operator<(const TextureArray &p_other) const { return type < p_other.type; }
	};
	HashMap<RID, Material> materials;
	HashMap<RID, Attributes> attributes;
	HashMap<RID, MeshLayouts> mesh_layouts;
	HashMap<String, uint32_t> shader_ids;
	Vector<Shader> shaders;
	Vector<TextureArray> texture_arrays;
	uint32_t texture_2d_count = 0;
	LocalVector<Context> contexts;
	LocalVector<Context> uploaded_contexts;
	uint32_t context_cursor = 0;
	// Pending CPU writes survive failed preparations/uploads. Reset only after
	// the matching GPU upload and CPU snapshot have both been published.
	uint32_t context_dirty_begin = UINT32_MAX;
	uint32_t context_dirty_end = 0;
	RID context_buffer;
	uint32_t context_capacity = 0;
	uint64_t frame = 0;
	uint64_t shader_revision = 1;
	uint64_t epoch = 0;
	Layout layouts[2];
	Layout predicted[2];
	uint32_t pressure[2] = {};
	uint32_t missing_contexts = 0;
	void update_layout(bool p_regional, uint32_t p_reserve);
	const TextureArray *find_array(ShaderLanguage::DataType p_type) const;
	int texture_array(ShaderLanguage::DataType p_type, RID p_fallback);
	bool update_buffer(RID &r_buffer, Vector<uint8_t> &r_previous, const Vector<uint8_t> &p_bytes);
	Error surface_context(RID p_mesh, uint32_t p_surface, Context &r_context);
	static Context build_surface_context(uint64_t p_format, uint32_t p_count, const Vector4 &p_uv_scale, uint64_t p_attribute_address);
	struct TextureContext {
		HashMap<StringName, String> arrays;
		HashMap<StringName, uint32_t> offsets;
	};
	static String texture_expression(void *p_context, const StringName &p_name, const String &p_index);
};
} // namespace RendererRD

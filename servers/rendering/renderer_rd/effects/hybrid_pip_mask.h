/**************************************************************************/
/*  hybrid_pip_mask.h                                                     */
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

#include "servers/rendering/renderer_rd/shaders/effects/hybrid_pip_mask.glsl.gen.h"
#include "servers/rendering/storage/render_scene_buffers.h"

namespace RendererRD {

// Private to one prepared view. The triangle lists share a rigid local space.
// No world render lists, lighting, material evaluation or temporal jitter.
class HybridPiPMask {
	HybridPipMaskShaderRD shader;
	RID version;
	RID pipeline;
	RD::VertexFormatID format = RD::INVALID_ID;
	RID vertices;
	RID array;
	RID color;
	RID depth;
	Size2i capacity;
	AABB lens_bounds;
	uint64_t revision = 0;

	void free_targets();
	void free_geometry();
	bool upload(const RenderSceneBuffers::HybridPiPConfiguration &p_config);
	bool ensure_targets(Size2i p_size);

public:
	~HybridPiPMask();
	void clear();
	bool draw(const RenderSceneBuffers::HybridPiPConfiguration &p_config, const Projection &p_camera, Size2i p_output, Rect2i p_coverage, bool p_extend_housing, Rect2i &r_rect);
	RID texture() const { return color; }
};

} // namespace RendererRD

/**************************************************************************/
/*  amd_gi_texture_budget.h                                               */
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

#include <cstdint>

namespace RendererRD {

// Counts include the debug/capture variants. Set 0 has combined samplers,
// storage images, storage buffers and one frame UBO. Set 1 contributes two
// of the storage buffers, twelve separate samplers and all material images.
// Separate samplers do not count against Vulkan maxPerStageResources.
struct AMDGITextureBudget {
	static constexpr uint32_t MAX_RESERVE = 4096;
	static constexpr uint32_t FIXED_SAMPLED = 16;
	static constexpr uint32_t EXTRA_REGIONAL_SAMPLED = 6;
	static constexpr uint32_t MATERIAL_SAMPLERS = 12;

	static constexpr uint32_t limit(uint64_t p_sampled, uint64_t p_resources, bool p_regional) {
		const uint32_t fixed_images = FIXED_SAMPLED + (p_regional ? EXTRA_REGIONAL_SAMPLED : 0);
		const uint32_t fixed_resources = fixed_images + 12 + 38 + (p_regional ? 3 : 0) + 1;
		if (p_sampled <= fixed_images || p_resources <= fixed_resources) {
			return 0;
		}
		const uint64_t images = p_sampled - fixed_images;
		const uint64_t resources = p_resources - fixed_resources;
		const uint64_t available = images < resources ? images : resources;
		// Vulkan's uniform pool key stores each descriptor type in 16 bits.
		return available > UINT16_MAX ? UINT16_MAX : uint32_t(available);
	}

	// Every declared table needs at least a fallback. Account for live slots
	// across ALL types before distributing any optional padding.
	uint32_t required = 0;
	uint32_t retained = 0;
	uint32_t spare = 0;
	bool reclaim = false;

	void count(uint32_t p_live, uint32_t p_capacity) {
		required += p_live > 0 ? p_live : 1;
		retained += p_live > p_capacity ? p_live : p_capacity;
	}

	bool fit(uint32_t p_limit, uint32_t p_regional_limit) {
		if (required > p_limit) {
			return false;
		}
		// Spare slots must not disqualify a scene that fits in a regional view.
		// Real demand beyond that point can still use the regular camera.
		const uint32_t budget = required <= p_regional_limit ? p_regional_limit : p_limit;
		reclaim = retained > budget;
		spare = budget - (reclaim ? required : retained);
		return true;
	}

	uint32_t allocate(uint32_t p_live, uint32_t p_capacity, uint32_t p_reserve) {
		const uint32_t minimum = p_live > 0 ? p_live : 1;
		const uint32_t base = !reclaim && p_capacity > minimum ? p_capacity : minimum;
		if (base >= p_reserve && base == p_capacity && !reclaim) {
			return base;
		}
		// Constrained devices may have room for a partial power-of-two bucket.
		uint32_t target = 1;
		while (target < base || target < p_reserve) {
			target <<= 1;
		}
		const uint32_t extra = target - base < spare ? target - base : spare;
		spare -= extra;
		return base + extra;
	}
};

} // namespace RendererRD

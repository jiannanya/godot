/**************************************************************************/
/*  gpu_scene.h                                                           */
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

#include "servers/rendering/renderer_rd/shaders/scene_hierarchy.glsl.gen.h"
#include "servers/rendering/renderer_rd/shaders/scene_visibility.glsl.gen.h"

class RenderSceneDataRD;

namespace RendererRD {

// Persistent slots are independent of render-list indices. Only the view-dependent references
// and indirect commands are rebuilt between views. All access runs on the render thread.
class GPUScene {
	struct ObjectData {
		float center[3];
		float scale;
		float half_extent[3];
		float pad;
		float center_low[4];
	};
	struct Candidate {
		uint32_t slot;
		uint32_t first_command;
		uint32_t instance;
		uint32_t levels;
	};
	struct Command {
		uint32_t element_count;
		uint32_t instance_count;
		uint32_t first;
		uint32_t vertex_offset;
		uint32_t first_instance;
		uint32_t visible_base;
		float edge_length;
		uint32_t pad;
	};
	struct PushConstant {
		float clip_from_relative[16];
		float origin[3];
		uint32_t count;
		float origin_low[3];
		float lod_threshold;
		uint32_t width;
		uint32_t height;
		uint32_t orthogonal;
		uint32_t pad;
	};
	static_assert(sizeof(ObjectData) == 48 && sizeof(Command) == 32 && sizeof(Candidate) == 16 && sizeof(PushConstant) == 112);

	struct Buffer {
		RID rid;
		uint32_t bytes = 0;
		bool reserve(uint32_t p_bytes, bool p_indirect = false);
		~Buffer();
	};
	Buffer objects, candidates, commands, pyramid;
	LocalVector<ObjectData> records;
	LocalVector<uint32_t> unused;
	LocalVector<uint32_t> dirty;
	LocalVector<Candidate> refs;
	LocalVector<Command> draws;
	LocalVector<uint32_t> level_counts;
	SceneVisibilityShaderRD visibility_shader;
	SceneHierarchyShaderRD hierarchy_shader;
	RID visibility_version, hierarchy_version;
	RID visibility_pipeline, hierarchy_pipeline;
	PushConstant params = {};
	uint32_t visible_end = 0;
	uint32_t max_candidates = 0;
	bool ready = false;
	bool reported = false;
	bool reported_hzb = false;

	bool _flush_objects();
	bool _classify(RID p_visible, const Size2i &p_size);

public:
	static constexpr uint32_t INVALID_SLOT = UINT32_MAX;
	static constexpr uint32_t DRAW_FLAG = 1 << 18;
	static constexpr uint32_t MAX_LEVELS = 8;

	bool initialize(bool p_use_hzb);
	void release(uint32_t p_slot);
	void begin_view(const RenderSceneDataRD *p_view, uint32_t p_visible_base);
	uint32_t add_batch(void *p_surface, uint32_t p_count);
	void add_instance(uint32_t &r_slot, const AABB &p_bounds, float p_scale, uint32_t p_local_id);
	void dispatch(RID p_visible);
	void refine(RID p_visible, RID p_depth, const Size2i &p_size);

	_FORCE_INLINE_ bool is_ready() const { return ready; }
	_FORCE_INLINE_ uint32_t get_visible_end() const { return visible_end; }
	_FORCE_INLINE_ uint32_t get_level_count(uint32_t p_draw) const { return level_counts[p_draw]; }
	_FORCE_INLINE_ uint32_t get_visible_offset(uint32_t p_draw) const { return draws[p_draw].visible_base; }
	_FORCE_INLINE_ uint32_t get_command_offset(uint32_t p_draw) const { return p_draw * sizeof(Command); }
	_FORCE_INLINE_ RID get_command_buffer() const { return commands.rid; }
	~GPUScene();
};

} // namespace RendererRD

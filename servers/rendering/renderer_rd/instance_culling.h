/**************************************************************************/
/*  instance_culling.h                                                    */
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

#include "servers/rendering/renderer_rd/shaders/instance_cull.glsl.gen.h"

namespace RendererRD {

// A view-local stream of compacted IDs. The source instance buffers stay owned by mesh storage.
class InstanceCulling {
	struct Command {
		uint32_t element_count;
		uint32_t instance_count = 0;
		uint32_t first = 0;
		uint32_t vertex_offset = 0;
		uint32_t first_instance = 0;
		uint32_t transform_offset;
		uint32_t stride;
		uint32_t visible_offset;
	};
	static_assert(sizeof(Command) == 32);

	struct PushConstant {
		float planes[6][4];
		float center[3];
		uint32_t count;
		float half_extent[3];
		uint32_t command;
	};
	static_assert(sizeof(PushConstant) == 128);

	struct Job {
		PushConstant params;
		RID transforms;
		RID uniform_set;
	};

	InstanceCullShaderRD shader;
	RID version;
	RID shader_rid;
	RID pipeline;
	RID visible;
	RID indirect;
	uint32_t visible_capacity = 0;
	uint32_t command_capacity = 0;
	uint32_t total = 0;
	uint32_t max_per_draw = 0;
	bool ready = false;
	bool reported = false;
	LocalVector<Job> jobs;
	LocalVector<Command> commands;
	Vector<Plane> planes;
	Vector3 camera_origin;

	bool _reserve(RID &r_buffer, uint32_t &r_capacity, uint32_t p_count, uint32_t p_stride, bool p_indirect);

public:
	bool initialize();
	void begin_view(const Projection &p_projection, const Transform3D &p_camera, const Vector2 &p_jitter);
	bool is_fully_visible(const AABB &p_world_bounds) const;
	// Returns a one-based handle. Zero always means to use the original direct draw.
	uint32_t add(RID p_transforms, uint32_t p_count, uint32_t p_stride, uint32_t p_transform_offset, const Transform3D &p_world, const AABB &p_bounds, uint32_t p_element_count);
	void dispatch();
	_FORCE_INLINE_ uint32_t get_visible_count() const { return total; }
	bool reserve_visible(uint32_t p_count) { return _reserve(visible, visible_capacity, p_count, sizeof(uint32_t), false); }

	_FORCE_INLINE_ bool is_ready() const { return ready; }
	_FORCE_INLINE_ RID get_visible_buffer() const { return visible; }
	_FORCE_INLINE_ RID get_command_buffer() const { return indirect; }
	_FORCE_INLINE_ uint32_t get_command_offset(uint32_t p_handle) const { return (p_handle - 1) * sizeof(Command); }
	_FORCE_INLINE_ uint32_t get_visible_offset(uint32_t p_handle) const { return commands[p_handle - 1].visible_offset; }

	~InstanceCulling();
};

} // namespace RendererRD

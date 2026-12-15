/**************************************************************************/
/*  instance_culling.cpp                                                  */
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

#include "instance_culling.h"

#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

bool InstanceCulling::_reserve(RID &r_buffer, uint32_t &r_capacity, uint32_t p_count, uint32_t p_stride, bool p_indirect) {
	if (p_count <= r_capacity) {
		return true;
	}
	RD *rd = RD::get_singleton();
	const uint32_t capacity = Math::nearest_power_of_2_templated(p_count);
	BitField<RD::StorageBufferUsage> usage;
	if (p_indirect) {
		usage.set_flag(RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}
	RID buffer = rd->storage_buffer_create(capacity * p_stride, {}, usage);
	if (buffer.is_null()) {
		return false;
	}
	if (r_buffer.is_valid()) {
		rd->free_rid(r_buffer);
	}
	r_buffer = buffer;
	r_capacity = capacity;
	return true;
}

bool InstanceCulling::initialize() {
	RD *rd = RD::get_singleton();
	max_per_draw = MIN(rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X), uint64_t(65535)) * 64;
	if (!max_per_draw || rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X) < 64 || rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS) < 64 ||
			rd->limit_get(RD::LIMIT_MAX_PUSH_CONSTANT_SIZE) < sizeof(PushConstant) || rd->limit_get(RD::LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE) < 13) {
		return false;
	}
	shader.initialize(Vector<String>({ "" }));
	version = shader.version_create();
	shader_rid = shader.version_get_shader(version, 0);
	if (shader_rid.is_null()) {
		return false;
	}
	pipeline = rd->compute_pipeline_create(shader_rid);
	// The render-pass set needs a valid descriptor even in views without eligible draws.
	return pipeline.is_valid() && _reserve(visible, visible_capacity, 1, sizeof(uint32_t), false);
}

void InstanceCulling::begin_view(const Projection &p_projection, const Transform3D &p_camera, const Vector2 &p_jitter) {
	jobs.clear();
	commands.clear();
	total = 0;
	ready = false;
	// Allow both signs of the temporal projection offset, including asymmetric frusta.
	Projection projection = p_projection;
	for (int i = 0; i < 4; i++) {
		projection[i].x /= 1 + Math::abs(p_jitter.x);
		projection[i].y /= 1 + Math::abs(p_jitter.y);
	}
	// Avoid subtracting large world-space plane distances after conversion to float.
	camera_origin = p_camera.origin;
	planes = projection.get_projection_planes(Transform3D(p_camera.basis, Vector3()));
}

bool InstanceCulling::is_fully_visible(const AABB &p_world_bounds) const {
	return AABB(p_world_bounds.position - camera_origin, p_world_bounds.size).inside_convex_shape(planes.ptr(), planes.size());
}

uint32_t InstanceCulling::add(RID p_transforms, uint32_t p_count, uint32_t p_stride, uint32_t p_transform_offset, const Transform3D &p_world, const AABB &p_bounds, uint32_t p_element_count) {
	// Bound scratch memory to 32 MiB of IDs and 2 MiB of commands. Overflow draws remain direct.
	if (!p_count || p_count > max_per_draw || total + p_count > (1u << 23) || commands.size() >= 65536 || p_transforms.is_null() || !p_element_count) {
		return 0;
	}
	Job job;
	job.transforms = p_transforms;
	const Basis transpose = p_world.basis.transposed();
	const Vector3 origin = p_world.origin - camera_origin;
	for (int i = 0; i < 6; i++) {
		const Plane &plane = planes[i];
		const Vector3 normal = transpose.xform(plane.normal);
		for (int axis = 0; axis < 3; axis++) {
			job.params.planes[i][axis] = normal[axis];
		}
		job.params.planes[i][3] = plane.d - plane.normal.dot(origin);
	}
	for (int i = 0; i < 3; i++) {
		job.params.center[i] = p_bounds.get_center()[i];
		job.params.half_extent[i] = p_bounds.size[i] * 0.5;
	}
	job.params.count = p_count;
	job.params.command = commands.size();
	jobs.push_back(job);

	Command command;
	command.element_count = p_element_count;
	command.transform_offset = p_transform_offset;
	command.stride = p_stride;
	command.visible_offset = total;
	commands.push_back(command);
	total += p_count;
	return commands.size();
}

void InstanceCulling::dispatch() {
	if (jobs.is_empty() || !_reserve(visible, visible_capacity, total, sizeof(uint32_t), false) ||
			!_reserve(indirect, command_capacity, commands.size(), sizeof(Command), true)) {
		return;
	}

	RD *rd = RD::get_singleton();
	UniformSetCacheRD *cache = UniformSetCacheRD::get_singleton();
	for (Job &job : jobs) {
		job.uniform_set = cache->get_cache(shader_rid, 0,
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, job.transforms),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, visible),
				RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, indirect));
		if (job.uniform_set.is_null()) {
			return;
		}
	}
	// RD tracks the transfer -> compute -> indirect/vertex dependencies, including reuse between views.
	if (rd->buffer_update(indirect, 0, commands.size() * sizeof(Command), commands.ptr()) != OK) {
		return;
	}
	rd->draw_command_begin_label("Cull MultiMesh instances");
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, pipeline);
	for (const Job &job : jobs) {
		rd->compute_list_bind_uniform_set(list, job.uniform_set, 0);
		rd->compute_list_set_push_constant(list, &job.params, sizeof(PushConstant));
		rd->compute_list_dispatch(list, (job.params.count + 63) / 64, 1, 1);
	}
	rd->compute_list_end();
	rd->draw_command_end_label();
	ready = true;
	if (!reported) {
		print_verbose(vformat("GPU instance culling: %d candidates in %d indirect draws.", total, jobs.size()));
		reported = true;
	}
}

InstanceCulling::~InstanceCulling() {
	if (visible.is_valid()) {
		RD::get_singleton()->free_rid(visible);
	}
	if (indirect.is_valid()) {
		RD::get_singleton()->free_rid(indirect);
	}
	if (version.is_valid()) {
		shader.version_free(version);
	}
}

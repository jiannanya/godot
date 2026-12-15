/**************************************************************************/
/*  gpu_scene.cpp                                                         */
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

#include "gpu_scene.h"

#include "servers/rendering/renderer_rd/storage_rd/material_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/mesh_storage.h"
#include "servers/rendering/renderer_rd/storage_rd/render_scene_data_rd.h"
#include "servers/rendering/renderer_rd/uniform_set_cache_rd.h"

using namespace RendererRD;

bool GPUScene::Buffer::reserve(uint32_t p_bytes, bool p_indirect) {
	if (bytes >= p_bytes) {
		return true;
	}
	const uint32_t size = Math::nearest_power_of_2_templated(p_bytes);
	RD *rd = RD::get_singleton();
	BitField<RD::StorageBufferUsage> usage;
	if (p_indirect) {
		usage.set_flag(RD::STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT);
	}
	RID replacement = rd->storage_buffer_create(size, {}, usage);
	if (replacement.is_null()) {
		return false;
	}
	if (rid.is_valid()) {
		rd->free_rid(rid);
	}
	rid = replacement;
	bytes = size;
	return true;
}

GPUScene::Buffer::~Buffer() {
	if (rid.is_valid()) {
		RD::get_singleton()->free_rid(rid);
	}
}

bool GPUScene::initialize(bool p_use_hzb) {
	RD *rd = RD::get_singleton();
	max_candidates = MIN(rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X), uint64_t(65535)) * 64;
	visibility_shader.initialize(Vector<String>({ "" }));
	visibility_version = visibility_shader.version_create();
	RID shader = visibility_shader.version_get_shader(visibility_version, 0);
	if (shader.is_null()) {
		return false;
	}
	visibility_pipeline = rd->compute_pipeline_create(shader);
	if (p_use_hzb && rd->limit_get(RD::LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Y) >= 8) {
		hierarchy_shader.initialize(Vector<String>({ "" }));
		hierarchy_version = hierarchy_shader.version_create();
		shader = hierarchy_shader.version_get_shader(hierarchy_version, 0);
		if (shader.is_valid()) {
			hierarchy_pipeline = rd->compute_pipeline_create(shader);
		}
	}
	return visibility_pipeline.is_valid() && pyramid.reserve(sizeof(float));
}

GPUScene::~GPUScene() {
	if (visibility_version.is_valid()) {
		visibility_shader.version_free(visibility_version);
	}
	if (hierarchy_version.is_valid()) {
		hierarchy_shader.version_free(hierarchy_version);
	}
}

void GPUScene::release(uint32_t p_slot) {
	if (p_slot != INVALID_SLOT) {
		unused.push_back(p_slot);
	}
}

void GPUScene::begin_view(const RenderSceneDataRD *p_view, uint32_t p_visible_base) {
	refs.clear();
	draws.clear();
	level_counts.clear();
	visible_end = p_visible_base;
	ready = false;
	// Keep the view matrix camera-relative for large worlds.
	const Transform3D view(p_view->cam_transform.basis.inverse(), Vector3());
	MaterialStorage::store_camera(p_view->get_cam_projection() * Projection(view), params.clip_from_relative);
	for (int i = 0; i < 3; i++) {
		params.origin[i] = p_view->cam_transform.origin[i];
		params.origin_low[i] = p_view->cam_transform.origin[i] - real_t(params.origin[i]);
	}
	params.lod_threshold = p_view->screen_mesh_lod_threshold * p_view->lod_distance_multiplier;
	params.orthogonal = p_view->cam_orthogonal;
}

uint32_t GPUScene::add_batch(void *p_surface, uint32_t p_count) {
	MeshStorage *storage = MeshStorage::get_singleton();
	const uint32_t levels = params.lod_threshold > 0 ? 1 + storage->mesh_surface_get_lod_count(p_surface) : 1;
	// The worst case is all objects choosing the same level. Give each level its own disjoint range.
	if (levels > MAX_LEVELS || draws.size() + levels > DRAW_FLAG || refs.size() + p_count > max_candidates ||
			uint64_t(visible_end) + uint64_t(p_count) * levels > (1u << 23) || records.size() - unused.size() + p_count > (1u << 21)) {
		return 0;
	}
	const uint32_t first = draws.size();
	for (uint32_t i = 0; i < levels; i++) {
		Command command = {};
		command.element_count = storage->mesh_surface_get_vertices_drawn_count(p_surface, i);
		command.edge_length = i ? storage->mesh_surface_get_lod_error(p_surface, i) : 0;
		command.visible_base = visible_end;
		visible_end += p_count;
		draws.push_back(command);
		level_counts.push_back(levels);
	}
	return DRAW_FLAG | first;
}

void GPUScene::add_instance(uint32_t &r_slot, const AABB &p_bounds, float p_scale, uint32_t p_local_id) {
	const bool fresh = r_slot == INVALID_SLOT;
	if (fresh) {
		if (unused.is_empty()) {
			r_slot = records.size();
			records.push_back(ObjectData{});
		} else {
			r_slot = unused[unused.size() - 1];
			unused.resize(unused.size() - 1);
		}
	}

	ObjectData data = {};
	const Vector3 center = p_bounds.get_center();
	for (int i = 0; i < 3; i++) {
		data.center[i] = center[i];
		data.center_low[i] = center[i] - real_t(data.center[i]);
		data.half_extent[i] = p_bounds.size[i] * 0.5;
	}
	data.scale = p_scale;
	if (fresh || memcmp(&records[r_slot], &data, sizeof(data))) {
		records[r_slot] = data;
		dirty.push_back(r_slot);
	}
	const uint32_t levels = level_counts[level_counts.size() - 1];
	refs.push_back({ r_slot, draws.size() - levels, p_local_id, levels });
}

bool GPUScene::_flush_objects() {
	RD *rd = RD::get_singleton();
	const uint32_t bytes = records.size() * sizeof(ObjectData);
	if (objects.bytes < bytes) {
		if (!objects.reserve(bytes)) {
			return false;
		}
		if (rd->buffer_update(objects.rid, 0, bytes, records.ptr()) != OK) {
			objects.bytes = 0;
			return false;
		}
	} else if (!dirty.is_empty()) {
		// Coalesce adjacent edits, including the same object appearing in more than one material bucket.
		dirty.sort();
		for (uint32_t i = 0; i < dirty.size();) {
			uint32_t first = dirty[i++];
			uint32_t last = first;
			while (i < dirty.size() && dirty[i] <= last + 8) {
				last = dirty[i++];
			}
			if (rd->buffer_update(objects.rid, first * sizeof(ObjectData), (last - first + 1) * sizeof(ObjectData), records.ptr() + first) != OK) {
				return false;
			}
		}
	}
	dirty.clear();
	return true;
}

bool GPUScene::_classify(RID p_visible, const Size2i &p_size) {
	RD *rd = RD::get_singleton();
	RID set = UniformSetCacheRD::get_singleton()->get_cache(visibility_shader.version_get_shader(visibility_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 0, objects.rid),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, candidates.rid),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 2, commands.rid),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 3, p_visible),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 4, pyramid.rid));
	if (set.is_null() || rd->buffer_update(commands.rid, 0, draws.size() * sizeof(Command), draws.ptr()) != OK) {
		return false;
	}
	params.count = refs.size();
	params.width = p_size.x;
	params.height = p_size.y;
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, visibility_pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	rd->compute_list_set_push_constant(list, &params, sizeof(params));
	rd->compute_list_dispatch(list, (refs.size() + 63) / 64, 1, 1);
	rd->compute_list_end();
	return true;
}

void GPUScene::dispatch(RID p_visible) {
	if (refs.is_empty() || !_flush_objects() || !candidates.reserve(refs.size() * sizeof(Candidate)) || !commands.reserve(draws.size() * sizeof(Command), true)) {
		return;
	}
	RD *rd = RD::get_singleton();
	if (rd->buffer_update(candidates.rid, 0, refs.size() * sizeof(Candidate), refs.ptr()) != OK) {
		return;
	}
	rd->draw_command_begin_label("GPU Scene LOD buckets");
	ready = _classify(p_visible, Size2i());
	rd->draw_command_end_label();
	if (ready && !reported) {
		print_verbose(vformat("GPU Scene: %d references, %d indirect buckets.", refs.size(), draws.size()));
		reported = true;
	}
}

void GPUScene::refine(RID p_visible, RID p_depth, const Size2i &p_size) {
	if (!ready || hierarchy_pipeline.is_null() || p_size.x < 1 || p_size.y < 1 || p_depth.is_null()) {
		return;
	}
	// Pack ceil-divided levels in one storage buffer, retaining the last row/column at odd dimensions.
	uint64_t pixels = 0;
	Size2i level = p_size;
	do {
		level = (level + Size2i(1, 1)) / 2;
		pixels += uint64_t(level.x) * level.y;
	} while (level != Size2i(1, 1));
	if (pixels > (1u << 24) || !pyramid.reserve(pixels * sizeof(float))) {
		return;
	}
	const RID sampler = MaterialStorage::get_singleton()->sampler_rd_get_default(RSE::CANVAS_ITEM_TEXTURE_FILTER_NEAREST, RSE::CANVAS_ITEM_TEXTURE_REPEAT_DISABLED);
	RID set = UniformSetCacheRD::get_singleton()->get_cache(hierarchy_shader.version_get_shader(hierarchy_version, 0), 0,
			RD::Uniform(RD::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE, 0, Vector<RID>({ sampler, p_depth })),
			RD::Uniform(RD::UNIFORM_TYPE_STORAGE_BUFFER, 1, pyramid.rid));
	if (set.is_null()) {
		return;
	}
	RD *rd = RD::get_singleton();
	rd->draw_command_begin_label("GPU Scene hierarchical Z");
	RD::ComputeListID list = rd->compute_list_begin();
	rd->compute_list_bind_compute_pipeline(list, hierarchy_pipeline);
	rd->compute_list_bind_uniform_set(list, set, 0);
	level = p_size;
	uint32_t src = 0;
	uint32_t dst = 0;
	do {
		const uint32_t push[4] = { uint32_t(level.x), uint32_t(level.y), src, dst };
		level = (level + Size2i(1, 1)) / 2;
		if (dst) {
			rd->compute_list_add_barrier(list);
		}
		rd->compute_list_set_push_constant(list, push, sizeof(push));
		rd->compute_list_dispatch(list, (level.x + 7) / 8, (level.y + 7) / 8, 1);
		src = dst;
		dst += level.x * level.y;
	} while (level != Size2i(1, 1));
	rd->compute_list_end();
	const bool refined = _classify(p_visible, p_size);
	rd->draw_command_end_label();
	if (refined && !reported_hzb) {
		print_verbose("GPU Scene: current-frame HZB refinement.");
		reported_hzb = true;
	}
}

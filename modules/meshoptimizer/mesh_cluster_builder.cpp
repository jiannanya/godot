/**************************************************************************/
/*  mesh_cluster_builder.cpp                                              */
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

#include "mesh_cluster_builder.h"

#include "mesh_cluster.glsl.gen.h"

#include "core/io/marshalls.h"
#include "core/object/class_db.h"
#include "servers/rendering/rendering_device_binds.h"

#include <thirdparty/meshoptimizer/meshoptimizer.h>

Ref<StreamablePage> MeshClusterBuilder::_encode(const LocalVector<float> &p_vertices, const LocalVector<uint32_t> &p_indices, uint32_t p_children) {
	// Keep only vertices referenced by this level. Every page is independently decodable.
	PackedByteArray bytes;
	bytes.resize(16 + (p_vertices.size() + p_indices.size()) * 4);
	uint8_t *dst = bytes.ptrw();
	HashMap<uint32_t, uint32_t> remap;
	for (uint32_t index : p_indices) {
		if (remap.has(index)) {
			continue;
		}
		const uint32_t local = remap.size();
		remap.insert(index, local);
		for (uint32_t axis = 0; axis < 3; axis++) {
			encode_float(p_vertices[index * 3 + axis], dst + 16 + (local * 3 + axis) * 4);
		}
	}
	encode_uint32(PAGE_MAGIC, dst);
	encode_uint32(remap.size(), dst + 4);
	encode_uint32(p_indices.size(), dst + 8);
	encode_uint32(p_children, dst + 12);
	uint32_t offset = 16 + remap.size() * 12;
	for (uint32_t index : p_indices) {
		encode_uint32(remap[index], dst + offset);
		offset += 4;
	}
	bytes.resize(offset);
	Ref<StreamablePage> page;
	page.instantiate();
	page->set_data(bytes);
	return page;
}

Dictionary MeshClusterBuilder::build(const PackedVector3Array &p_vertices, const PackedInt32Array &p_indices) {
	ERR_FAIL_COND_V(p_vertices.is_empty() || p_indices.is_empty() || p_indices.size() % 3, Dictionary());
	ERR_FAIL_COND_V(p_vertices.size() > UINT32_MAX / 3 || p_indices.size() > INT32_MAX, Dictionary());
	constexpr uint32_t max_vertices = 64;
	constexpr uint32_t max_triangles = 124;
	constexpr uint32_t group_size = 4;

	LocalVector<float> positions;
	positions.resize(p_vertices.size() * 3);
	for (int64_t i = 0; i < p_vertices.size(); i++) {
		ERR_FAIL_COND_V(!p_vertices[i].is_finite(), Dictionary());
		for (int axis = 0; axis < 3; axis++) {
			positions[i * 3 + axis] = p_vertices[i][axis];
		}
	}
	for (int32_t index : p_indices) {
		ERR_FAIL_INDEX_V(index, p_vertices.size(), Dictionary());
	}
	LocalVector<meshopt_Meshlet> clusters;
	LocalVector<uint32_t> vertices;
	LocalVector<uint8_t> triangles;
	clusters.resize(meshopt_buildMeshletsBound(p_indices.size(), max_vertices, max_triangles));
	vertices.resize(p_indices.size());
	triangles.resize(p_indices.size());
	const uint32_t count = meshopt_buildMeshlets(clusters.ptr(), vertices.ptr(), triangles.ptr(),
			reinterpret_cast<const uint32_t *>(p_indices.ptr()), p_indices.size(), positions.ptr(), p_vertices.size(),
			3 * sizeof(float), max_vertices, max_triangles, 0.0f);
	TypedArray<StreamablePage> pages;
	Array groups;
	for (uint32_t start = 0; start < count; start += group_size) {
		const uint32_t end = MIN(count, start + group_size);
		const int64_t first_child = pages.size();
		HashMap<uint32_t, uint32_t> remap;
		LocalVector<float> group_positions;
		LocalVector<uint32_t> group_indices;
		AABB bounds;
		Array leaf_bounds;
		for (uint32_t i = start; i < end; i++) {
			const meshopt_Meshlet &cluster = clusters[i];
			LocalVector<uint32_t> leaf;
			AABB box;
			for (uint32_t j = 0; j < cluster.triangle_count * 3; j++) {
				const uint32_t index = vertices[cluster.vertex_offset + triangles[cluster.triangle_offset + j]];
				if (j == 0) {
					box.position = p_vertices[index];
				} else {
					box.expand_to(p_vertices[index]);
				}
				if (!remap.has(index)) {
					remap.insert(index, remap.size());
					for (int axis = 0; axis < 3; axis++) {
						group_positions.push_back(positions[3 * index + axis]);
					}
				}
				const uint32_t local = remap[index];
				group_indices.push_back(local);
				leaf.push_back(local);
			}
			bounds = i == start ? box : bounds.merge(box);
			leaf_bounds.push_back(box);
			pages.push_back(_encode(group_positions, leaf));
		}

		// Replace all siblings together. Locking the group boundary keeps adjacent groups compatible.
		LocalVector<uint32_t> coarse;
		coarse.resize(group_indices.size());
		float error = 0;
		uint32_t result = meshopt_simplify(coarse.ptr(), group_indices.ptr(), group_indices.size(), group_positions.ptr(),
				remap.size(), 3 * sizeof(float), MAX(3u, group_indices.size() / 6 * 3), 1.0f, meshopt_SimplifyLockBorder, &error);
		if (result == 0) {
			coarse = group_indices;
			error = 0;
		} else {
			coarse.resize(result);
		}
		const float scale = meshopt_simplifyScale(group_positions.ptr(), remap.size(), 3 * sizeof(float));
		Dictionary group;
		group["bounds"] = bounds;
		group["leaf_bounds"] = leaf_bounds;
		group["error"] = scale * error;
		group["first_child"] = first_child;
		group["child_count"] = end - start;
		group["parent"] = pages.size();
		groups.push_back(group);
		pages.push_back(_encode(group_positions, coarse, end - start));
	}
	Dictionary result;
	result["pages"] = pages;
	result["groups"] = groups;
	return result;
}

Ref<ArrayMesh> MeshClusterBuilder::decode(const Ref<StreamablePage> &p_page) {
	ERR_FAIL_COND_V(p_page.is_null(), Ref<ArrayMesh>());
	const PackedByteArray bytes = p_page->get_data();
	const uint8_t *src = bytes.ptr();
	ERR_FAIL_COND_V(bytes.size() < 16 || decode_uint32(src) != PAGE_MAGIC, Ref<ArrayMesh>());
	const uint32_t vertex_count = decode_uint32(src + 4);
	const uint32_t index_count = decode_uint32(src + 8);
	ERR_FAIL_COND_V(!vertex_count || vertex_count > 256 || !index_count || index_count > 4 * 124 * 3 || index_count % 3 ||
					bytes.size() != 16 + vertex_count * 12 + index_count * 4,
			Ref<ArrayMesh>());
	PackedVector3Array vertices;
	PackedInt32Array indices;
	vertices.resize(vertex_count);
	indices.resize(index_count);
	for (uint32_t i = 0; i < vertex_count; i++) {
		const uint8_t *v = src + 16 + 12 * i;
		Vector3 pos(decode_float(v), decode_float(v + 4), decode_float(v + 8));
		ERR_FAIL_COND_V(!pos.is_finite(), Ref<ArrayMesh>());
		vertices.set(i, pos);
	}
	for (uint32_t i = 0; i < index_count; i++) {
		const uint32_t index = decode_uint32(src + 16 + vertex_count * 12 + i * 4);
		ERR_FAIL_INDEX_V(index, vertex_count, Ref<ArrayMesh>());
		indices.set(i, index);
	}
	Array arrays;
	arrays.resize(Mesh::ARRAY_MAX);
	arrays[Mesh::ARRAY_VERTEX] = vertices;
	arrays[Mesh::ARRAY_INDEX] = indices;
	Ref<ArrayMesh> mesh;
	mesh.instantiate();
	mesh->add_surface_from_arrays(Mesh::PRIMITIVE_TRIANGLES, arrays);
	return mesh;
}

PackedInt32Array MeshClusterBuilder::select_offsets(const Ref<ResourcePagePool> &p_pool, const Ref<StreamablePage> &p_parent, const TypedArray<StreamablePage> &p_children, float p_projected_error, float p_pixel_threshold) {
	ERR_FAIL_COND_V(p_pool.is_null(), PackedInt32Array());
	PackedInt32Array selected;
	if (p_parent.is_null()) {
		return selected;
	}
	const PackedByteArray header = p_parent->get_data();
	ERR_FAIL_COND_V(header.size() < 16 || decode_uint32(header.ptr()) != PAGE_MAGIC, selected);
	const uint32_t expected = decode_uint32(header.ptr() + 12);
	ERR_FAIL_COND_V(expected > 4, selected);
	if (expected == p_children.size() && (p_projected_error > p_pixel_threshold || p_pixel_threshold <= 0)) {
		for (int i = 0; i < p_children.size(); i++) {
			Ref<StreamablePage> page = p_children[i];
			int64_t offset = page.is_valid() ? p_pool->get_offset(page) : -1;
			if (offset < 0 || page == p_parent || selected.has(offset)) {
				selected.clear();
				break;
			}
			selected.push_back(offset);
		}
	}
	if (selected.is_empty()) {
		int64_t offset = p_pool->get_offset(p_parent);
		if (offset >= 0) {
			selected.push_back(offset);
		}
	}
	return selected;
}

RID MeshClusterBuilder::create_raster_shader(RenderingDevice *p_device) {
	ERR_FAIL_NULL_V(p_device, RID());
	Ref<RDShaderFile> shader;
	shader.instantiate();
	if (shader->parse_versions_from_text(mesh_cluster_shader_glsl) != OK) {
		shader->print_errors("mesh_cluster");
		return RID();
	}
	return p_device->shader_create_from_spirv(shader->get_spirv_stages());
}

int MeshClusterBuilder::draw_group(const Ref<ResourcePagePool> &p_pool, int64_t p_list, const Ref<StreamablePage> &p_parent, const TypedArray<StreamablePage> &p_children, float p_projected_error, float p_pixel_threshold, const Projection &p_clip_from_local) {
	ERR_FAIL_COND_V(p_pool.is_null(), 0);
	RenderingDevice *rd = p_pool->get_device();
	ERR_FAIL_NULL_V(rd, 0);
	const PackedInt32Array offsets = select_offsets(p_pool, p_parent, p_children, p_projected_error, p_pixel_threshold);
	if (offsets.is_empty()) {
		return 0;
	}
	const bool coarse = offsets[0] == p_pool->get_offset(p_parent);
	struct PushConstant {
		float transform[16];
		uint32_t base;
		uint32_t vertices;
		uint32_t pad[2];
	} push = {};
	for (int i = 0; i < 16; i++) {
		push.transform[i] = p_clip_from_local[i / 4][i % 4];
	}
	// Validate the complete group before emitting any commands.
	ERR_FAIL_COND_V(offsets.size() > 4, 0);
	uint32_t vertices[4];
	uint32_t indices[4];
	for (int i = 0; i < offsets.size(); i++) {
		Ref<StreamablePage> page = coarse ? p_parent : Ref<StreamablePage>(p_children[i]);
		const PackedByteArray data = page->get_data();
		ERR_FAIL_COND_V(data.size() < 16 || decode_uint32(data.ptr()) != PAGE_MAGIC, 0);
		vertices[i] = decode_uint32(data.ptr() + 4);
		indices[i] = decode_uint32(data.ptr() + 8);
		ERR_FAIL_COND_V(!vertices[i] || vertices[i] > 256 || !indices[i] || indices[i] > 4 * 124 * 3 || indices[i] % 3 ||
						data.size() != 16 + vertices[i] * 12 + indices[i] * 4,
				0);
	}
	for (int i = 0; i < offsets.size(); i++) {
		push.base = offsets[i] / 4;
		push.vertices = vertices[i];
		rd->draw_list_set_push_constant(p_list, &push, sizeof(push));
		rd->draw_list_draw(p_list, false, 1, indices[i]);
	}
	return offsets.size();
}

void MeshClusterBuilder::_bind_methods() {
	ClassDB::bind_static_method("MeshClusterBuilder", D_METHOD("create_raster_shader", "device"), &MeshClusterBuilder::create_raster_shader);
	ClassDB::bind_static_method("MeshClusterBuilder", D_METHOD("draw_group", "pool", "draw_list", "parent", "children", "projected_error", "pixel_threshold", "clip_from_local"), &MeshClusterBuilder::draw_group);
	ClassDB::bind_static_method("MeshClusterBuilder", D_METHOD("build", "vertices", "indices"), &MeshClusterBuilder::build);
	ClassDB::bind_static_method("MeshClusterBuilder", D_METHOD("decode", "page"), &MeshClusterBuilder::decode);
	ClassDB::bind_static_method("MeshClusterBuilder", D_METHOD("select_offsets", "pool", "parent", "children", "projected_error", "pixel_threshold"), &MeshClusterBuilder::select_offsets);
}

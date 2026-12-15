/**************************************************************************/
/*  resource_page_pool.cpp                                                */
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

#include "resource_page_pool.h"

#include "core/object/callable_mp.h"
#include "core/object/class_db.h"
#include "servers/rendering/rendering_device.h"
#include "servers/rendering/rendering_server.h"

void StreamablePage::set_data(const PackedByteArray &p_data) {
	data = p_data;
	revision++;
	emit_changed();
}

void StreamablePage::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_data", "data"), &StreamablePage::set_data);
	ClassDB::bind_method(D_METHOD("get_data"), &StreamablePage::get_data);
	ADD_PROPERTY(PropertyInfo(Variant::PACKED_BYTE_ARRAY, "data", PROPERTY_HINT_NONE, "", PROPERTY_USAGE_STORAGE), "set_data", "get_data");
}

Error ResourcePagePool::initialize(RenderingDevice *p_device, int p_page_size, int p_capacity, int p_upload_bytes) {
	ERR_FAIL_NULL_V(p_device, ERR_INVALID_PARAMETER);
	ERR_FAIL_COND_V(buffer.is_valid(), ERR_ALREADY_IN_USE);
	ERR_FAIL_COND_V(p_page_size <= 0 || p_page_size % 4 || p_capacity <= 0 || p_capacity > (1 << 20) ||
					p_upload_bytes <= 0 || p_upload_bytes % 4 || int64_t(p_page_size) * p_capacity > (1 << 27),
			ERR_INVALID_PARAMETER);
	buffer = p_device->storage_buffer_create(p_page_size * p_capacity);
	if (buffer.is_null()) {
		return ERR_CANT_CREATE;
	}
	page_size = p_page_size;
	upload_limit = p_upload_bytes;
	device_id = p_device->get_instance_id();
	owner_thread = Thread::get_caller_id();
	slots.resize(p_capacity);
	for (int i = p_capacity - 1; i >= 0; i--) {
		available.push_back(i);
	}
	return OK;
}

RenderingDevice *ResourcePagePool::get_device() const {
	ERR_FAIL_COND_V(owner_thread != Thread::get_caller_id(), nullptr);
	return Object::cast_to<RenderingDevice>(ObjectDB::get_instance(device_id));
}

Dictionary ResourcePagePool::update(const TypedArray<StreamablePage> &p_pages) {
	RenderingDevice *device = get_device();
	ERR_FAIL_NULL_V(device, Dictionary());

	HashSet<ObjectID> desired;
	LocalVector<Ref<StreamablePage>> ordered;
	int rejected = 0;
	for (int i = 0; i < p_pages.size(); i++) {
		Ref<StreamablePage> page = p_pages[i];
		if (page.is_null() || desired.has(page->get_instance_id())) {
			continue;
		}
		const int64_t size = page->get_data().size();
		if (size <= 0 || size > page_size || size % 4 || ordered.size() == slots.size()) {
			rejected++;
			continue;
		}
		desired.insert(page->get_instance_id());
		ordered.push_back(page);
	}

	// Invalidate old mappings before reusing any slot. Later GPU consumers must be recorded
	// on this RD after update(), so RDG can order previous reads, new writes and subsequent reads.
	LocalVector<ObjectID> evicted;
	for (const KeyValue<ObjectID, uint32_t> &item : mapping) {
		if (!desired.has(item.key)) {
			evicted.push_back(item.key);
			available.push_back(item.value);
			slots[item.value] = Slot();
		}
	}
	for (ObjectID id : evicted) {
		mapping.erase(id);
	}

	uint32_t uploaded = 0;
	uint32_t ready = 0;
	uint32_t errors = 0;
	for (const Ref<StreamablePage> &page : ordered) {
		const ObjectID id = page->get_instance_id();
		if (!mapping.has(id)) {
			const uint32_t index = available[available.size() - 1];
			available.resize(available.size() - 1);
			mapping.insert(id, index);
		}
		const uint32_t index = mapping[id];
		Slot &slot = slots[index];
		if (slot.revision != page->get_revision()) {
			slot.revision = page->get_revision();
			slot.uploaded = 0;
		}
		const PackedByteArray data = page->get_data();
		const uint32_t bytes = MIN(uint32_t(data.size()) - slot.uploaded, upload_limit - uploaded);
		if (bytes > 0) {
			if (device->buffer_update(buffer, index * page_size + slot.uploaded, bytes, data.ptr() + slot.uploaded) != OK) {
				errors++;
				continue;
			}
			slot.uploaded += bytes;
			uploaded += bytes;
		}
		ready += slot.uploaded == uint32_t(data.size());
	}
	Dictionary stats;
	stats["uploaded_bytes"] = uploaded;
	stats["allocated_bytes"] = slots.size() * page_size;
	stats["ready"] = ready;
	stats["pending"] = ordered.size() - ready;
	stats["evicted"] = evicted.size();
	stats["rejected"] = rejected;
	stats["errors"] = errors;
	return stats;
}

int64_t ResourcePagePool::get_offset(const Ref<StreamablePage> &p_page) const {
	ERR_FAIL_COND_V(owner_thread != Thread::get_caller_id(), -1);
	ERR_FAIL_COND_V(p_page.is_null(), -1);
	const uint32_t *index = mapping.getptr(p_page->get_instance_id());
	if (!index) {
		return -1;
	}
	const Slot &slot = slots[*index];
	if (slot.revision != p_page->get_revision() || slot.uploaded != uint32_t(p_page->get_data().size())) {
		return -1;
	}
	return int64_t(*index) * page_size;
}

void ResourcePagePool::clear() {
	if (buffer.is_valid()) {
		RenderingDevice *device = Object::cast_to<RenderingDevice>(ObjectDB::get_instance(device_id));
		if (device) {
			if (Thread::get_caller_id() == owner_thread) {
				device->free_rid(buffer);
			} else if (device == RD::get_singleton() && RenderingServer::get_singleton()) {
				RenderingServer::get_singleton()->call_on_render_thread(callable_mp(device, &RenderingDevice::free_rid).bind(buffer));
			} else {
				ERR_FAIL_MSG("Release local GPU pages on their RenderingDevice thread.");
			}
		}
	}
	buffer = RID();
	device_id = ObjectID();
	owner_thread = 0;
	slots.clear();
	available.clear();
	mapping.clear();
}

ResourcePagePool::~ResourcePagePool() {
	clear();
}

void ResourcePagePool::_bind_methods() {
	ClassDB::bind_method(D_METHOD("initialize", "device", "page_size", "capacity", "upload_bytes"), &ResourcePagePool::initialize);
	ClassDB::bind_method(D_METHOD("update", "pages"), &ResourcePagePool::update);
	ClassDB::bind_method(D_METHOD("get_offset", "page"), &ResourcePagePool::get_offset);
	ClassDB::bind_method(D_METHOD("get_buffer"), &ResourcePagePool::get_buffer);
	ClassDB::bind_method(D_METHOD("clear"), &ResourcePagePool::clear);
}

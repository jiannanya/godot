/**************************************************************************/
/*  resource_page_pool.h                                                  */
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

#include "core/io/resource.h"
#include "core/os/thread.h"
#include "core/variant/typed_array.h"

class RenderingDevice;

// Serialized as an independent resource so the normal import, remapping, PCK and loader paths work.
class StreamablePage : public Resource {
	GDCLASS(StreamablePage, Resource);

	PackedByteArray data;
	uint64_t revision = 0;

protected:
	static void _bind_methods();

public:
	void set_data(const PackedByteArray &p_data);
	PackedByteArray get_data() const { return data; }
	uint64_t get_revision() const { return revision; }
};

// Single-device, fixed-stride page cache. All operations execute on the owning RD thread.
class ResourcePagePool : public RefCounted {
	GDCLASS(ResourcePagePool, RefCounted);

	struct Slot {
		uint64_t revision = 0;
		uint32_t uploaded = 0;
	};
	LocalVector<Slot> slots;
	HashMap<ObjectID, uint32_t> mapping;
	LocalVector<uint32_t> available;
	ObjectID device_id;
	Thread::ID owner_thread = 0;
	RID buffer;
	uint32_t page_size = 0;
	uint32_t upload_limit = 0;

protected:
	static void _bind_methods();

public:
	Error initialize(RenderingDevice *p_device, int p_page_size, int p_capacity, int p_upload_bytes);
	Dictionary update(const TypedArray<StreamablePage> &p_pages);
	int64_t get_offset(const Ref<StreamablePage> &p_page) const;
	RID get_buffer() const { return buffer; }
	RenderingDevice *get_device() const;
	void clear();
	~ResourcePagePool();
};

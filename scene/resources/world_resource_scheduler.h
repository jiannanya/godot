/**************************************************************************/
/*  world_resource_scheduler.h                                            */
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
#include "core/variant/typed_array.h"
#include "scene/resources/resource_page_pool.h"

// One instance per streaming domain. Cell dimensions and resource activation belong to the caller.
class WorldResourceScheduler : public RefCounted {
	GDCLASS(WorldResourceScheduler, RefCounted);

	struct Registration {
		int64_t bytes = 0;
		int priority = 0;
	};

	struct Candidate {
		String path;
		int64_t bytes = 0;
		int priority = 0;
		int distance = 0;
		enum Tier {
			REQUIRED,
			PREFETCH,
			RETAIN,
		} tier = REQUIRED;

		bool operator<(const Candidate &p_other) const;
	};

	struct Request {
		Ref<Resource> resource;
		int64_t bytes = 0;
		bool wanted = true;
		bool failed = false;
		bool is_pending() const { return resource.is_null() && !failed; }
	};

	using Cell = HashMap<String, Registration>;
	HashMap<Vector3i, Cell> cells;
	HashMap<String, Request> active;
	int64_t budget_bytes = 256 * 1024 * 1024;
	int max_in_flight = 4;
	int max_starts = 2;
	int max_completions = 4;
	int64_t request_byte_limit = 0;
	TypedArray<StreamablePage> resident_pages;
	bool updating = false;

	// An unchanged, settled area needs no spatial queries, sorting or loader calls.
	Dictionary idle_stats;
	Array idle_centers;
	Array idle_prefetch;
	int idle_load_radius = -1;
	int idle_keep_radius = -1;

	void _gather(const TypedArray<Vector3i> &p_centers, int p_load_radius, int p_keep_radius, bool p_prefetch, HashMap<String, Candidate> &r_candidates) const;

protected:
	static void _bind_methods();

public:
	void set_limits(int64_t p_budget_bytes, int p_max_in_flight, int p_max_starts, int p_max_completions);
	void add_resource(const Vector3i &p_cell, const String &p_path, int64_t p_estimated_bytes, int p_priority = 0);
	void remove_cell(const Vector3i &p_cell);
	void clear_cells();
	void set_request_byte_limit(int64_t p_bytes);
	TypedArray<StreamablePage> get_resident_pages() const;
	Dictionary update(const TypedArray<Vector3i> &p_centers, int p_load_radius, int p_keep_radius, const TypedArray<Vector3i> &p_prefetch = TypedArray<Vector3i>());
	Ref<Resource> get_resource(const String &p_path) const;
	PackedStringArray get_resident_paths() const;
	PackedStringArray get_failed_paths() const;
	void retry_failed();

	~WorldResourceScheduler();
};

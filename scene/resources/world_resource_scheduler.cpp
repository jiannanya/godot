/**************************************************************************/
/*  world_resource_scheduler.cpp                                          */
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

#include "world_resource_scheduler.h"

#include "core/io/resource_loader.h"
#include "core/object/class_db.h"
#include "core/os/thread.h"

bool WorldResourceScheduler::Candidate::operator<(const Candidate &p_other) const {
	if (tier != p_other.tier) {
		return tier < p_other.tier;
	}
	if (priority != p_other.priority) {
		return priority > p_other.priority;
	}
	if (distance != p_other.distance) {
		return distance < p_other.distance;
	}
	return path < p_other.path;
}

void WorldResourceScheduler::set_limits(int64_t p_budget_bytes, int p_max_in_flight, int p_max_starts, int p_max_completions) {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	ERR_FAIL_COND(p_budget_bytes < 0 || p_max_in_flight < 1 || p_max_starts < 1 || p_max_completions < 1);
	budget_bytes = p_budget_bytes;
	max_in_flight = p_max_in_flight;
	max_starts = p_max_starts;
	max_completions = p_max_completions;
	idle_load_radius = -1;
}

void WorldResourceScheduler::set_request_byte_limit(int64_t p_bytes) {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	ERR_FAIL_COND(p_bytes < 0);
	request_byte_limit = p_bytes;
	idle_load_radius = -1;
}

TypedArray<StreamablePage> WorldResourceScheduler::get_resident_pages() const {
	ERR_FAIL_COND_V(!Thread::is_main_thread(), TypedArray<StreamablePage>());
	return resident_pages.duplicate();
}

void WorldResourceScheduler::add_resource(const Vector3i &p_cell, const String &p_path, int64_t p_estimated_bytes, int p_priority) {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	ERR_FAIL_COND(p_estimated_bytes <= 0 || p_path.is_empty());
	const String path = ResourceUID::ensure_path(p_path).simplify_path();
	ERR_FAIL_COND(!path.begins_with("res://") && !path.begins_with("user://"));
	cells[p_cell].insert(path, { p_estimated_bytes, p_priority });
	idle_load_radius = -1;
}

void WorldResourceScheduler::remove_cell(const Vector3i &p_cell) {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	cells.erase(p_cell);
	idle_load_radius = -1;
}

void WorldResourceScheduler::clear_cells() {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	cells.clear();
	idle_load_radius = -1;
}

void WorldResourceScheduler::_gather(const TypedArray<Vector3i> &p_centers, int p_load_radius, int p_keep_radius, bool p_prefetch, HashMap<String, Candidate> &r_candidates) const {
	for (int i = 0; i < p_centers.size(); i++) {
		const Vector3i center = p_centers[i];
		for (int z = -p_keep_radius; z <= p_keep_radius; z++) {
			for (int y = -p_keep_radius; y <= p_keep_radius; y++) {
				for (int x = -p_keep_radius; x <= p_keep_radius; x++) {
					// Never wrap a distant cell around the signed coordinate boundary.
					const int64_t cx = int64_t(center.x) + x;
					const int64_t cy = int64_t(center.y) + y;
					const int64_t cz = int64_t(center.z) + z;
					if (cx < INT32_MIN || cx > INT32_MAX || cy < INT32_MIN || cy > INT32_MAX || cz < INT32_MIN || cz > INT32_MAX) {
						continue;
					}
					const Cell *cell = cells.getptr(Vector3i(cx, cy, cz));
					if (!cell) {
						continue;
					}
					const int distance = MAX(Math::abs(x), MAX(Math::abs(y), Math::abs(z)));
					for (const KeyValue<String, Registration> &item : *cell) {
						const Request *request = active.getptr(item.key);
						if (distance > p_load_radius && (!request || !request->wanted)) {
							continue;
						}
						Candidate candidate;
						candidate.path = item.key;
						candidate.bytes = item.value.bytes;
						candidate.priority = item.value.priority;
						candidate.distance = distance;
						candidate.tier = distance > p_load_radius ? Candidate::RETAIN : (p_prefetch ? Candidate::PREFETCH : Candidate::REQUIRED);
						Candidate *existing = r_candidates.getptr(item.key);
						if (!existing) {
							r_candidates.insert(item.key, candidate);
						} else {
							const int64_t bytes = MAX(existing->bytes, candidate.bytes);
							if (candidate < *existing) {
								*existing = candidate;
							}
							existing->bytes = bytes;
						}
					}
				}
			}
		}
	}
}

Dictionary WorldResourceScheduler::update(const TypedArray<Vector3i> &p_centers, int p_load_radius, int p_keep_radius, const TypedArray<Vector3i> &p_prefetch) {
	ERR_FAIL_COND_V(!Thread::is_main_thread() || updating, Dictionary());
	ERR_FAIL_COND_V(p_load_radius < 0 || p_keep_radius < p_load_radius || p_keep_radius > 16, Dictionary());
	if (idle_load_radius == p_load_radius && idle_keep_radius == p_keep_radius && idle_centers == p_centers && idle_prefetch == p_prefetch) {
		return idle_stats.duplicate();
	}
	idle_load_radius = -1;
	updating = true;

	HashMap<String, Candidate> candidates;
	_gather(p_centers, p_load_radius, p_keep_radius, false, candidates);
	_gather(p_prefetch, p_load_radius, p_load_radius, true, candidates);
	LocalVector<Candidate> ordered;
	for (const KeyValue<String, Candidate> &item : candidates) {
		ordered.push_back(item.value);
	}
	ordered.sort();

	// Collect finished requests before selection so a failure releases its reservation
	// to the next candidate during this update, even when no more I/O is pending.
	HashSet<String> completed;
	for (KeyValue<String, Request> &item : active) {
		if (int(completed.size()) >= max_completions) {
			break;
		}
		Request &request = item.value;
		// Several independent schedulers may poll the same load within a frame.
		// Never force the rendering server to sync as a side effect of polling.
		if (request.is_pending() && ResourceLoader::load_threaded_get_status(item.key, nullptr, false) != ResourceLoader::THREAD_LOAD_IN_PROGRESS) {
			request.resource = ResourceLoader::load_threaded_get(item.key);
			request.failed = request.resource.is_null();
			completed.insert(item.key);
		}
	}

	// Plan the preferred set independently of stale work. Otherwise the old area can
	// permanently occupy the entire budget and prevent a teleport from making progress.
	for (KeyValue<String, Request> &item : active) {
		item.value.wanted = false;
	}
	int64_t remaining = budget_bytes;
	resident_pages.clear();
	int rejected = 0;
	LocalVector<Candidate> queue;
	for (const Candidate &candidate : ordered) {
		Request *request = active.getptr(candidate.path);
		if (request && request->failed) {
			request->wanted = true;
			continue;
		}
		// The reservation is fixed until release, even when the same path enters another cell.
		const int64_t bytes = request ? request->bytes : candidate.bytes;
		if (bytes > remaining || (!request && request_byte_limit && bytes > request_byte_limit)) {
			rejected++;
			continue;
		}
		remaining -= bytes;
		if (request) {
			request->wanted = true;
			if (Object::cast_to<StreamablePage>(request->resource.ptr())) {
				resident_pages.push_back(request->resource);
			}
		} else {
			queue.push_back(candidate);
		}
	}

	int evicted = 0;
	int discarded = 0;
	int pending = 0;
	int64_t reserved = 0;
	int64_t resident = 0;
	LocalVector<String> remove;
	for (KeyValue<String, Request> &item : active) {
		Request &request = item.value;
		if (request.is_pending()) {
			pending++;
			reserved += request.bytes;
		} else if (!request.wanted && completed.has(item.key)) {
			discarded++;
			remove.push_back(item.key);
		} else if (request.failed) {
			if (!request.wanted) {
				remove.push_back(item.key);
			}
		} else if (!request.wanted && int(completed.size()) + evicted < max_completions) {
			evicted++;
			remove.push_back(item.key);
		} else {
			resident += request.bytes;
			reserved += request.bytes;
		}
	}
	for (const String &path : remove) {
		active.erase(path);
	}

	int started = 0;
	int64_t requested_bytes = 0;
	for (const Candidate &candidate : queue) {
		if (pending >= max_in_flight || started >= max_starts || candidate.bytes > budget_bytes - reserved ||
				(request_byte_limit && candidate.bytes > request_byte_limit - requested_bytes)) {
			break;
		}
		Request request;
		request.bytes = candidate.bytes;
		request.failed = ResourceLoader::load_threaded_request(candidate.path) != OK;
		if (!request.failed) {
			pending++;
			reserved += request.bytes;
		}
		active.insert(candidate.path, request);
		requested_bytes += candidate.bytes;
		started++;
	}
	updating = false;

	Dictionary stats;
	stats["started"] = started;
	stats["requested_bytes"] = requested_bytes;
	stats["completed"] = completed.size();
	stats["evicted"] = evicted;
	stats["discarded"] = discarded;
	stats["pending"] = pending;
	stats["queued"] = int(queue.size()) - started;
	stats["rejected"] = rejected;
	stats["resident_bytes"] = resident;
	stats["reserved_bytes"] = reserved;
	if (!pending && !started && completed.is_empty() && !evicted && queue.is_empty()) {
		// The caller can mutate input arrays and returned dictionaries between updates.
		idle_centers = p_centers.duplicate();
		idle_prefetch = p_prefetch.duplicate();
		idle_load_radius = p_load_radius;
		idle_keep_radius = p_keep_radius;
		idle_stats = stats.duplicate();
	}
	return stats;
}

Ref<Resource> WorldResourceScheduler::get_resource(const String &p_path) const {
	ERR_FAIL_COND_V(!Thread::is_main_thread(), Ref<Resource>());
	const Request *request = active.getptr(ResourceUID::ensure_path(p_path).simplify_path());
	return request && request->wanted ? request->resource : Ref<Resource>();
}

PackedStringArray WorldResourceScheduler::get_resident_paths() const {
	ERR_FAIL_COND_V(!Thread::is_main_thread(), PackedStringArray());
	PackedStringArray paths;
	for (const KeyValue<String, Request> &item : active) {
		if (item.value.wanted && item.value.resource.is_valid()) {
			paths.push_back(item.key);
		}
	}
	paths.sort();
	return paths;
}

PackedStringArray WorldResourceScheduler::get_failed_paths() const {
	ERR_FAIL_COND_V(!Thread::is_main_thread(), PackedStringArray());
	PackedStringArray paths;
	for (const KeyValue<String, Request> &item : active) {
		if (item.value.failed) {
			paths.push_back(item.key);
		}
	}
	paths.sort();
	return paths;
}

void WorldResourceScheduler::retry_failed() {
	ERR_FAIL_COND(!Thread::is_main_thread() || updating);
	idle_load_radius = -1;
	for (const String &path : get_failed_paths()) {
		active.erase(path);
	}
}

WorldResourceScheduler::~WorldResourceScheduler() {
	// For a nonblocking shutdown, update with empty centers until pending is zero.
	for (const KeyValue<String, Request> &item : active) {
		if (item.value.is_pending()) {
			ResourceLoader::load_threaded_get(item.key);
		}
	}
}

void WorldResourceScheduler::_bind_methods() {
	ClassDB::bind_method(D_METHOD("set_request_byte_limit", "bytes"), &WorldResourceScheduler::set_request_byte_limit);
	ClassDB::bind_method(D_METHOD("get_resident_pages"), &WorldResourceScheduler::get_resident_pages);
	ClassDB::bind_method(D_METHOD("set_limits", "budget_bytes", "max_in_flight", "max_starts", "max_completions"), &WorldResourceScheduler::set_limits);
	ClassDB::bind_method(D_METHOD("add_resource", "cell", "path", "estimated_bytes", "priority"), &WorldResourceScheduler::add_resource, DEFVAL(0));
	ClassDB::bind_method(D_METHOD("remove_cell", "cell"), &WorldResourceScheduler::remove_cell);
	ClassDB::bind_method(D_METHOD("clear_cells"), &WorldResourceScheduler::clear_cells);
	ClassDB::bind_method(D_METHOD("update", "centers", "load_radius", "keep_radius", "prefetch"), &WorldResourceScheduler::update, DEFVAL(TypedArray<Vector3i>()));
	ClassDB::bind_method(D_METHOD("get_resource", "path"), &WorldResourceScheduler::get_resource);
	ClassDB::bind_method(D_METHOD("get_resident_paths"), &WorldResourceScheduler::get_resident_paths);
	ClassDB::bind_method(D_METHOD("get_failed_paths"), &WorldResourceScheduler::get_failed_paths);
	ClassDB::bind_method(D_METHOD("retry_failed"), &WorldResourceScheduler::retry_failed);
}

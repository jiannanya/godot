extends SceneTree

const A := "res://a.tres"
const B := "res://b.tres"
const C := "res://c.tres"
const D := "res://d.tres"
const ORIGIN := Vector3i.ZERO
const NEXT := Vector3i(1, 0, 0)
const FAR := Vector3i(-50000, 2, 3)
var scheduler := WorldResourceScheduler.new()
var checks := 0
var failures := 0


func _initialize() -> void:
	run.call_deferred()


func check(condition: bool, label: String) -> void:
	checks += 1
	if not condition:
		printerr("Failed: ", label)
		failures += 1


func settle(centers: Array[Vector3i], keep := 0, prefetch: Array[Vector3i] = []) -> Dictionary:
	for i in 120:
		await process_frame
		var stats := scheduler.update(centers, 0, keep, prefetch)
		check(stats.started <= 1 and stats.evicted + stats.completed <= 1, "per-tick limits")
		if stats.pending == 0 and stats.queued == 0 and stats.evicted == 0 and stats.started == 0:
			return stats
	check(false, "scheduler did not converge")
	return {}


func run() -> void:
	for path in [A, B, C, D]:
		var asset := Gradient.new()
		asset.resource_name = path
		check(ResourceSaver.save(asset, path) == OK, "write synthetic asset")

	scheduler.set_limits(20, 2, 1, 1)
	scheduler.add_resource(ORIGIN, A, 10)
	scheduler.add_resource(ORIGIN, B, 10, 2)
	scheduler.add_resource(NEXT, B, 10, 2)
	scheduler.add_resource(FAR, C, 15, 100)
	scheduler.add_resource(FAR, D, 99, 1000)
	var stats := scheduler.update([ORIGIN, NEXT], 0, 1, [FAR])
	check(stats.started == 1 and stats.queued == 1 and stats.rejected == 2, "deduplicate and prioritize")
	check(stats.reserved_bytes == 10 and stats.pending == 1, "reserve before completion")
	stats = await settle([ORIGIN, NEXT], 1, [FAR])
	check(scheduler.get_resident_paths() == PackedStringArray([A, B]), "demand before prediction")
	check(stats.resident_bytes == 20 and stats.reserved_bytes == 20, "charge shared resource once")
	check(scheduler.get_resource(B).resource_name == B, "return actual loaded resource")
	stats = await settle([NEXT], 1)
	check(scheduler.get_resource(A) != null, "retain existing resource in outer ring")
	stats = await settle([NEXT], 0)
	check(scheduler.get_resource(A) == null and stats.resident_bytes == 10, "release outside ring")
	stats = await settle([NEXT], 1)
	check(scheduler.get_resource(A) == null, "outer ring does not initiate a load")

	scheduler.set_limits(10, 1, 1, 1)
	stats = await settle([ORIGIN])
	check(scheduler.get_resident_paths() == PackedStringArray([B]), "priority under budget")
	scheduler.remove_cell(ORIGIN)
	stats = await settle([])
	check(stats.reserved_bytes == 0, "drain before rapid travel")
	scheduler.set_limits(20, 1, 1, 1)
	stats = scheduler.update([NEXT], 0, 0)
	check(stats.pending == 1, "request before teleport")
	var discarded := 0
	for i in 120:
		await process_frame
		stats = scheduler.update([FAR], 0, 0)
		discarded += stats.discarded
		check(stats.reserved_bytes <= 20 and stats.pending <= 1, "limits across stale requests")
		check(scheduler.get_resource(B) == null, "obsolete resource never published")
		if stats.pending == 0 and stats.queued == 0:
			break
	check(discarded == 1 and scheduler.get_resident_paths() == PackedStringArray([C]), "teleport recovery")
	scheduler.clear_cells()
	stats = await settle([FAR])
	check(stats.reserved_bytes == 0 and scheduler.get_resident_paths().is_empty(), "clear index")
	scheduler.add_resource(FAR, C, 15)
	stats = await settle([], 0, [FAR])
	check(stats.resident_bytes == 15, "prefetch without a current observer")
	scheduler.set_limits(0, 1, 1, 1)
	stats = await settle([FAR])
	check(stats.reserved_bytes == 0, "lowering budget evicts held resources")

	# A second client for the same path must retain its own ResourceLoader reference.
	check(ResourceLoader.load_threaded_request(A) == OK, "external loader")
	var other := WorldResourceScheduler.new()
	other.add_resource(ORIGIN, A, 10)
	other.update([ORIGIN], 0, 0)
	other = null
	check(ResourceLoader.load_threaded_get(A) != null, "balanced destruction during I/O")

	# A stable observer must not depend on caller-owned arrays or statistics.
	var centers: Array[Vector3i] = [ORIGIN]
	scheduler.clear_cells()
	scheduler.set_limits(10, 1, 1, 1)
	for i in 100000:
		scheduler.add_resource(Vector3i(i, 0, 0), A, 10)
	stats = await settle(centers)
	stats = scheduler.update(centers, 0, 0)
	stats.reserved_bytes = 0
	check(scheduler.update(centers, 0, 0).reserved_bytes == 10, "isolated stable stats")
	centers[0] = FAR
	check(scheduler.update(centers, 0, 0).evicted == 1, "mutated center invalidates cached area")
	scheduler.update(centers, 0, 0)
	scheduler.add_resource(FAR, A, 10)
	check(scheduler.update(centers, 0, 0).started == 1, "new registration invalidates cached area")
	stats = await settle(centers)
	scheduler.clear_cells()
	stats = await settle([])
	check(stats.reserved_bytes == 0, "large index drained")

	# Failure must not permanently starve lower-priority requests or retry every frame.
	var missing := "res://intentionally_missing.tres"
	scheduler.add_resource(ORIGIN, missing, 10, 10)
	scheduler.add_resource(ORIGIN, A, 10)
	stats = await settle([ORIGIN])
	check(scheduler.get_failed_paths() == PackedStringArray([missing]), "report failed load")
	check(scheduler.get_resident_paths() == PackedStringArray([A]), "failed request frees its reservation")
	check(ResourceSaver.save(Gradient.new(), missing) == OK, "repair synthetic asset")
	scheduler.retry_failed()
	stats = await settle([ORIGIN])
	check(scheduler.get_resource(missing) != null and scheduler.get_failed_paths().is_empty(), "explicit retry")
	print("RESULT ", JSON.stringify({"checks": checks, "failures": failures}))
	quit(int(failures != 0))

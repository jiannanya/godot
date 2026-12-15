extends SceneTree

const COUNT := 32768
const WARMUP := 60
const SAMPLES := 180


func _initialize() -> void:
	run.call_deferred()


func distribution(values: Array[float]) -> Array:
	values.sort()
	return [values[values.size() / 2], values[values.size() * 95 / 100]]


func run() -> void:
	var view := SubViewport.new()
	view.size = Vector2i(1280, 720)
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	view.own_world_3d = true
	root.add_child(view)
	var rid := view.get_viewport_rid()
	RenderingServer.viewport_set_measure_render_time(rid, true)
	var camera := Camera3D.new()
	camera.position.z = 10
	view.add_child(camera)
	var mesh := SphereMesh.new()
	mesh.radial_segments = 8
	mesh.rings = 4
	mesh.radius = 0.035
	mesh.height = 0.07
	var material := StandardMaterial3D.new()
	material.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mesh.material = material
	var batch := MultiMesh.new()
	batch.transform_format = MultiMesh.TRANSFORM_3D
	batch.mesh = mesh
	batch.instance_count = COUNT
	var node := MultiMeshInstance3D.new()
	node.multimesh = batch
	view.add_child(node)
	var results := {"driver": RenderingServer.get_current_rendering_driver_name(), "device": RenderingServer.get_video_adapter_name()}
	for sparse in [true, false]:
		for i in COUNT:
			var x := (i % 256 - 128) * 0.08
			var y := (i / 256 - 64) * 0.08
			if sparse and i % 64 != 0:
				x += 200.0 if i % 2 == 0 else -200.0
			batch.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(x, y, 0)))
		var gpu: Array[float] = []
		var cpu: Array[float] = []
		for frame in WARMUP + SAMPLES:
			await RenderingServer.frame_post_draw
			if frame >= WARMUP:
				gpu.append(RenderingServer.viewport_get_measured_render_time_gpu(rid))
				cpu.append(RenderingServer.viewport_get_measured_render_time_cpu(rid))
		if gpu.min() <= 0:
			quit(3)
			return
		results["sparse" if sparse else "dense"] = {"gpu_ms": distribution(gpu), "cpu_ms": distribution(cpu)}
	print("RESULT ", JSON.stringify(results))
	quit()

extends SceneTree

const WARMUP := 45
const SAMPLES := 120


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
	view.add_child(Camera3D.new())
	var mesh := SphereMesh.new()
	mesh.radial_segments = 32
	mesh.rings = 16
	mesh.radius = 0.085
	mesh.height = 0.17
	var mat := StandardMaterial3D.new()
	mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mesh.material = mat
	for i in 4096:
		var item := MeshInstance3D.new()
		item.mesh = mesh
		item.position = Vector3((i % 64 - 32) * 0.2, (i / 64 - 32) * 0.2, -10)
		view.add_child(item)
	var wall := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = Vector3(5, 5, 0.1)
	box.material = mat
	wall.mesh = box
	wall.position.z = -3
	view.add_child(wall)
	var results := {"driver": RenderingServer.get_current_rendering_driver_name(), "device": RenderingServer.get_video_adapter_name()}
	for hidden in [true, false]:
		wall.visible = hidden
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
		results["hidden" if hidden else "open"] = {"gpu_ms": distribution(gpu), "cpu_ms": distribution(cpu)}
	print("RESULT ", JSON.stringify(results))
	quit()

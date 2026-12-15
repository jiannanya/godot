extends Node3D

const WARMUP := 120
const SAMPLES := 480
const CASES := ["direct", "shadows", "batch", "grid", "ssr", "fog", "sdfgi", "sdfgi_still",
		"sdfgi2", "sdfgi_half", "combined", "fsr2", "tuned"]
var frame := 0
var last_us := 0
var interval: Array[float] = []
var gpu: Array[float] = []
var cpu: Array[float] = []
var calls: Array[float] = []
var primitives: Array[float] = []
var view: SubViewport
var camera: Camera3D
var result := {}
var tracked: RigidBody3D


func _ready() -> void:
	var args := OS.get_cmdline_user_args()
	set_process(false)
	set_physics_process(false)
	if args.size() != 2:
		get_tree().quit(2)
		return
	result = {"case": args[1], "mode": args[0], "samples": SAMPLES, "version": Engine.get_version_info().hash}
	if args[0] == "physics" and args[1].is_valid_int() and int(args[1]) in [0, 512, 2048, 8192]:
		setup_physics(int(args[1]))
		set_physics_process(true)
	elif args[0] == "gpu" and args[1] in CASES and RenderingServer.get_rendering_device():
		record_device()
		setup_render(args[1])
		set_process(true)
	elif args[0] == "rd" and args[1] == "indirect" and RenderingServer.get_rendering_device():
		record_device()
		check_indirect()
	else:
		get_tree().quit(2)


func setup_physics(count: int) -> void:
	var floor_body := StaticBody3D.new()
	var floor_collider := CollisionShape3D.new()
	var floor_shape := BoxShape3D.new()
	floor_shape.size = Vector3(200, 1, 200)
	floor_collider.shape = floor_shape
	floor_body.add_child(floor_collider)
	floor_body.position.y = -0.5
	add_child(floor_body)
	var box := BoxShape3D.new()
	box.size = Vector3.ONE * 0.48
	# Eight layers of boxes, 8x8, 16x16 or 32x32 columns.
	var side := int(sqrt(count / 8.0))
	for i in count:
		var body := RigidBody3D.new()
		var collider := CollisionShape3D.new()
		collider.shape = box
		body.add_child(collider)
		body.can_sleep = false
		body.position = Vector3((i % side) * 0.51, 0.4 + floori(i / float(side * side)) * 0.49,
				(floori(i / float(side)) % side) * 0.51)
		add_child(body)
		if i == 0:
			tracked = body


func record_device() -> void:
	var rd := RenderingServer.get_rendering_device()
	result["gpu"] = RenderingServer.get_video_adapter_name()
	result["driver"] = RenderingServer.get_current_rendering_driver_name()
	result["renderer"] = RenderingServer.get_current_rendering_method()
	result["rq"] = rd.has_feature(RenderingDevice.SUPPORTS_RAY_QUERY)
	result["rt_pipeline"] = rd.has_feature(RenderingDevice.SUPPORTS_RAYTRACING_PIPELINE)


func check_indirect() -> void:
	# No driver API. One compute list writes group counts, a second consumes them.
	var rd := RenderingServer.create_local_rendering_device()
	if rd == null:
		get_tree().quit(5)
		return
	var counts := rd.storage_buffer_create(16, PackedInt32Array([0, 0, 0, 0]).to_byte_array(),
			RenderingDevice.STORAGE_BUFFER_USAGE_DISPATCH_INDIRECT)
	var output := rd.storage_buffer_create(260, PackedInt32Array(range(65)).to_byte_array())
	var resources: Array[RID] = [counts, output]
	var source := RDShaderSource.new()
	source.source_compute = """#version 450
layout(local_size_x = 8) in;
layout(set = 0, binding = 0, std430) writeonly buffer OutputData { uint data[]; };
void main() {
	uint id = gl_GlobalInvocationID.x;
	if (id == 0u) { data[0] = 8u; data[1] = 1u; data[2] = 1u; }
}"""
	for stage in 2:
		if stage == 1:
			source.source_compute = """#version 450
layout(local_size_x = 8) in;
layout(set = 0, binding = 0, std430) writeonly buffer OutputData { uint data[]; };
void main() {
	uint id = gl_GlobalInvocationID.x;
	if (id < 65u) { data[id] = (id + 1u) * 13u; }
}"""
		var spirv := rd.shader_compile_spirv_from_source(source)
		if not spirv.compile_error_compute.is_empty():
			push_error(spirv.compile_error_compute)
			get_tree().quit(6)
			return
		var shader := rd.shader_create_from_spirv(spirv)
		var pipeline := rd.compute_pipeline_create(shader)
		var binding := RDUniform.new()
		binding.binding = 0
		binding.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		binding.add_id(counts if stage == 0 else output)
		var bindings := rd.uniform_set_create([binding], shader, 0)
		resources.append_array([shader, pipeline, bindings])
		var cmd := rd.compute_list_begin()
		rd.compute_list_bind_compute_pipeline(cmd, pipeline)
		rd.compute_list_bind_uniform_set(cmd, bindings, 0)
		if stage == 0:
			rd.compute_list_dispatch(cmd, 1, 1, 1)
		else:
			rd.compute_list_dispatch_indirect(cmd, counts, 0)
		rd.compute_list_end()
	rd.submit()
	rd.sync() # Read back once for correctness. Never do this in the frame loop.
	var values := rd.buffer_get_data(output).to_int32_array()
	resources.reverse()
	for resource in resources:
		rd.free_rid(resource)
	rd.free()
	if values.size() != 65 or values[64] != 64:
		get_tree().quit(7)
		return
	for i in 64:
		if values[i] != (i + 1) * 13:
			get_tree().quit(8)
			return
	result["samples"] = 1
	result["validated_elements"] = 64
	result["guard_unchanged"] = true
	print("PROBE ", JSON.stringify(result))
	get_tree().quit()


func setup_render(which: String) -> void:
	view = SubViewport.new()
	view.size = Vector2i(1920, 1080)
	view.own_world_3d = true
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	if which == "fsr2":
		view.scaling_3d_mode = Viewport.SCALING_3D_MODE_FSR2
		view.scaling_3d_scale = 2.0 / 3.0
	else:
		view.use_taa = true
	add_child(view)
	RenderingServer.viewport_set_measure_render_time(view.get_viewport_rid(), true)
	camera = Camera3D.new()
	var env := Environment.new()
	env.background_mode = Environment.BG_COLOR
	env.background_color = Color(0.35, 0.45, 0.6)
	env.tonemap_mode = Environment.TONE_MAPPER_AGX
	var combined := which in ["combined", "fsr2", "tuned"]
	env.ssr_enabled = combined or which == "ssr"
	env.volumetric_fog_enabled = combined or which == "fog"
	env.sdfgi_cascades = 2 if which in ["sdfgi2", "tuned"] else 3
	env.sdfgi_enabled = combined or which.begins_with("sdfgi")
	result["half_gi"] = ProjectSettings.get_setting("rendering/global_illumination/gi/use_half_resolution")
	result["cascades"] = env.sdfgi_cascades if env.sdfgi_enabled else 0
	camera.environment = env
	view.add_child(camera)
	camera.current = true
	var sun := DirectionalLight3D.new()
	sun.rotation_degrees = Vector3(-48, 32, 0)
	sun.shadow_enabled = which != "direct"
	sun.directional_shadow_max_distance = 100.0
	view.add_child(sun)
	for i in 12:
		var bulb := OmniLight3D.new()
		bulb.position = Vector3(16 * cos(i * TAU / 12), 5, 16 * sin(i * TAU / 12))
		bulb.light_color = Color.from_hsv(i / 12.0, 0.55, 1)
		bulb.light_energy = 4
		bulb.omni_range = 10
		view.add_child(bulb)
	var material := StandardMaterial3D.new()
	material.metallic = 0.4
	material.roughness = 0.24
	var ground := MeshInstance3D.new()
	var plane := BoxMesh.new()
	plane.size = Vector3(100, 1, 100)
	plane.material = material
	ground.mesh = plane
	ground.position.y = -0.5
	ground.gi_mode = GeometryInstance3D.GI_MODE_STATIC
	view.add_child(ground)
	var sphere := SphereMesh.new()
	sphere.radial_segments = 24
	sphere.rings = 12
	sphere.material = material
	var groups: Array[MultiMesh] = []
	var group_count := 25 if which in ["grid", "tuned"] else (1 if which == "batch" else 0)
	for g in group_count:
		var group := MultiMesh.new()
		group.mesh = sphere
		group.transform_format = MultiMesh.TRANSFORM_3D
		group.instance_count = 64 if group_count == 25 else 1600
		groups.append(group)
	for i in 1600:
		var x := i % 40
		var z := floori(i / 40.0)
		var pos := Vector3((x - 19.5) * 1.4, 0.6 + (i * 7 % 13) * 0.25, (z - 19.5) * 1.4)
		if group_count == 25:
			var bucket := floori(x / 8.0) + floori(z / 8.0) * 5
			groups[bucket].set_instance_transform(x % 8 + (z % 8) * 8, Transform3D(Basis.IDENTITY, pos))
		elif group_count == 1:
			groups[0].set_instance_transform(i, Transform3D(Basis.IDENTITY, pos))
		else:
			var item := MeshInstance3D.new()
			item.mesh = sphere
			item.gi_mode = GeometryInstance3D.GI_MODE_STATIC
			item.position = pos
			view.add_child(item)
	for group in groups:
		var batch := MultiMeshInstance3D.new()
		batch.multimesh = group
		batch.gi_mode = GeometryInstance3D.GI_MODE_STATIC
		view.add_child(batch)


func sample_interval() -> void:
	var now := Time.get_ticks_usec()
	if frame >= WARMUP:
		interval.append((now - last_us) / 1000.0)
	last_us = now


func _process(_delta: float) -> void:
	sample_interval()
	var angle := TAU * (frame - WARMUP) / SAMPLES
	if result["case"] == "sdfgi_still":
		angle = 0.0
	camera.position = Vector3(33 * cos(angle), 9, 33 * sin(angle))
	camera.look_at(Vector3(0, 1, 0))
	if frame >= WARMUP:
		var rid := view.get_viewport_rid()
		gpu.append(RenderingServer.viewport_get_measured_render_time_gpu(rid))
		cpu.append(RenderingServer.viewport_get_measured_render_time_cpu(rid))
		calls.append(float(RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TOTAL_DRAW_CALLS_IN_FRAME)))
		primitives.append(float(RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TOTAL_PRIMITIVES_IN_FRAME)))
	frame += 1
	if frame == WARMUP + SAMPLES:
		if gpu.min() <= 0 or calls.min() <= 0:
			get_tree().quit(3)
			return
		result["gpu_ms"] = distribution(gpu)
		result["vp_cpu_ms"] = distribution(cpu)
		result["draws_p50"] = distribution(calls)[0]
		result["primitives_p50"] = distribution(primitives)[0]
		finish()


func _physics_process(_delta: float) -> void:
	sample_interval()
	frame += 1
	if frame == WARMUP + SAMPLES:
		if tracked:
			result["first_y"] = tracked.position.y
			if tracked.position.y >= 0.39 or tracked.position.y < 0.18:
				get_tree().quit(4)
				return
		finish()


func distribution(values: Array[float]) -> Array:
	values.sort()
	var output := []
	for p in [0.5, 0.95, 0.99]:
		output.append(snappedf(values[ceili(p * values.size()) - 1], 0.001))
	return output


func finish() -> void:
	result["interval_ms"] = distribution(interval)
	print("PROBE ", JSON.stringify(result))
	get_tree().quit()

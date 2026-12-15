extends SceneTree

const COUNT := 259
const OFFSET := 3
const GUARD := -197
const BOUNDS := AABB(Vector3(-0.25, -0.5, -0.75), Vector3(1, 1, 2))


func _initialize() -> void:
	run.call_deferred()


# Independent reference using all eight transformed corners instead of the shader's support radius.
func intersects(transform: Transform3D, planes: Array[Plane]) -> bool:
	for plane in planes:
		var outside := true
		for corner in 8:
			if not plane.is_point_over(transform * BOUNDS.get_endpoint(corner)):
				outside = false
				break
		if outside:
			return false
	return true


func run() -> void:
	var rd := RenderingServer.create_local_rendering_device()
	var source := RDShaderSource.new()
	source.source_compute = FileAccess.get_file_as_string("res://kernel.txt").replace("#[compute]", "").replace("#VERSION_DEFINES", "")
	var spirv := rd.shader_compile_spirv_from_source(source)
	if not spirv.compile_error_compute.is_empty():
		push_error(spirv.compile_error_compute)
		quit(1)
		return
	var shader := rd.shader_create_from_spirv(spirv)
	var pipeline := rd.compute_pipeline_create(shader)
	var planes: Array[Plane] = []
	var params := PackedFloat32Array()
	for axis in [Vector3.RIGHT, Vector3.UP, Vector3.BACK]:
		for sign_value in [-1.0, 1.0]:
			var normal: Vector3 = axis * sign_value
			planes.append(Plane(normal, 3.0))
			params.append_array([normal.x, normal.y, normal.z, 3.0])
	var center := BOUNDS.get_center()
	var half_size := BOUNDS.size * 0.5
	params.append_array([center.x, center.y, center.z, 0, half_size.x, half_size.y, half_size.z, 0])
	var push := params.to_byte_array()
	push.encode_u32(108, COUNT)
	push.encode_u32(124, 1)

	var expected := PackedInt32Array()
	var rows := PackedFloat32Array()
	rows.resize(20 * OFFSET)
	for i in COUNT:
		var x := (i % 13 - 6) * 0.875
		var y := (i % 9 - 4) * 1.25
		var z := (i % 7 - 3) * 1.5
		var sx := -1.0 if i % 2 == 0 else 1.0
		var basis := Basis(Vector3(sx, 0.5, 0), Vector3(0.25, 1.5, 0), Vector3(0, 0.25, 2.0))
		var transform := Transform3D(basis, Vector3(x, y, z))
		if intersects(transform, planes):
			expected.append(i)
		rows.append_array([sx, 0.25, 0, x, 0.5, 1.5, 0.25, y, 0, 0, 2, z, 0, 0, 0, 0, 0, 0, 0, 0])

	var output := PackedInt32Array()
	output.resize(COUNT + 2)
	output.fill(GUARD)
	var commands := PackedInt32Array([GUARD, 0, 0, 0, 0, 0, 0, GUARD, 36, 0, 0, 0, 0, OFFSET, 5, 1])
	var bindings: Array[RDUniform] = []
	var buffers: Array[RID] = []
	for bytes in [rows.to_byte_array(), output.to_byte_array(), commands.to_byte_array()]:
		var buffer := rd.storage_buffer_create(bytes.size(), bytes)
		var binding := RDUniform.new()
		binding.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
		binding.binding = bindings.size()
		binding.add_id(buffer)
		bindings.append(binding)
		buffers.append(buffer)
	var uniforms := rd.uniform_set_create(bindings, shader, 0)
	var list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(list, pipeline)
	rd.compute_list_bind_uniform_set(list, uniforms, 0)
	rd.compute_list_set_push_constant(list, push, push.size())
	rd.compute_list_dispatch(list, (COUNT + 63) / 64, 1, 1)
	rd.compute_list_end()
	rd.submit()
	rd.sync()
	var ids := rd.buffer_get_data(buffers[1]).to_int32_array()
	var actual_commands := rd.buffer_get_data(buffers[2]).to_int32_array()
	for rid in [uniforms, pipeline, shader] + buffers:
		rd.free_rid(rid)
	rd.free()

	var actual := ids.slice(1, 1 + expected.size())
	actual.sort()
	commands[9] = expected.size()
	var correct := actual == expected and actual_commands == commands and ids[0] == GUARD
	for i in range(1 + expected.size(), ids.size()):
		correct = correct and ids[i] == GUARD
	print("RESULT ", JSON.stringify({"driver": RenderingServer.get_current_rendering_driver_name(), "visible": expected.size(), "candidates": COUNT, "correct": correct}))
	quit(int(not correct))

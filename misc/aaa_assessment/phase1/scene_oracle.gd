extends SceneTree

var rd: RenderingDevice
var resources: Array[RID] = []


func _initialize() -> void:
	run.call_deferred()


func keep(rid: RID) -> RID:
	resources.append(rid)
	return rid


func storage(data: PackedByteArray) -> RID:
	return keep(rd.storage_buffer_create(data.size(), data))


func kernel(name: String, bindings: Array) -> Array:
	var source := RDShaderSource.new()
	source.source_compute = FileAccess.get_file_as_string("res://" + name + ".txt").replace("#[compute]", "").replace("#VERSION_DEFINES", "")
	var spirv := rd.shader_compile_spirv_from_source(source)
	if not spirv.compile_error_compute.is_empty():
		push_error(spirv.compile_error_compute)
	var shader := keep(rd.shader_create_from_spirv(spirv))
	var uniforms: Array[RDUniform] = []
	for resource in bindings:
		var uniform := RDUniform.new()
		uniform.binding = uniforms.size()
		if resource is Array:
			uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_SAMPLER_WITH_TEXTURE
			uniform.add_id(resource[0])
			uniform.add_id(resource[1])
		else:
			uniform.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
			uniform.add_id(resource)
		uniforms.append(uniform)
	return [keep(rd.compute_pipeline_create(shader)), keep(rd.uniform_set_create(uniforms, shader, 0))]


func dispatch(program: Array, params: PackedByteArray) -> void:
	var list := rd.compute_list_begin()
	rd.compute_list_bind_compute_pipeline(list, program[0])
	rd.compute_list_bind_uniform_set(list, program[1], 0)
	rd.compute_list_set_push_constant(list, params, params.size())
	rd.compute_list_dispatch(list, 1, 1, 1)
	rd.compute_list_end()


func run() -> void:
	rd = RenderingServer.create_local_rendering_device()
	var fmt := RDTextureFormat.new()
	fmt.format = RenderingDevice.DATA_FORMAT_R32_SFLOAT
	fmt.width = 9
	fmt.height = 7
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_SAMPLING_BIT
	var depth := PackedFloat32Array()
	depth.resize(63)
	depth.fill(0.8)
	depth[62] = 0.0
	var texture := keep(rd.texture_create(fmt, RDTextureView.new(), [depth.to_byte_array()]))
	var sampler := keep(rd.sampler_create(RDSamplerState.new()))
	var empty := PackedFloat32Array()
	empty.resize(30)
	empty.fill(-1.0)
	var pyramid := storage(empty.to_byte_array())
	var reduce := kernel("scene_hierarchy", [[sampler, texture], pyramid])
	var objects := PackedFloat32Array()
	# Occluded, equal-depth, over the single clear texel, and crossing the near plane.
	for entry in [Vector4(-0.65, -0.6, 0.2, 4), Vector4(-0.65, -0.6, 0.78, 4), Vector4(0.85, 0.8, 0.2, 1), Vector4(-0.6, -0.5, 0.995, 1)]:
		objects.append_array([entry.x, entry.y, entry.z, entry.w, 0.02, 0.02, 0.02, 0, 0, 0, 0, 0])
	var refs := PackedInt32Array([0, 0, 0, 2, 1, 0, 1, 2, 2, 0, 2, 2, 3, 0, 3, 2])
	var draws := PackedInt32Array([36, 0, 0, 0, 0, 0, 0, 0, 12, 0, 0, 0, 0, 4, 0, 0]).to_byte_array()
	draws.encode_float(56, 0.25)
	var commands := storage(draws)
	var visible := storage(PackedInt32Array([-1, -1, -1, -1, -1, -1, -1, -1, -1]).to_byte_array())
	var classify := kernel("scene_visibility", [storage(objects.to_byte_array()), storage(refs.to_byte_array()), commands, visible, pyramid])
	var push := PackedByteArray()
	push.resize(112)
	for i in 4:
		push.encode_float(20 * i, 1.0)
	push.encode_u32(76, 4)
	push.encode_float(92, 0.5)
	push.encode_u32(96, 9)
	push.encode_u32(100, 7)
	push.encode_u32(104, 1)
	for level in [[9, 7, 0, 0], [5, 4, 0, 20], [3, 2, 20, 26], [2, 1, 26, 28]]:
		dispatch(reduce, PackedInt32Array(level).to_byte_array())
	dispatch(classify, push)
	rd.submit()
	rd.sync()
	var pixels := rd.buffer_get_data(pyramid).to_float32_array()
	var result := rd.buffer_get_data(commands).to_int32_array()
	var ids := rd.buffer_get_data(visible).to_int32_array()
	var low := ids.slice(4, 6)
	low.sort()
	var ok := result[1] == 1 and result[9] == 2 and ids[0] == 1 and low == PackedInt32Array([2, 3])
	ok = ok and ids[1] == -1 and ids[6] == -1 and ids[8] == -1
	for i in pixels.size():
		var expected := 0.0 if i in [19, 25, 27, 28] else ( -1.0 if i == 29 else 0.8)
		ok = ok and is_equal_approx(pixels[i], expected)
	resources.reverse()
	for rid in resources:
		rd.free_rid(rid)
	rd.free()
	print("RESULT ", JSON.stringify({"driver": RenderingServer.get_current_rendering_driver_name(), "correct": ok, "lod_counts": [result[1], result[9]], "ids": Array(ids), "top": pixels[28]}))
	quit(int(not ok))

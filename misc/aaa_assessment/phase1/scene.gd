extends SceneTree

var view: SubViewport
var camera: Camera3D
var hashes := []
var mesh := ArrayMesh.new()
var items: Array[MeshInstance3D] = []


func _initialize() -> void:
	run.call_deferred()


func make_material(color: Color) -> StandardMaterial3D:
	var mat := StandardMaterial3D.new()
	mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat.albedo_color = color
	return mat


func add_mesh(at: Vector3, mat: Material) -> MeshInstance3D:
	var item := MeshInstance3D.new()
	item.mesh = mesh
	item.material_override = mat
	item.position = at
	view.add_child(item)
	return item


func sample() -> void:
	for frame in 6:
		await RenderingServer.frame_post_draw
	var image := view.get_texture().get_image()
	hashes.append(image.get_data().hex_encode().sha256_text())


func run() -> void:
	view = SubViewport.new()
	view.size = Vector2i(321, 181)
	view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
	view.own_world_3d = true
	root.add_child(view)
	camera = Camera3D.new()
	view.add_child(camera)
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(-0.5, -0.5, 0), Vector3(-0.5, 0.5, 0), Vector3(0.5, 0.5, 0), Vector3(0.5, -0.5, 0)])
	arrays[Mesh.ARRAY_INDEX] = PackedInt32Array([0, 1, 2, 0, 2, 3])
	# A deliberately conspicuous LOD to make the reference and GPU selection observable.
	mesh.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays, [], {0.04: PackedInt32Array([0, 1, 2])})
	var red := make_material(Color.RED)
	var green := make_material(Color.GREEN)
	for i in 35:
		var pos := Vector3((i % 7 - 3) * 1.2, (i / 7 - 2) * 1.2, -7.0)
		var item := add_mesh(pos, red if i % 3 else green)
		item.lod_bias = 0.1 if i % 2 == 0 else 8.0
		items.append(item)
	var wall := MeshInstance3D.new()
	var box := BoxMesh.new()
	box.size = Vector3(3.5, 3.0, 0.2)
	box.material = make_material(Color.BLUE)
	wall.mesh = box
	wall.position = Vector3(0, 0.6, -3)
	view.add_child(wall)
	await sample()
	wall.visible = false
	await sample()
	view.mesh_lod_threshold = 0.0
	await sample()
	if hashes[0] == hashes[1] or hashes[1] == hashes[2]:
		push_error("Expected visible occluder and LOD transitions")
		quit(1)
		return
	view.mesh_lod_threshold = 1.0
	for i in range(0, 35, 2):
		items[i].position.z += 1.5
	await sample()
	for i in 12:
		items.pop_back().queue_free()
	await process_frame
	for i in 12:
		add_mesh(Vector3(i * 0.35 - 2, -1.2, -3.5), green)
	wall.visible = true
	wall.position.y = 1.5
	camera.position.x = 1.5
	await sample()
	camera.projection = Camera3D.PROJECTION_ORTHOGONAL
	camera.size = 6.0
	await sample()
	view.size = Vector2i(513, 263)
	await sample()
	view.msaa_3d = Viewport.MSAA_2X
	await sample()
	print("RESULT ", JSON.stringify({"driver": RenderingServer.get_current_rendering_driver_name(), "hashes": hashes}))
	quit()

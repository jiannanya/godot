extends SceneTree

const COUNT := 1027
var views: Array[SubViewport] = []
var cameras: Array[Camera3D] = []
var meshes: Array[MultiMesh] = []
var scheduler := WorldResourceScheduler.new()
var hashes := []
var failed := false


func _initialize() -> void:
	run.call_deferred()


func save_batch(path: String, count: int) -> void:
	var material := ShaderMaterial.new()
	material.shader = Shader.new()
	material.shader.code = """
shader_type spatial;
render_mode unshaded;
void vertex() {
	COLOR = vec4(COLOR.r, INSTANCE_CUSTOM.g, float(INSTANCE_ID == 1026), 1.0);
}
void fragment() {
	ALBEDO = COLOR.rgb;
}
"""
	var mesh := BoxMesh.new()
	mesh.material = material
	var batch := MultiMesh.new()
	batch.transform_format = MultiMesh.TRANSFORM_3D
	batch.use_colors = true
	batch.use_custom_data = true
	batch.mesh = mesh
	batch.instance_count = count
	for i in count:
		var x := 200.0 if i % 2 == 0 else -200.0
		if i == count - 1:
			x = 0.0
		if i == count - 2:
			x = 20.0
		batch.set_instance_transform(i, Transform3D(Basis.IDENTITY, Vector3(x, 0, 0)))
		batch.set_instance_color(i, Color(float(i == count - 1), 0, 0))
		batch.set_instance_custom_data(i, Color(0, float(i == count - 2), 0))
	if ResourceSaver.save(batch, path) != OK:
		failed = true
	scheduler.add_resource(Vector3i.ZERO, path, count * 80)


func sample(label: String, expected: Array) -> void:
	for i in 6:
		await RenderingServer.frame_post_draw
	for i in views.size():
		var image := views[i].get_texture().get_image()
		var center := image.get_pixel(64, 64)
		if (center.r > 0.6) != (expected[i].r > 0.6) or (center.g > 0.6) != (expected[i].g > 0.6) or (center.b > 0.6) != (expected[i].b > 0.6):
			failed = true
			printerr(label, " view ", i, " unexpected center ", center)
		hashes.append(image.get_data().hex_encode().sha256_text())


func run() -> void:
	for i in 2:
		var view := SubViewport.new()
		view.size = Vector2i(128, 128)
		view.render_target_update_mode = SubViewport.UPDATE_ALWAYS
		root.add_child(view)
		views.append(view)
		var camera := Camera3D.new()
		camera.position = Vector3(i * 20, 0, 4)
		view.add_child(camera)
		cameras.append(camera)
	save_batch("res://first.res", COUNT)
	save_batch("res://second.res", COUNT + 5)
	for frame in 120:
		var stats := scheduler.update([Vector3i.ZERO], 0, 1)
		if stats.pending == 0 and stats.queued == 0:
			break
		await process_frame
	if scheduler.get_resident_paths().size() != 2:
		quit(2)
		return
	for path in scheduler.get_resident_paths():
		var node := MultiMeshInstance3D.new()
		node.multimesh = scheduler.get_resource(path)
		node.position.y = 1.5 * meshes.size()
		node.scale = Vector3(1, 0.8, 1.2)
		views[0].add_child(node)
		meshes.append(node.multimesh)
	# Ordinary meshes and MultiMesh must not overwrite each other's visible ID ranges.
	var marker := MeshInstance3D.new()
	marker.mesh = BoxMesh.new()
	marker.position.y = -1.5
	var mat := StandardMaterial3D.new()
	mat.shading_mode = BaseMaterial3D.SHADING_MODE_UNSHADED
	mat.albedo_color = Color.BLUE
	marker.material_override = mat
	views[0].add_child(marker)
	var purple := Color(1, 0, 1)
	await sample("initial", [purple, Color.GREEN])
	cameras[0].position.x = 20
	cameras[1].position.x = 0
	await sample("swapped", [Color.GREEN, purple])
	meshes[0].visible_instance_count = COUNT - 1
	await sample("prefix", [Color.GREEN, Color.BLACK])
	meshes[0].visible_instance_count = COUNT - 2
	await sample("empty", [Color.BLACK, Color.BLACK])
	meshes[0].visible_instance_count = -1
	cameras[0].projection = Camera3D.PROJECTION_ORTHOGONAL
	cameras[1].projection = Camera3D.PROJECTION_ORTHOGONAL
	await sample("restored", [Color.GREEN, purple])
	var material := meshes[0].mesh.surface_get_material(0) as ShaderMaterial
	var arrays := []
	arrays.resize(Mesh.ARRAY_MAX)
	arrays[Mesh.ARRAY_VERTEX] = PackedVector3Array([Vector3(-0.6, -0.5, 0), Vector3(0, 0.6, 0), Vector3(0.6, -0.5, 0)])
	var triangle := ArrayMesh.new()
	triangle.add_surface_from_arrays(Mesh.PRIMITIVE_TRIANGLES, arrays)
	triangle.surface_set_material(0, material)
	meshes[0].mesh = triangle
	await sample("non-indexed", [Color.GREEN, purple])
	# Displace the last instance from outside the frustum. This material must remain direct.
	material.shader.code = material.shader.code.replace("void vertex() {", """
void vertex() {
	if (INSTANCE_ID == 1026) {
		VERTEX.x -= 40.0;
	}
""")
	meshes[0].set_instance_transform(COUNT - 1, Transform3D(Basis.IDENTITY, Vector3(40, 0, 0)))
	await sample("vertex displacement", [Color.GREEN, purple])
	if scheduler.update([], 0, 0).reserved_bytes != 0:
		failed = true
	await sample("external references", [Color.GREEN, purple])
	print("RESULT ", JSON.stringify({"driver": RenderingServer.get_current_rendering_driver_name(), "hashes": hashes}))
	quit(int(failed))

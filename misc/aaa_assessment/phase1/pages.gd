extends SceneTree

const STRIDE := 16384
const BUDGET := 256
const NEAR := Vector3i(1, 0, 0)
var scheduler := WorldResourceScheduler.new()
var failures := 0


func _initialize() -> void:
	run.call_deferred()


func check(ok: bool, label: String) -> void:
	if not ok:
		failures += 1
		printerr("Page test failed: ", label)


func build_pages() -> Dictionary:
	var vertices := PackedVector3Array()
	var indices := PackedInt32Array()
	for y in 25:
		for x in 25:
			vertices.append(Vector3(x, y, 0.3 * sin(x * 0.5) * cos(y * 0.25)))
			if x < 24 and y < 24:
				var a := y * 25 + x
				indices.append_array([a, a + 25, a + 26, a, a + 26, a + 1])
	var built := MeshClusterBuilder.build(vertices, indices)
	var count := 0
	var coarse := 0
	for group in built.groups:
		for j in group.child_count:
			var page: StreamablePage = built.pages[group.first_child + j]
			var mesh := MeshClusterBuilder.decode(page)
			count += mesh.surface_get_array_index_len(0)
			check(mesh.surface_get_array_len(0) <= 64 and mesh.surface_get_array_index_len(0) <= 372, "cluster bounds")
		coarse += MeshClusterBuilder.decode(built.pages[group.parent]).surface_get_array_index_len(0)
	check(count == indices.size() and coarse < count, "original topology count and reduced parents")
	var group: Dictionary = built.groups[0]
	check(group.child_count == 4 and group.error >= 0, "group metadata")
	for i in range(group.child_count + 1):
		var page: StreamablePage = built.pages[group.parent if i == 0 else group.first_child + i - 1]
		var path := "res://cluster_%d.res" % i
		check(ResourceSaver.save(page, path) == OK, "store page")
		scheduler.add_resource(Vector3i.ZERO if i == 0 else NEAR, path, STRIDE, 10 if i == 0 else 0)
	return {"groups": built.groups.size(), "triangles": count / 3, "coarse": coarse / 3}


func load_area(centers: Array[Vector3i]) -> void:
	for i in 120:
		await process_frame
		var stats := scheduler.update(centers, 0, 0)
		check(stats.requested_bytes <= STRIDE and stats.started <= 1, "request byte cap")
		if stats.pending == 0 and stats.queued == 0 and stats.evicted == 0:
			return
	check(false, "area did not converge")


func raster(rd: RenderingDevice, pool: ResourcePagePool, parent: StreamablePage, children: Array[StreamablePage]) -> void:
	var shader := MeshClusterBuilder.create_raster_shader(rd)
	var fmt := RDTextureFormat.new()
	fmt.format = RenderingDevice.DATA_FORMAT_R8G8B8A8_UNORM
	fmt.width = 128
	fmt.height = 128
	fmt.usage_bits = RenderingDevice.TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | RenderingDevice.TEXTURE_USAGE_CAN_COPY_FROM_BIT
	var texture := rd.texture_create(fmt, RDTextureView.new())
	var fb := rd.framebuffer_create([texture])
	var blend := RDPipelineColorBlendState.new()
	blend.attachments = [RDPipelineColorBlendStateAttachment.new()]
	var pipeline := rd.render_pipeline_create(shader, rd.framebuffer_get_format(fb), RenderingDevice.INVALID_FORMAT_ID,
			RenderingDevice.RENDER_PRIMITIVE_TRIANGLES, RDPipelineRasterizationState.new(), RDPipelineMultisampleState.new(),
			RDPipelineDepthStencilState.new(), blend)
	var binding := RDUniform.new()
	binding.uniform_type = RenderingDevice.UNIFORM_TYPE_STORAGE_BUFFER
	binding.binding = 0
	binding.add_id(pool.get_buffer())
	var uniforms := rd.uniform_set_create([binding], shader, 0)
	var clip := Projection(Vector4(0.075, 0, 0, 0), Vector4(0, 0.075, 0, 0), Vector4(0, 0, 0.2, 0), Vector4(-0.9, -0.9, 0.5, 1))
	var coverage := []
	for error in [0.2, 3.0]:
		var list := rd.draw_list_begin(fb, RenderingDevice.DRAW_CLEAR_COLOR_0, [Color.TRANSPARENT])
		rd.draw_list_bind_render_pipeline(list, pipeline)
		rd.draw_list_bind_uniform_set(list, uniforms, 0)
		var drawn := MeshClusterBuilder.draw_group(pool, list, parent, children, error, 1.0, clip)
		rd.draw_list_end()
		rd.submit()
		rd.sync()
		check(drawn == (1 if error < 1.0 else 4), "raster draw count")
		var pixels := rd.texture_get_data(texture, 0)
		var mask := PackedByteArray()
		for i in range(3, pixels.size(), 4):
			mask.append(pixels[i])
		check(mask.count(255) > 100, "visible geometry")
		coverage.append(mask)
	check(coverage[0] == coverage[1], "coarse and detailed silhouette")
	for rid in [uniforms, pipeline, fb, texture, shader]:
		rd.free_rid(rid)


func run() -> void:
	scheduler.set_limits(STRIDE * 5, 4, 4, 4)
	scheduler.set_request_byte_limit(STRIDE)
	var result := build_pages()
	var rd := RenderingServer.create_local_rendering_device()
	var pool := ResourcePagePool.new()
	check(pool.initialize(rd, STRIDE, 5, BUDGET) == OK, "allocate")
	await load_area([Vector3i.ZERO])
	var pages := scheduler.get_resident_pages()
	check(pages.size() == 1, "load only coarse page")
	var parent: StreamablePage = pages[0]
	var passes := 0
	for i in 100:
		var stats := pool.update(pages)
		passes += 1
		check(stats.errors == 0 and stats.uploaded_bytes <= BUDGET, "parent upload budget")
		if stats.pending == 0:
			break
		check(pool.get_offset(parent) == -1, "never publish a partial page")
	check(passes > 1 and pool.get_offset(parent) == 0, "coarse page became available")
	await load_area([Vector3i.ZERO, NEAR])
	pages = scheduler.get_resident_pages()
	check(pages.size() == 5 and pages[0] == parent, "stable shared parent")
	var children: Array[StreamablePage] = []
	for i in range(1, 5):
		children.append(pages[i])
	var transitioned := false
	for i in 100:
		var stats := pool.update(pages)
		passes += 1
		check(stats.uploaded_bytes <= BUDGET and stats.allocated_bytes == STRIDE * 5, "bounded uploads and VRAM")
		var offsets := MeshClusterBuilder.select_offsets(pool, parent, children, 2.0, 1.0)
		if stats.pending > 0:
			check(offsets == PackedInt32Array([0]), "keep complete parent throughout refinement")
		else:
			check(offsets.size() == 4 and not offsets.has(0), "whole sibling set replaces parent")
			transitioned = true
			break
	check(transitioned and pool.update(pages).uploaded_bytes == 0, "no duplicate transfers")
	check(MeshClusterBuilder.select_offsets(pool, parent, children, 0.5, 1.0) == PackedInt32Array([0]), "projected error")
	rd.submit()
	rd.sync()
	check(MeshClusterBuilder.select_offsets(pool, parent, [children[0]], 2.0, 1.0) == PackedInt32Array([0]), "missing siblings")
	raster(rd, pool, parent, children)
	for page in pages:
		var offset := pool.get_offset(page)
		check(offset >= 0 and rd.buffer_get_data(pool.get_buffer(), offset, page.data.size()) == page.data, "GPU payload matches serialized page")
	await load_area([Vector3i.ZERO])
	check(pool.update(scheduler.get_resident_pages()).evicted == 4, "release child slots")
	check(pool.get_offset(children[0]) == -1 and pool.get_offset(parent) == 0, "invalidate evicted mapping")
	var replacement := StreamablePage.new()
	var data := PackedByteArray()
	data.resize(512)
	data.fill(17)
	replacement.data = data
	pool.update([parent, replacement])
	data.fill(53)
	replacement.data = data
	pool.update([parent, replacement])
	check(pool.get_offset(replacement) < 0, "restarting an incomplete page")
	pool.update([parent, replacement])
	rd.submit()
	rd.sync()
	check(rd.buffer_get_data(pool.get_buffer(), pool.get_offset(replacement), 512) == data, "replacement payload")
	pool.clear()
	rd.free()
	result["driver"] = RenderingServer.get_current_rendering_driver_name()
	result["uploads"] = passes
	result["failures"] = failures
	print("RESULT ", JSON.stringify(result))
	quit(int(failures > 0))

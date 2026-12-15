func benchmark():
 g.j.new_person()
 g.j.accept("Timing probe")
 var viewport=get_viewport()
 var root_rid=viewport.get_viewport_rid()
 var mirror=g.climate.mirror
 var mirror_rid=mirror.get_viewport_rid()
 RenderingServer.viewport_set_measure_render_time(root_rid,true)
 RenderingServer.viewport_set_measure_render_time(mirror_rid,true)
 var short_run=OS.get_cmdline_user_args().has("--short-probe")
 for region in (1 if short_run else 4):
  await route_area(region)
  g.j.start_notes=false
  g.j.blackout=0.0
  var cases=["film"]
  if region==0:
   cases=["high","film","native","mirror960","no_ssil","no_ssr","balanced","film_repeat"]
   if short_run:cases=["film","balanced","film_repeat"]
  for label in cases:
   spot(0.,0.,28.,-3.)
   g.climate.hour=15.5
   g.climate.front=0.
   await preset(2 if label=="high" else 3)
   if label in ["native","balanced"]:viewport.scaling_3d_scale=1.
   if label in ["mirror960","balanced"]:mirror.size=Vector2i(960,540)
   if label in ["no_ssil","balanced"]:g.climate.env.ssil_enabled=false
   if label=="no_ssr":g.climate.env.ssr_enabled=false
   await pause_frames(60)
   var times=[]
   var gpu=[]
   var reflection_times=[]
   var root_cpu=[]
   var draws=[]
   var previous=Time.get_ticks_usec()
   g.autopilot=Vector3(.28,0.,-1.).normalized()
   for j in 180:
    await get_tree().process_frame
    var now=Time.get_ticks_usec()
    times.append((now-previous)*.001)
    previous=now
    gpu.append(RenderingServer.viewport_get_measured_render_time_gpu(root_rid))
    reflection_times.append(RenderingServer.viewport_get_measured_render_time_gpu(mirror_rid))
    root_cpu.append(RenderingServer.viewport_get_measured_render_time_cpu(root_rid))
    draws.append(RenderingServer.get_rendering_info(RenderingServer.RENDERING_INFO_TOTAL_DRAW_CALLS_IN_FRAME))
   g.autopilot=Vector3.ZERO
   var row={"case":label,"map":g.map_id,"driver":RenderingServer.get_current_rendering_driver_name(),
    "gpu":RenderingServer.get_video_adapter_name(),"version":Engine.get_version_info().hash,
    "viewport":str(viewport.get_visible_rect().size),"scale":snappedf(viewport.scaling_3d_scale,.001),
    "mirror":str(mirror.size),"mirror_on":mirror.render_target_update_mode!=SubViewport.UPDATE_DISABLED,
    "ssr":g.climate.env.ssr_enabled,"ssil":g.climate.env.ssil_enabled,"sdfgi":g.climate.env.sdfgi_enabled,
    "end_pos":str(g.walker.position),"samples":times.size(),
    "reported_video_mib":int(Performance.get_monitor(Performance.RENDER_VIDEO_MEM_USED)/1048576.)}
   for pair in [["wall",times],["main_gpu",gpu],["mirror_gpu",reflection_times],["main_cpu",root_cpu],["draws",draws]]:
    var a=pair[1]
    a.sort()
    row[pair[0]]=[snappedf(a[89],.001),snappedf(a[170],.001),snappedf(a[178],.001)]
   print("RIDGE_PROBE ",JSON.stringify(row))
 g.sound.silence()
 await pause_frames(12)
 get_tree().quit()

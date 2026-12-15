# 复现实验与数据口径

[返回评估报告](README.md) · [离线原始记录](meshlet_results.csv) · [运行时逐轮记录](probe_results.jsonl)

三个实验各自隔离一类负载。机器为 Windows x64、Ryzen 9 9950X、系统报告物理内存约 61.6 GiB、RTX 3050 8192 MiB、驱动 610.88。源码固定为 [2940f795](https://github.com/godotengine/godot/commit/2940f7956aa0a23e7486bacfb6182b2b65f6825a)。不固定 GPU 频率或系统其他负载。以下命令从仓库根目录运行，建议使用 PowerShell 7。复跑时记录自己的编译配置、机器和分辨率。

## 1　单线程静态网格分簇

编译 [meshlet_bench.cpp](meshlet_bench.cpp) 只需本仓库的 meshoptimizer 1.3。实测用 MinGW-w64 GCC 12.2。每种尺寸单独启动进程，轮流跑 3 轮，避免峰值工作集跨方案继承。

```powershell
$bench = Join-Path $env:TEMP 'godot_meshlet_bench.exe'
g++ -std=c++17 -O3 -DNDEBUG -Wall -Wextra -Ithirdparty/meshoptimizer misc/aaa_assessment/meshlet_bench.cpp thirdparty/meshoptimizer/clusterizer.cpp thirdparty/meshoptimizer/allocator.cpp -lpsapi -o $bench
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
foreach ($round in 1..3) {
    foreach ($tile in 4096,512,128) {
        & $bench 4096 $tile
        if ($LASTEXITCODE -ne 0) { throw 'Verification failed' }
    }
}
```

- 输入为 4096² 个规则格，每格两个三角形，仅 float3 位置和 32 位索引。全局坐标决定高度，切块边缘重复顶点。每簇上限 64 顶点、124 三角形，锥体权重 0。逐个解码微索引，检查范围、顶点顺序及每个三角形恰好出现一次。
- `build_ms` 只累加 `meshopt_buildMeshlets`。`total_ms` 包含生成、分配、分簇、校验及释放。`peak_working_set_mib` 来自 Win32 进程峰值工作集，包含运行库和预分配，非 Windows 返回 -1。`vertex_refs` 是各簇局部顶点引用数之和。
- 分块方案只保留当前块。未读取巨型文件、写入缓存、生成完整层次、压缩属性或创建 GPU 缓冲。对任意扫描网格，必须实现有界内存的输入解析与空间分区，才能争取类似的峰值优势。第三轮和环境准备时间有重叠，精确计时需在空闲机器上重跑。

## 2　运行时版本与启动

用同提交的临时源码副本构建独立测试模板，原工作目录无编译产物。使用 MSVC 14.3、Windows SDK 10.0.26100.0、SCons 4.11.1。为直接读取测试项目，专门开启路径覆盖。此裁剪模板仅供基准，缺少正式游戏依赖的若干导入、平台、音频和资源模块。

```powershell
uvx --with zstandard --from scons scons platform=windows arch=x86_64 target=template_release disable_path_overrides=no msvc_version=14.3 d3d12=no opengl3=no accesskit=no scu_build=yes modules_enabled_by_default=no module_gdscript_enabled=yes module_glslang_enabled=yes module_jolt_physics_enabled=yes module_godot_physics_2d_enabled=yes module_text_server_fb_enabled=yes module_texture_streaming_enabled=yes module_meshoptimizer_enabled=yes -j20
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
$engine = (Resolve-Path 'bin/godot.windows.template_release.x86_64.exe').Path
python misc/aaa_assessment/run_probe.py $engine --rounds 3 --device 0 --driver vulkan > "$env:TEMP/godot_probe_results.jsonl"
if ($LASTEXITCODE -ne 0) { throw 'Benchmark failed' }
```

[启动器](run_probe.py) 为每个组合新开进程。偶数轮逆序。可用 `--cases shadows sdfgi combined fsr2` 或 `--cases 0 512 2048 8192` 只跑一部分。若设备枚举不同，修改 `--device`，以结果中的 `gpu` 为准。程序只输出每轮统计，必要时在 [probe.gd](probe/probe.gd) 的 `distribution` 排序前保存逐帧数组。

所有分位数按从小到大取第 `ceil(p × N)` 项。每组预热 120 次，随后采样 480 次。数组依次为 P50、P95、P99，报告逐列取三轮中位数。每轮最慢 1% 只有约 5 个样本，只适合初筛。`--fixed-fps 60` 令模拟时间每帧前进 1/60 秒，运行不按真实时钟限到 60 FPS。不要用脚本 `delta` 估帧时间。

### 渲染

64×64 主窗口只用于提供显示设备。实际 3D 测试用 1920×1080、每帧更新、独立世界的 SubViewport，Forward+，主表用 Vulkan，跨驱动表用同一个双后端模板，关闭垂直同步。除固定镜头组外，相机在半径 33 米、高 9 米处绕场一圈。1600 个相同的球体、1 个地面、12 盏无阴影点光源、1 盏方向光，统一材质、AgX 色调映射。物体静止，标记为 GI Static。没有复杂贴图、植被、角色、流送或后处理插件。

| 参数 | 相对条件 |
|---|---|
| `direct` | 原生 TAA，方向光阴影关 |
| `shadows` | direct 加方向光阴影，最大距离 100 m |
| `batch` | shadows 中的 1600 个节点替换成一个 MultiMesh，允许可见性粒度变化 |
| `grid` | shadows 中的球体分成 5×5 个 MultiMesh，每组 8×8 个实例 |
| `ssr` / `fog` / `sdfgi` | 分别只在 shadows 上加 SSR、体积雾或三级 SDFGI |
| `sdfgi_still` | 三级 SDFGI，镜头固定在轨迹起点，观察运动敏感性。可见集合也在变化 |
| `sdfgi2` / `sdfgi_half` | 相对移动三级组，分别只改为两级或只开启半分辨率 GI |
| `combined` | shadows 同时加以上三项 |
| `fsr2` | combined 改为约 1280×720 内部渲染，FSR2 重建至 1080p，替换原生 TAA |
| `tuned` | combined 保留原生 TAA、SSR 和雾，改为 25 组、两级 SDFGI 和半分辨率 GI |

`gpu_ms` 和 `vp_cpu_ms` 来自 [Viewport 的时间戳](../../servers/rendering/renderer_viewport.cpp#L1599)。CPU 数字只含视口内渲染工作。`interval_ms` 取两次主循环回调之间的实耗时，包含 CPU、排队、等待和窗口等影响。GPU 结果有回传延迟，不与同下标的 CPU 样本逐帧配对，不相加。`draws_p50` 和 `primitives_p50` 来自全局 RenderingServer 统计，可能包含阴影和其他视口，不能当作唯一可见三角形数。`rq`、`rt_pipeline` 是设备能力查询，本次没有执行光追着色器。

### 物理

无显示、禁用渲染循环、Jolt、固定 60 Hz、关闭物理独立线程。地面上放置 0、512、2048 或 8192 个边长 0.48 m 的动态立方体，8 层，间距横向 0.51 m、纵向 0.49 m，禁用休眠。第一个方块最终中心高度要在 0.18–0.39 m 内，检查模拟确实运行。`interval_ms` 是相邻 `_physics_process` 回调的墙钟间隔，包含节点同步、主循环与脚本开销，不能单独归给求解器。0 组保留地面作对照。稳定堆叠不代表集中唤醒、连续碰撞、关节、布料或开放世界的代价。

## 3　RHI 对照与实际游戏

双后端结果使用同一份引擎二进制。Windows 版 D3D12 需要 master [依赖脚本](../../misc/scripts/install_d3d12_sdk_windows.py#L37) 指定的 Mesa NIR。本次只在临时目录解压该脚本锁定的 [25.3.1-3 x86_64 MSVC 构建依赖](https://github.com/godotengine/godot-nir-static/releases/download/25.3.1-3/godot-nir-static-x86_64-msvc-release.zip)，下载文件的 SHA-256 为 `f7796c97657fab348774906dc938bb46fbfd1e45434244141fc8886e5e4b5530`。没有合并任何其他引擎实现。`$mesa` 指向包含 `godot-mesa` 和 `bin` 的解压目录。

```powershell
$deps = New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString()))
$archive = Join-Path $deps.FullName 'nir.zip'
$mesa = Join-Path $deps.FullName 'mesa-x86_64-msvc'
Invoke-WebRequest -Uri 'https://github.com/godotengine/godot-nir-static/releases/download/25.3.1-3/godot-nir-static-x86_64-msvc-release.zip' -OutFile $archive
if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne 'f7796c97657fab348774906dc938bb46fbfd1e45434244141fc8886e5e4b5530') { throw 'Unexpected NIR package' }
Expand-Archive -LiteralPath $archive -DestinationPath $mesa
uvx --with zstandard --from scons scons platform=windows arch=x86_64 target=template_release disable_path_overrides=no msvc_version=14.3 d3d12=yes vulkan=yes use_pix=no "mesa_libs=$mesa" opengl3=no accesskit=no scu_build=yes modules_enabled_by_default=no module_gdscript_enabled=yes module_glslang_enabled=yes module_jolt_physics_enabled=yes module_godot_physics_2d_enabled=yes module_text_server_fb_enabled=yes module_texture_streaming_enabled=yes module_meshoptimizer_enabled=yes -j20
if ($LASTEXITCODE -ne 0) { throw 'Build failed' }
$engine = (Resolve-Path 'bin/godot.windows.template_release.x86_64.exe').Path
foreach ($backend in 'd3d12','vulkan') {
    python misc/aaa_assessment/run_probe.py $engine --driver $backend --rounds 3 --cases indirect shadows grid sdfgi combined tuned
    if ($LASTEXITCODE -ne 0) { throw 'RD test failed' }
}
```

在 macOS 使用同提交的原生 Metal 构建，带路径覆盖支持。将上面的运行命令改成 `--driver metal` 并传实际 macOS 可执行文件。`--driver auto` 交给引擎选择。显式指定驱动时启动器检查实际后端和 Forward+，回退则报错。`indirect` 只验证计算链正确性，不参加性能中位数汇总。对照数据在 [driver_results.jsonl](driver_results.jsonl)。

### 《山行》项目

项目所需的 glTF、音频、纹理、字体与编辑器导入模块超出合成模板。额外编译同提交的优化编辑器，使用独立进程运行项目。未使用其他 Godot 版本的编辑器。以下为本机复现方式。需预留游戏副本、导入缓存和编译产物的磁盘空间。

```powershell
uvx --with zstandard --from scons scons platform=windows arch=x86_64 target=editor optimize=speed msvc_version=14.3 d3d12=yes vulkan=yes use_pix=no "mesa_libs=$mesa" opengl3=no accesskit=no scu_build=yes module_openxr_enabled=no -j20
if ($LASTEXITCODE -ne 0) { throw 'Editor build failed' }
$editor = (Resolve-Path 'bin/godot.windows.editor.x86_64.exe').Path
python misc/aaa_assessment/run_ridgeline.py $editor 'C:/CC/GameDev/game-1/game' --drivers vulkan d3d12 --full
```

[启动器](run_ridgeline.py) 将游戏目录复制到系统临时目录，独立命名，隔离设置与输出路径。只在副本替换 `review.gd` 的 `benchmark()` 测量段，[测量代码](ridgeline_benchmark.gd.inc) 沿用原项目 `--review --bench`、`route_area`、`preset` 与自动行走。移除采样前保存截图的动作。不会写回源项目。临时目录路径由启动器输出，保留诊断日志。`--full` 让第二个驱动也执行完整测试。

- 启动时请求 1920×1080。实测两个驱动的 Win32 客户区均为 1920×1061，Godot 画布逻辑范围为 1628×900。关闭垂直同步、Dummy 音频、固定模拟步 60，银杉湖起点，15.5 时，固定起始朝向。每项切档后等待 9 帧，再预热 60 帧，自动走 180 帧。统计主循环实耗、主视口和倒影视口 GPU 时间、主视口 CPU 时间、绘制次数，记录实际倍率和终点。分位数口径同上。每项一次短测，电影档首尾重复。P99 只有极少数帧决定，不作为发售证据。
- `high` 与 `film` 为原项目高和电影档。`native` 只改 3D 比例至 1.0。`mirror960` 仅将倒影目标改为 960×540，项目按宽高比修正后实测 977×540，电影档倒影实测 1433×792。`no_ssil`、`no_ssr` 分别关闭一项。`balanced` 是实验组合，包含原生比例、较小倒影、关 SSIL，**与游戏菜单名为均衡的档位不同**。`film_repeat` 恢复电影档。其余区域仅测电影档起点。GPU 计时及视频内存采用引擎报告，可能因驱动而异。禁用的水面视口可能保留上次时间戳，应忽略。

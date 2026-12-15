# 第一阶段开发记录

**后续进展**　[普通网格 GPU Scene、GPU LOD、HZB 和几何页驻留](GPU_SCENE.md) 包含新接口、运行时边界和实测数据。下文记录第一轮 MultiMesh 与资源调度。

[评估原文](../README.md) · [RHI 设计](../RHI.md) · [逐轮数据](results.csv) · [自动回归](run.py)

本阶段以 `master` 的 `2940f7956aa0a23e7486bacfb6182b2b65f6825a` 为源码基线。第一条工作路径从空间格选择资源，经异步加载取得 MultiMesh，由使用方激活场景对象，再由 Forward+ 在每个视图生成可见实例索引和间接绘制参数。引擎两部分可以单独使用。测试项目在临时目录生成，所有资产由脚本构造。

## 1　GPU 驱动的实例可见性

在独立测试项目的 Project Settings 中打开高级设置，把 `rendering/geometry/instance_culling/min_instances` 设为正整数，重启编辑器。默认值 `0` 关闭此功能。测试用 `64` 让小型测试批次也能覆盖这条路径。实际内容需按顶点成本、可见率和批次大小选阈值。使用 `--verbose` 时首次实际提交会出现 `GPU instance culling`，图形调试器中对应 `Cull MultiMesh instances`。

1. [Forward+](../../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp) 沿用引擎可见对象列表、材质、表面和整批 LOD。只处理达到阈值的 3D MultiMesh 不透明三角面。整批完全在视锥内时直接绘制。每个合格表面生成一条命令，非索引和索引绘制共用命令前缀。每条命令在 CPU 端写入既有图元范围并将实例数清零。
2. [InstanceCulling](../../../servers/rendering/renderer_rd/instance_culling.cpp) 以相机原点为参照构造平面，考虑时间抖动和所属节点变换，再转换到批次局部空间。每批推送 128 字节参数。[计算着色器](../../../servers/rendering/renderer_rd/shaders/instance_cull.glsl) 直接读取现有变换缓冲，用变换后的包围盒在六个平面上的投影半径判断可见性。每 64 个候选一组，每个非空组只向全局实例计数器申请一次连续区间。
3. 每个存活实例只写一个 32 位原始索引。[场景着色器](../../../servers/rendering/renderer_rd/shaders/forward_clustered/scene_forward_clustered_inc.glsl) 用这个索引访问当前与上一帧的变换、颜色和自定义数据，保留原始 `INSTANCE_ID`。深度、颜色及分离的运动矢量列表按表面复用结果。独立阴影网格的深度绘制沿用原路径。材质烘焙继续使用原有 UV 偏移字段。
4. 设备访问全部通过 Godot RenderingDevice。RDG 追踪上传写入、计算读写、间接参数读取和顶点读取。每视图重新生成结果，缓冲按容量复用。使用单命令的 `draw_list_draw_indirect`，实例计数可以是零。运行时无需同步读回可见数，也无需硬件支持可变条数的间接绘制。
5. 单视图可见索引池最多 32 MiB，命令池最多 2 MiB。单次分派最多 65,535 组，并受设备限制。超额表面走直接绘制。初始化或分配失败保留旧路径。该上限覆盖两个工作缓冲，驱动延迟释放、帧队列和 CPU 暂存另计。

**兼容边界**　保留用户管理的间接命令、粒子、2D MultiMesh、透明、位移或改写投影的材质、模板测试、阴影贴图、反射探针和立体多视图的原有路径。普通独立相机和子视口可以各自剔除。原子压缩允许实例重排，重叠共面物体、顺序相关着色器和自定义边界需要额外验证。默认关闭时不创建工作缓冲，也不启用额外的着色器绑定。Mobile 与 Compatibility 未接入。

## 2　世界资源调度

[WorldResourceScheduler](../../../scene/resources/world_resource_scheduler.cpp) 是在 Scene 层注册的 C++ RefCounted，支持 GDScript 调用。[API 文档](../../../doc/classes/WorldResourceScheduler.xml) 列出完整参数与返回值。实例由调用方持有，支持独立场景、后台预览或共享预算。调用方选择网格尺度，决定资源何时实例化、进入物理空间或退出场景。以下代码展示一个独立的使用方式。

```gdscript
extends Node3D

var scheduler := WorldResourceScheduler.new()

func _ready() -> void:
    scheduler.set_limits(256 * 1024 * 1024, 4, 2, 4)
    scheduler.add_resource(Vector3i.ZERO, "res://sector.res", 8 * 1024 * 1024, 10)

func update_interest(position_world: Vector3, velocity: Vector3) -> void:
    var here := Vector3i((position_world / 64.0).floor())
    var ahead := Vector3i(((position_world + velocity * 1.5) / 64.0).floor())
    var stats := scheduler.update([here], 1, 2, [ahead])
    if stats.completed > 0:
        var resource := scheduler.get_resource("res://sector.res")
        if resource != null:
            print(resource.resource_path)
```

- 注册表按整数三维格索引。每次查询只枚举关注点附近的立方区域，再处理已有请求。半径以格为单位，最大 16，适合采用多种空间尺度。中心和预算不变、请求已收敛时复用稳定结果。同一路径多格共享一次请求和一份预留。
- 先满足当前关注范围，再考虑预测位置，最后保留迟滞范围内的既有资源。各级按优先级降序、距离升序、路径排序。只有内圈触发新加载，外圈减少边界反复进出。
- 调用前先用正数估算加载成本。对相同路径使用一致估算。每次选择使用匹配项的最大估算，入队时锁定成本直至释放。内存预算、并发请求、单次派发和完成加驱逐次数分别限额。统计中的 `reserved_bytes` 包含仍在途的过期请求和等待回收的引用。降低预算后，旧请求可能需要多次更新才能排空。
- 加载使用 ResourceLoader，轮询时跳过同帧重复查询触发的强制渲染同步。传送时先按新需求重新规划，对已经派发的请求继续记账并取回结果，过期结果直接丢弃。失败释放名额并记录路径，移出范围或调用 `retry_failed()` 后可重试。
- 仅在主线程使用。销毁仍有请求的调度器会等待清理，切换世界时可先每帧调用 `update([], 0, 0)` 至 `pending` 和 `reserved_bytes` 都为零。已经交给外部对象的引用仍然有效。预算基于声明的字节数和工作项数量，实际内存、依赖展开、GPU 上传和场景激活耗时需另行测量。

## 3　复现与验收

Windows x86-64，MSVC 14.3，SCons 4.11.1，优化编辑器，Vulkan 与 D3D12 同时启用，使用已准备的 Mesa NIR 库。此次构建关闭 OpenGL 3、OpenXR、PIX 和 AccessKit。用仓库根目录下的命令运行。仅测调度器时可在命令末尾使用不带值的 `--drivers`。使用其他可用 RD 驱动时传入 `--drivers vulkan` 或 `--drivers metal` 等。

```powershell
python misc/aaa_assessment/phase1/run.py bin/godot.windows.editor.x86_64.exe --bench 3
```

| 验证 | 本机结果 |
|---|---|
| [调度器](streaming.gd) | 10 万格索引，多中心去重、迟滞、预取、预算、传送、在途销毁、共享加载、缺失文件和重试均通过。检查数随异步完成帧数变化 |
| [计算着色器](oracle.gd) | 两端均从 259 项选中 124 项，原始 ID 集合与 CPU 八角点法完全一致。覆盖镜像、剪切、非均匀缩放、非零变换及命令偏移、尾组、保护值。只在独立测试中同步读回 |
| [端到端](gpu.gd) | 调度器加载两份程序生成的 MultiMesh，双视口交换、前缀变化、全部剔除、正交、非索引、顶点位移回退和释放后外部引用。每个后端分别对照直接与间接路径，16 张图像的哈希全部一致 |
| 编译与文档 | 完整编辑器合并编译通过，新增与关键依赖源文件另行独立编译通过，两份 XML 经 Godot class.xsd 校验通过 |

### 本机微基准

2026-12-15，RTX 3050，Forward+，1280 × 720 独立视口。[测试脚本](bench.gd) 使用单批 32,768 个无光照球体。sparse 有 512 个位于视锥内，dense 全部可见。每种设置在独立进程运行，交替顺序，共 3 轮。每个场景预热 60 帧，采样 180 帧。下表取各轮对应分位数的中位数，单位均为毫秒。[逐轮统计](results.csv) 保留 P50 和 P95。

| RD 驱动 | 可见分布 | 阈值 | GPU P50 | GPU P95 | 视口 CPU P50 | 视口 CPU P95 |
|---|---|---:|---:|---:|---:|---:|
| vulkan | sparse | 0 | 0.930 | 0.931 | 0.043 | 0.051 |
| vulkan | dense | 0 | 1.216 | 1.217 | 0.043 | 0.049 |
| vulkan | sparse | 64 | 0.068 | 0.069 | 0.046 | 0.049 |
| vulkan | dense | 64 | 1.216 | 1.217 | 0.043 | 0.048 |
| d3d12 | sparse | 0 | 1.096 | 1.097 | 0.042 | 0.049 |
| d3d12 | dense | 0 | 1.382 | 1.384 | 0.042 | 0.057 |
| d3d12 | sparse | 64 | 0.073 | 0.074 | 0.032 | 0.046 |
| d3d12 | dense | 64 | 1.220 | 1.222 | 0.043 | 0.050 |

视野稀疏时，Vulkan 和 D3D12 的视口 GPU 中位耗时分别减少约 0.862 和 1.023 ms。全可见时 Vulkan 基本持平。D3D12 全可见测量有差异，整批在视锥内时会走直接绘制，不能把这部分差异归因于实例剔除。这里测量单个视口，未覆盖整帧、真实游戏内容、流送峰值或其他显卡。

## 4　后续验证边界

- 当前由 CPU 构造表面列表并选择整批 LOD，GPU 决定每条命令的实例数和可见索引。下一步可验证跨对象持久表、按材质和 LOD 分桶、保守 HZB 遮挡和切镜失效机制。
- 当前资源粒度为独立 Resource。后续应把解压、上传字节、激活时间及 GPU 页回收分别纳入预算，按实测帧时间控制派发。尚未实现扫描网格的簇级分页、虚拟几何、实时动态 GI 或物理系统升级。
- 本次真机范围为 Windows Vulkan 与 D3D12。Metal、其他厂商、长时浸泡、运动矢量与时域重建画质仍需专项测试。

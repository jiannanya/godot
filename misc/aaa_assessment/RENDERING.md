# 实时渲染和大世界实施设计

[回到决策报告](README.md) · [跨后端 RHI](RHI.md) · [物理与渲染联动](PHYSICS.md) · [基准定义](BENCHMARKS.md)

以下为基于 4.9.dev 提交 `2940f795` 的设计建议。锚点指向本仓库文件，行号对应此提交。参数均为首轮搜索范围，实测数据单列于主报告。

## 1　先确认该改哪一层

| 现有源码与实际行为 | 对大世界的影响 | 第一项工程改动 |
|---|---|---|
| [场景导入](../../editor/import/3d/resource_importer_scene.cpp#L2711) 默认提供 LOD 和 shadow mesh，[ImporterMesh](../../scene/resources/3d/importer_mesh.cpp#L570) 按 surface 简化，保边界、按误差生成索引 | 单个巨大 surface 内远近细节依旧一起切换。[各级索引在建面时创建](../../servers/rendering/renderer_rd/storage_rd/mesh_storage.cpp#L426)，不提供细粒度几何驻留控制 | 先按空间分区产生普通代理，另开可选高密度导入器 |
| [CPU 场景剔除](../../servers/rendering/renderer_scene_cull.cpp#L2926) 对实例 AABB 做视锥与遮挡测试。[RaycastHZBuffer](../../modules/raycast/raycast_occlusion_cull.cpp#L89) 使用线程池，配合 CPU 射线遮挡 | 对分区良好的室内和街道有价值。单栋建筑内部不可按簇剔除，旷野可能得不偿失 | 保留大粒度 CPU 剔除，区内海量实例或簇再走 GPU |
| [Forward+ 排序和实例合并](../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp#L897) 已把匹配项合并，[LOD](../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp#L1122) 用相机到实例包围盒的距离和 surface 误差选级 | 同材质重复物体可能早已只有少量 draw。相机在大包围盒内时距离为零，导致整体偏向精细级 | 测每个视图的 CPU 列表耗时、提交图元和阴影重复率，避免只优化 draw 数 |
| [RD 间接绘制](../../servers/rendering/rendering_device.h#L1572)、[间接计算](../../servers/rendering/rendering_device.h#L1695)、[异步读回](../../servers/rendering/rendering_device.h#L274) 已存在。[MultiMesh 分支](../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp#L621) 一次指定一条命令 | 可做 GPU 写入实例数和索引流。当前接口的 draw_count 是 CPU 参数，与从 GPU 缓冲读取命令条数有区别 | 先用每材质桶固定命令、空桶计数置零。收益明确后再扩展 indirect count 和跨驱动能力查询 |
| [RD 光追资源](../../servers/rendering/rendering_device.h#L1386)、[追踪管线](../../servers/rendering/rendering_device.h#L1634)、[Vulkan 能力](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L7517) 已存在 | 可验证近场硬件追踪。构建结构、材质命中、降噪、历史、更新预算仍由渲染器承担 | 先用简单不透明代理验证查询和重建成本，单独统计 BLAS、TLAS、scratch 与同步 |
| [纹理流送](../../modules/texture_streaming/texture_streaming.cpp#L232) 默认关，预算开关也默认关。[预算逻辑](../../modules/texture_streaming/texture_streaming.cpp#L678) 有约 ±5% 滞回 | 已有材质反馈、mip 调整和异步加载。整级 mip 粒度对大图集局部特写仍浪费 | 先启用、重新导入、监控预算。只有高分辨率局部采样仍造成显存抖动时再做页式虚拟纹理 |
| [光源阴影图集](../../servers/rendering/renderer_rd/storage_rd/light_storage.cpp#L2638)、[方向光图集](../../servers/rendering/renderer_rd/storage_rd/light_storage.cpp#L2800)、[SDFGI 级联更新](../../servers/rendering/renderer_rd/environment/gi.cpp#L1194)、[SSR](../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp#L1514) | 大量基础设施可复用。缺少贯穿主视图、阴影、GI 与流送的统一时空调度 | 先做分项计时和失效可视化，然后再决定虚拟阴影与 GI 的投资顺序 |

### 现有项目可以直接试的实验

1. 同一份导出构建固定镜头和曝光。用 `--gpu-profile` 找主要 GPU 阶段，检查主线程、渲染线程、流送、物理步和提交节奏。用 RenderDoc 检查多余 pass 和资源，用 Nsight Graphics 或 GPUView 定位 GPU 空洞与等待。抓帧工具会改变时间，正式统计在无抓帧时重跑。
2. 先保持重建方式不变，内部比例从 1.0 降到 0.75，记录变化。若 GPU 帧时间明显降低，优先像素着色、透明层数、全屏效果、反射和雾。若几乎不变，再分别关闭投影、替换成简单材质、切代理网格、停物理，检查 CPU 等待或分辨率无关的 pass。单次降分辨率无法证明 CPU 受限。
3. 在密集建筑使用简化遮挡体、[网格 LOD](https://docs.godotengine.org/en/latest/tutorials/3d/mesh_lod.html) 和 [Visibility Range/HLOD](https://docs.godotengine.org/en/latest/tutorials/3d/visibility_ranges.html)，比较独立节点、分区 MultiMesh、全局 MultiMesh。植被按树冠覆盖和屏幕密度切换几何、卡片、远景代理。优先降低透明过绘、远距投影和风动画更新。复用材质与纹理数组，减少独立材质实例和 shader 分支组合。
4. 如显存逼近预算，启用 `rendering/textures/streaming/enabled`，重启后将选定的 3D 大图改用 `Texture2D Streamed` 并重新导入，打开 `memory_budget_enabled`。先测近景重要材质、法线和叶片 alpha，UI 保持常规导入。按 [4.8 流送说明](https://docs.godotengine.org/en/4.8/tutorials/rendering/texture_streaming.html) 检查反馈。512 MiB 是该开关下的源码默认值，不能代表整张卡的纹理预算。
5. 比较首次启动和热缓存，打点首次出现的粒子、透明、蒙皮和特殊阴影变体。参照 [Godot 管线预编译](https://docs.godotengine.org/en/latest/tutorials/performance/pipeline_compilations.html) 在入场前触发必要变体。记录绘制期间编译数，避免一次加载全世界的材质。

## 2　内容生产、大世界与驻留

### 一次拖入，后台形成三套几何

美术只交一份高模。首先支持静态三角网格及有限 PBR 材质。拖入后立即返回占位物、导入任务 ID、预计内存和进度。后台子进程检查单位、坐标、退化面、非流形边、UV 接缝、材质数、贴图尺寸。按来源哈希、导入参数、工具及格式版本做增量缓存，支持取消和失败恢复。先给可编辑代理，完成后原子切换清单。编辑器选择、撤销、碰撞查询和无新功能的机器仍可工作。

| 产物 | 数据 | 消费者 |
|---|---|---|
| 显示几何 | 紧凑顶点、局部索引、层次簇、页表、包围界、误差、材质槽、粗根 | 主视图与有独立误差预算的阴影 |
| 光照几何 | 能保住墙厚、门窗空洞和大轮廓的独立低模、代表材质，可选距离场或表面参数化 | 探针射线、反射回退、BLAS 和遮蔽 |
| 碰撞几何 | 静态简化三角网、动态凸包组合、角色阻挡、破坏连接及质量属性 | Jolt、交互、导航与存档 |

现有导入器如果已把全模展开到内存，再在最后切块无法降低最初峰值。二进制缓冲允许按范围读取时做两遍遍历，先建空间索引，再按块转码。需全局解码的格式走受控子进程、外部排序及磁盘中间文件，明确告知预计磁盘和峰值 RAM。对跨块三角形设唯一归属和邻接带，焊接只用作拓扑标识，保留材质、硬边、切线和 UV 分裂。超限、拓扑异常、透明或变形资源返回普通 Godot 网格及原因。

**数量级检查。** 假设 3000 万三角、1500 万顶点、每顶点 32 B、32 位索引，一级数据约 `(1500 万 × 32 + 3000 万 × 3 × 4) / 2²⁰ = 801 MiB`。如果切线或 UV 令顶点翻倍，约 1259 MiB。单张 8192² 的 8 bit/像素块压缩纹理，含全套 mip 约 85.3 MiB，三张约 256 MiB。尚未算 LOD、源文件、解码副本、光照和碰撞。单纯减少 draw 无法解决这些驻留成本。

### 在 GPU 分簇前先完成世界分区

- 以 64/128/256 m 为候选，按实测镜头速度、建筑尺度和最坏加载时间选网格。为道路、地下、室内和跨格地标提供显式分层、依赖列表和稳定 ID。远区烘焙普通 HLOD 代理和低频照明。借鉴 [UE 分区 HLOD](https://dev.epicgames.com/documentation/unreal-engine/world-partition-hierarchical-level-of-detail-in-unreal-engine) 的卸载后代理，并保留 Godot 场景为编辑单位。
- 分开调度可见区、物理区、阴影投射区和 GI 采样区。候选预取距离至少覆盖 `速度 × 加载到激活的 P99 延迟 + 视野提前量 + 安全边界`。传送时先固定目标区代理和碰撞。高速运动保留前向预测和后方滞回，避免过边界反复装卸。
- [ResourceLoader](../../core/io/resource_loader.cpp#L700) 负责普通资源异步请求。先查状态再取结果，主线程按时间片实例化和注册节点。大几何页独立处理压缩块和上传队列。禁止逐帧阻塞读回或在 IO 回调中直接改 SceneTree。历史页由 GPU 完成信号或足够的帧代数保护，区块卸载后丢弃旧世代的回调。
- 建立统一世界坐标。远离原点出现抖动时对比 [双精度构建](https://docs.godotengine.org/en/latest/tutorials/physics/large_world_coordinates.html) 与格坐标加局部浮点。双精度需相同配置的编辑器、模板及扩展。相对相机坐标同时供上一帧矩阵、粒子、物理和 GI 使用，跨原点时校正或清空历史。
- 8 GiB 机器先用 **6 GiB 应用预算** 做压力测试。举例分配 2.25 GiB 纹理、1.00 几何、0.75 渲染目标与历史、0.50 阴影、0.75 GI 及追踪、0.75 其余和瞬态。合计 6.00 GiB。按驱动可用预算动态收紧，显存统计另计编辑器和桌面。设置高低水位，先退远景 mip 与非关键页，永不逐出当前所需的根代理。报告池内与池外占用，防止把同一资源重复计入。

**AI 工作流。** 编辑端提供一条可无界面执行的导入指令和 JSON 报告，含源哈希、错误三角形范围、页数、LOD 误差分布、代理体积和峰值。生成物按稳定 ID 引用，源场景只存配置。自动化可复现失败、定位回归、重跑单个区块，避免 AI 重写大量二进制资产。

## 3　虚拟几何的最小实现与升级条件

目标是镜头靠近时细节充分，远区与不可见部分的成本受限。参考 [SIGGRAPH 2021 公开课](https://advances.realtimerendering.com/s2021/Karis_Nanite_SIGGRAPH_Advances_2021_final.pdf#page=122) 中的层次有效切面及流送原则，以及 [Epic 对聚合几何的说明](https://dev.epicgames.com/documentation/unreal-engine/working-with-naniteenabled-content)。实现仅使用 master 现有组件和新写的项目代码。

### G1　先证明带层次的离线数据正确

1. 在可关闭的模块或独立命令行工具中复用 [meshopt_buildMeshlets](../../thirdparty/meshoptimizer/meshoptimizer.h#L731)、[meshopt_partitionClusters](../../thirdparty/meshoptimizer/meshoptimizer.h#L856) 和 [带属性简化](../../thirdparty/meshoptimizer/meshoptimizer.h#L541)。按不透明材质和空间邻近建叶簇。测试 64/124 与 128/128 两组顶点/三角形上限。用表面积、边界、三角形密度和简化率选型。
2. 将相邻簇分组，在组内焊接拓扑、约束外边界，简化到约一半三角后再分簇。重复到粗根。对细长面、孤岛、非流形和大量 UV 缝记录失败率，无法减面就停止。不同层共用边缘量化格和一致的边界坐标。保留法线、切线、颜色和材质误差上限。
3. 父组几何误差不能低于子组。先以世界空间绝对误差和保守包围球为准，验证简化器返回的归一化误差是否已换算。透视近似 `像素误差 = 物体误差 × 最大尺度 × 内部高度 / (2 × tan(垂直视角/2) × max(近裁面, 球心深度 − 半径))`。正交视图另算。非均匀缩放或剪切使用保守变换上界。最终用图像校验校准阈值，初试 0.5/1/2 px。
4. 选择同一组的完整父表示或完整子集合。共享依赖要同时满足，避免重复、开缝和孔洞。粗根常驻，缺页时回退到完整可用祖先，跨阈值设置滞回。调试模式用随机缺页、逐帧变焦、相机入物及跨分区验证覆盖。只锁边界不能自动保证任意层级切换正确。
5. 清单至少记录版本、源哈希、材质表、根节点、簇组依赖、误差与页偏移。试 64/128 KiB 压缩页，按共同访问的簇打包，记录跨页依赖、解码放大和尾部浪费。传输与 GPU 常驻格式分别测量。先做 CPU 解压和环形上传，若 CPU 解压确为瓶颈才加入 GPU 解码。

### G2　再证明 GPU 路径能省时间

- **实例层。** 先用普通代理跑通 GPU 常驻实例表。每条记录包含边界、当前与上帧变换、网格和材质 ID、世代、可见掩码。只传变化段。区块粗筛后，计算着色器进行视锥、LOD 和遮挡剔除，按管线与材质压紧可见项。可参考 [Unity 6 GPU Resident Drawer](https://docs.unity3d.com/cn/6000.0/Manual/urp/universalrp-asset.html) 的职责划分，保留 CPU 回退。
- **簇层。** 层次遍历只细化像素误差过大的可见组。GPU 申请缺页去重、限流，异步隔若干帧回读，按预计像素收益、缺页年龄、镜头运动排序。禁止在关键路径用同步 readback 等待可见数。队列溢出时画粗代理，同时打计数。
- **遮挡。** 第一遍用上一帧深度金字塔预测，绘制保守可见物并生成当帧金字塔。第二遍复测被遮挡候选。Godot 反向 Z 下若存最远遮挡深度，应按最小值归约，比较候选最近深度并加保守偏置。覆盖完整屏幕矩形，处理近面相交、空深度、多视图和抖动。传送、切镜和大规模遮挡体移除时禁用旧遮挡。阴影按光源单独判定。
- **提交。** 第一版优先计算着色器压紧可见索引或顶点引用，再按材质桶间接绘制，保留硬件光栅与现有 Forward+ 材质。检查 RD 缓冲用途、读写屏障和跨帧释放。算清每帧展开索引带宽，必要时转成顶点拉取。仅在小三角吞吐确实受限时做软件光栅试验。当前 RD 公共绘制接口没有直接的 mesh shader 提交路径，硬件报告支持也要另做驱动接入。
- **着色。** 先限定单面静态不透明 PBR。深度、法线粗糙度、速度、主颜色、方向光阴影、选择高亮和 GI 代理一起验收。跳过不支持的材质并回到普通网格，避免双绘。透明、蒙皮、顶点位移、双面树叶和长条发丝单独归类。可见性缓冲方案需要重建重心坐标、导数、纹理梯度、材质分桶和 MSAA 边界，达到性能门槛再立项。

**通过条件。** 对相同镜头、相同轮廓误差的优化版普通 LOD/HLOD 比较。先在 3 个不同类型扫描场景分别测冷启动、稳态与缺页。建议立项门槛为几何受限场景 GPU P95 降至少 20%，或相同时间下有效几何细节提高一档，同时全帧 P99 不恶化超过 5%。无裂缝、根代理缺失和阴影错位属于硬条件。若只有合成球或单一岩石受益，暂不扩展为通用路径。

## 4　动态光照、阴影与反射

### 从已有能力走到可破坏场景

当前 [Environment 定义](../../doc/classes/Environment.xml#L218) 明确 SDFGI 能处理动态灯，无法可靠表示动态遮挡和动态自发光。场景侧 [按烘焙几何标志收集](../../servers/rendering/renderer_scene_cull.cpp#L3305)，距离场区域重建包含 [jump flood](../../servers/rendering/renderer_rd/environment/gi.cpp#L2251)。移动相机、跨级联、开门和拆墙要分别测。不能仅把一个会移动的门改成 GI Static 期待其间接阴影同步更新。小型封闭区域可对照 VoxelGI。固定环境可用 LightmapGI 验证光能和低档性能。

[UE 的公开技术说明](https://dev.epicgames.com/documentation/en-us/unreal-engine/lumen-technical-details-in-unreal-engine) 及 [SIGGRAPH 2022 课程](https://advances.realtimerendering.com/s2022/SIGGRAPH2022-Advances-Lumen-Wright%20et%20al.pdf#page=65) 展示了屏幕命中、离屏几何、表面缓存与辐射缓存配合。其 [性能指南](https://dev.epicgames.com/documentation/en-us/unreal-engine/lumen-performance-guide-for-unreal-engine) 给出的主机目标是在内部 1080p 时，60/30 FPS 分别约 4/8 ms 用于 GI、反射及相关体积雾工作。这是特定平台设计目标，不能拿来当本机测量或作为胜负比较。

| 阶段 | 可独立交付的价值 | 边界与验证 |
|---|---|---|
| L0　主线基线 | 近场直接光、分级阴影、反射探针、按材质启用 SSR，控制 SDFGI 级联数、更新频率和半分辨率 | 静止、跑动、室内外切换各测。半分辨率会损失接触细节，级联减少会缩短覆盖。禁止把 SSIL 与 GI 盲目相加造成重复能量 |
| L1　动态漫反射 | 复用主线 RD 做稀疏更新的世界空间辐照度探针，先支持一间可拆墙房间。低档允许预计算远场，动态档在近场追踪几何代理 | 只解决间接漫反射。薄壁、探针埋入几何、快速开门与亮暗切换是关键风险 |
| L2　离屏命中与反射 | 屏幕命中优先，未命中或低置信时查询离屏代理。粗糙面用环境与缓存，光滑面限量追踪。镜面单列平面反射或高档精确追踪 | 用屏外彩色物体、黑屏边缘、快速旋转和镜中角色验证。屏幕空间无法恢复屏外信息 |
| L3　扩展质量 | 只对收益明显的静态表面建多方向卡片及按需图集，预算化更新辐亮度。增加近场高精度命中材质与多次反弹近似 | 统计未覆盖表面积、重复照明、更新延迟、图集带宽。无覆盖用探针或环境回退。动态蒙皮物体先用独立代理 |

**L1 实施细节。** 参考 [DDGI 论文](https://jcgt.org/published/0008/02/01/) 的可见性加权，建立随相机平移的探针网格。每个探针保存方向辐照度和距离一、二阶矩，做遮挡权重、法线偏移、重定位与无效探针剔除。用滞回积累，光照或几何突变时降低历史权重。例算 24×12×24 共 6912 个探针，每帧更新 1/8，每个 64 条射线，共 55,296 条/帧/级。60 FPS 下均匀轮转约 133 ms，突变区必须抢占。按重要度、变化量与年龄排序，留出防饥饿配额。射线数无法直接换算毫秒，需拆开追踪、命中着色、滤波和应用计时。

**两条几何查询路径分开验收。** RD 通用计算路径先用分区 BVH 或局部稀疏体素遍历，在所有目标后端实现一致的动态近场。若 `SUPPORTS_RAY_QUERY` 可用，可将命中查询替换为不透明简化 BLAS、分区静态几何、活动刚体实例和近场 TLAS。每帧预算内重建，分别记 scratch 峰值和同步代价。当前头文件仅明确提供 create/build，不预设高效 refit 或压缩已可用。低预算画质档允许退到预计算探针或主线 SDFGI，明确标注动态遮挡限制。两套路径共享脏区、探针与诊断，不同时维护全场景两份完整高模。持续跟踪 [Godot 渲染优先级](https://godotengine.org/priorities/)，未进入该提交的特性不计入交付能力。

**破坏时的正确性。** 事件携带旧、新包围盒、开洞拓扑、版本、材质和世界格。立即移除旧遮挡体和影子，近处重新分配探针更新预算，清掉受影响反射/时域历史。光源影响和间接传播可超出包围盒，向相邻格与受影响采样方向扩散。建议拆墙后首帧直接光可见、中心区域 4 帧内明显响应、稳态亮度误差 10% 内的收敛时间小于 0.5 秒。固定曝光下与相同场景充分收敛帧及离线参考分别比较，保留漏光热图。

### 阴影与很多盏灯

1. 先用普通方向光级联、较短阴影距离、shadow mesh 和按投影面积分级的局部光。远处静态遮挡缓存，角色和附近车辆保留动态投影。参考 [UE 虚拟阴影的失效分析](https://dev.epicgames.com/documentation/en-us/unreal-engine/virtual-shadow-maps-in-unreal-engine)，做每光源的更新次数、脏面积与重复绘制图。
2. 若阴影持续超预算且静态命中率高，再原型化单方向光虚拟阴影。相机周围按层分配页，接收面反馈标记需求，固定物理页池，页边留过滤宽度，漏页回退低分辨率级联。世界空间对齐，静动分开，风动叶片限制失效范围。快速日照旋转及破坏潮会使缓存失效，必须对比最坏帧。
3. 城市夜景先限制带阴影局部光的屏幕覆盖，做可见度、能量与滞回排序。只有数百灯材质确实受限，再验证 [ReSTIR DI](https://research.nvidia.com/labs/rtr/publication/bitterli2020spatiotemporal/) 的候选重采样与时空复用。参考 [MegaLights 的取舍](https://dev.epicgames.com/documentation/en-us/unreal-engine/megalights-in-unreal-engine)，衡量低采样下噪点、去噪开销和运动拖影。该技术针对直接光，与间接光探针职责不同。

## 5　电影感画质的验收顺序

**首要目标是运动中的连续性。** 同一资产、天气、曝光和运镜做 A/B。离线高采样图只做光照、材质和构图参照，最终以实际播放速度与逐帧差分验收。固定输出、相同操作延迟和相同内容覆盖比较，分别报告真实渲染帧率、内部分辨率和重建方式。

| 环节 | 优先做的事 | 怎样发现退化 |
|---|---|---|
| 曝光与色彩 | 使用米制尺度、[物理灯光与相机](https://docs.godotengine.org/en/4.8/tutorials/3d/physical_light_and_camera_units.html)，灰卡和已知反射率校准。固定手动曝光对比 [AgX、ACES](../../doc/classes/Environment.xml#L439)，再做自动曝光速度和 LUT。先以 SDR 母版验收 | 日照转室内、窗户高亮与肤色连续，检查亮部色偏、黑位和曝光抽动。此提交 [Windows Vulkan HDR 输出查询](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L7521) 返回 false，内部 HDR 计算和 HDR 显示输出需分别验证 |
| 材质与细节 | 规范纹理色彩空间、法线方向、粗糙度与金属度。高模烘焙微表面，保留轮廓，材质按距离削减层数。法线方差调整远处粗糙度，保留 alpha coverage | 横移镜头观察高光爬动、植被闪烁、mip 跳变和贴图接缝。对比细材质和几何减面各自收益 |
| 人物特写 | 近景启用皮肤次表面散射、眼球双层高光、分区微法线和有限导发，衣物和头发写可靠速度。远景按像素尺寸切普通材质和卡片 | 面部转动、逆光发丝、眼睑和衣领接触，防止蜡感、穿插与时域残影 |
| 景深与空气透视 | 雾按视锥体分辨率、最大距离和局部体积控制。物理景深与焦点跟踪服务于叙事镜头。运动模糊在速度场可信后做可选效果 | 焦外亮斑、人物轮廓漏色、窗格与光柱拖尾。交互和过场分别调焦，先保证可读性与延迟 |
| 水面与透明 | 水面远处分频谱和反射探针，近处与 SSR 或少量平面反射组合。粒子用低分辨率离屏合成和深度感知上采样做 A/B | 复测水线、折射边缘、深度排序和大面积湿雾。真实总成本计入额外相机、透明过绘及复合 |

### 先完善时域数据，再评价超分

[当前 Forward+](../../servers/rendering/renderer_rd/forward_clustered/render_forward_clustered.cpp#L2585) 已向 FSR2 提交颜色、深度、速度和 reactive 资源，但该处 `reset_accumulation` 固定为 false，[封装层](../../servers/rendering/renderer_rd/effects/fsr2.cpp#L850) 没有独立提交 transparency/composition mask。相机切换是否触发其他资源重建需实测，这两处代码只说明风险。按 [AMD 时域输入说明](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/super-resolution-temporal/) 检查各缓冲值域、反向 Z、抖动方向、曝光和清晰度。

1. 新增每视图历史世代号。在切镜、传送、大幅 FOV 改变、世界原点切换及尺寸变化时，按需重建或重置 FSR2、TAA、SSR、雾、GI 和上一帧遮挡。局部破坏使用局部拒绝掩码，避免全帧反复清空。立体视图和反射视图独立管理。
2. 每个实例、骨骼、软体顶点和程序化风动画均能给出前后帧位置。出生或更换拓扑时降低历史置信，遮挡解除用深度、法线和材质 ID 做拒绝。透明发丝、细树叶和自发光粒子检查 reactive 写入。建立速度箭头、历史权重与拒绝原因视图。
3. 同一机位实测原生 TAA、原生 FSR2 和 [不同内部比例](https://docs.godotengine.org/en/4.8/tutorials/3d/resolution_scaling.html)。动态分辨率先用少量离散档，按平滑后的 GPU 时间和迟滞切换。检查尺寸变化是否重新分配缓冲或销毁历史。CPU、阴影、体素更新受限时不继续降内部像素。
4. 需要其他超分时先定义内部输入接口，逐平台检测后端。AI 插帧仅作为可选显示增强，不能进入基础帧时间、物理步或输入延迟达标统计。首期无需外部分支代码。

### 维护边界

- **项目层 / 编辑器插件**负责导入 UI、世界格、HLOD、对照镜头、质量档和内容验证。先用脚本试验。GDExtension 适合数据处理和独立求解器，不能假定能直接访问 Forward+ 私有列表。
- **可选 C++ 模块**管理几何文件、构建缓存、页调度、物理代理和脏区事件。主线 meshoptimizer、Jolt 编译依赖显式声明，模块关闭时普通资源仍可加载。引擎对象生命周期用 RID、世代及线程安全队列管理。
- **少量引擎接点**留给 Forward+ 主深度、颜色、速度、阴影和 GI，必要时扩展 RD 特性探测与间接计数。CompositorEffect 适合独立后效和验证，无法单靠后效免去场景原始提交。为每步提供禁用开关、缺功能设备回退、缓存版本迁移及无画面差异测试。通用路径在 Vulkan、D3D12、Metal 三个 RD 后端共同验收，专有加速路径按能力单独开放。
- **长期同步**只从用户认可的 master 提交更新。每轮先跑禁用新特性的兼容性测试，再比开关两侧帧时间、内存和图像。禁止给默认 Forward+ 强加全屏缓冲、额外遍历或着色器变体的常驻成本。

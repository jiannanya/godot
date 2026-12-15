# RHI 设计、驱动差异与跨后端测试

[决策报告](README.md) · [渲染实施](RENDERING.md) · [运行时数据](driver_results.jsonl) · [复现方法](BENCHMARKS.md)

## 1　采用主线现有的渲染硬件抽象层

以 `2940f795` 为唯一基线。RHI 指渲染硬件接口。在 Godot 里，算法层通过 **RenderingDevice（RD）** 管理资源和提交命令，**RenderingDeviceGraph（RDG）** 追踪命令间资源依赖，**RenderingDeviceDriver（RDD）** 将它们落实到设备。逻辑渲染方法 Forward+、Mobile 与平台驱动是两个维度。参见 [Godot 渲染器架构](https://docs.godotengine.org/en/4.8/tutorials/rendering/renderers.html) 与 [RD 合成器](../../servers/rendering/renderer_rd/renderer_compositor_rd.cpp#L38)。

```text
美术源资产 → 不依赖平台的可见性层次、代理、材质及流送清单
                      ↓
渲染场景 / 世界格 / 物理事件 → 跨视图共享的实例、页、灯光及失效数据
                      ↓
Forward+ 及可选 Mobile 子集 → 共享 RD 算法和着色器变体
                      ↓
RenderingDevice → RenderingDeviceGraph → RenderingDeviceDriver
                                            ├─ Vulkan
                                            ├─ D3D12
                                            └─ Metal
```

Compatibility/GLES3 独立消费普通代理、传统材质、简化灯光和 CPU 物理。其不走同一 RD 计算路径。移动 RD 可按设备限制选子集，不能由“支持某 API”推断支持整个高档渲染器。首个桌面交付版本把 Vulkan、D3D12、Metal 的通用路径同时列入验收。任一目标平台未实测，均不得宣称跨平台已完成。

## 2　逐层核查公共接口和实现

| 事项 | Vulkan | D3D12 | Metal | 对算法层的约束 |
|---|---|---|---|---|
| 计算间接调度 | [实现](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L6810)，实测通过 | [实现](../../drivers/d3d12/rendering_device_driver_d3d12.cpp#L5691)，实测通过 | [驱动转交](../../drivers/metal/rendering_device_driver_metal.cpp#L2311) 至 [编码器](../../drivers/metal/metal3_objects.cpp#L1732)，待真机 | 用 RD 两条计算列表，显式记录写入和间接读依赖 |
| 普通间接绘制 | [原生提交](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L5836)，多 draw 等能力需另查 | [ExecuteIndirect](../../drivers/d3d12/rendering_device_driver_d3d12.cpp#L5125)，使用既定命令签名 | [Metal 3 循环编码](../../drivers/metal/metal3_objects.cpp#L1489) | 首版每材质桶一条命令，空桶写零，避免按簇提交。不能假设多 draw 的 CPU 成本相同 |
| GPU 指定绘制条数 | [计数入口](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L5842) 存在，设备功能启用与上层调用仍需验证 | [计数缓冲入口](../../drivers/d3d12/rendering_device_driver_d3d12.cpp#L5137) 存在 | [Metal 3 计数入口](../../drivers/metal/metal3_objects.cpp#L1506) 返回未实现 | [RDD](../../servers/rendering/rendering_device_driver.h#L698) 有虚函数。[RD](../../servers/rendering/rendering_device.h#L1572) 与 [RDG](../../servers/rendering/rendering_device_graph.h#L938) 暴露的普通路径传入固定数量。新增从计数缓冲读取时要补全整条链 |
| 光追资源 / Ray Query / RT Pipeline | [创建结构](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L6384)，[按设备返回](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L7517)。本机两项 true | [结构与管线方法直接报不支持](../../drivers/d3d12/rendering_device_driver_d3d12.cpp#L5750)。本机两项 false | [结构与管线方法直接报不支持](../../drivers/metal/rendering_device_driver_metal.cpp#L2380) | 全动态基础档必须拥有共享计算查询方案。仅在探测成功并通过正确性测试后选用硬件追踪。这些限制指本次引擎提交 |
| FP16、设备地址、纹理原子、时域增强 | [Vulkan 查询](../../drivers/vulkan/rendering_device_driver_vulkan.cpp#L7496) | [D3D12 查询](../../drivers/d3d12/rendering_device_driver_d3d12.cpp#L6120) | [Metal 查询](../../drivers/metal/rendering_device_driver_metal.cpp#L2788)，含 MetalFX | 基线使用 FP32、显式绑定、缓冲区索引、分阶段归约。可选加速以能力位和实际格式支持为准 |

**容易误判的两个细节。** D3D12 这里的调用未按任意 `p_stride` 重新创建命令签名，Metal 3 则显式按步长递增。跨平台先统一紧凑命令布局，验证多条命令的步长和偏移。Vulkan 下的硬件扩展列表也不等于 Godot 已启用的能力。所有测试同时记录实际驱动、适配器、特性、格式、限制及回退原因。

## 3　可直接拆分的开发接口

以下是新增职责建议，均非现有 API 的功能承诺。

1. **能力与质量档分离。** RD 初始化时从 [Features 与 Limit](../../servers/rendering/rendering_device_commons.h#L1003)、`has_feature`、`limit_get`、纹理格式与用法检测建立设备能力记录。缺失的计数间接绘制、最大命令批次、子组运算、稀疏映射、加速结构更新等按需求新增，默认不可用。按能力、项目画质、实测耗时和内存分配选择实现。允许工具强制关闭每种加速以验证同一设备的回退。
2. **统一数据协议。** 通用离线格式不存 GPU 地址、驱动对象和平台二进制。约定页号、相对偏移、量化尺度、索引宽度、材质槽、稳定实例 ID、前后变换和世代。GPU 存储按明确对齐打包，C++ 布局静态断言和跨端校验和共同验证。纹理编码按目标平台派生，场景与几何构建只维护一套。
3. **RD 公共算法。** 场景表、页驻留、实例和簇剔除、深度金字塔、可见列表压紧、探针更新、降噪、时域重建及视觉物理全部位于共享层。共享着色器采用引擎编译链，变体只依赖能力和质量，避免按厂商复制算法。通用版不用 subgroup 宽度常量、裸设备指针、bindless、mesh shader、硬件光追或专有超分。软件页表和固定数组提供起点。纹理、采样器、storage buffer 数与 workgroup 大小按最小设备限制验证。
4. **依赖与内存。** 上传写 → 计算读 → 可见项及间接参数写 → 间接读、顶点读 → 深度写 → 金字塔读写 → 复测 → 颜色与速度 → 间接照明和历史。复用 [RDG 的资源追踪](../../servers/rendering/rendering_device_graph.h#L873) 与 [间接读登记](../../servers/rendering/rendering_device.cpp#L7199)。跨帧历史和常驻池单独维护回收世代。图内临时资源先量生命周期再复用，禁止把尚未完成的页覆盖。同步机制由驱动控制，优先单队列正确性，具备能力且实测受益时再重叠计算。
5. **光照查询统一语义。** 定义相同的世界空间射线、最大距离、掩码、法线偏置、命中距离与几何 ID。通用路径使用 RD 计算着色器遍历简化 BVH 或稀疏体素。硬件路径按能力替换查询。共享材质命中近似、可见性、探针更新及历史。对动态门窗、薄壁、碰撞代理偏差单列误差。若目标必须在所有后端支持硬件光追，需要另列驱动、着色器翻译和加速结构工程。
6. **时域输入统一。** 每视图提供颜色、线性深度约定、速度单位、抖动、曝光、历史失效和透明响应。先保证共享 TAA 和可用的 FSR2，平台专有重建只作为可选策略。统一世界事件驱动历史失效，避免按驱动维护不同的游戏行为。

### 从硬件差异退回相同内容

| 条件 | 同一内容如何继续运行 |
|---|---|
| 计数式绘制不可用 | 固定材质桶加零实例命令。若提交仍贵，合并桶并按区域做 CPU 粗筛 |
| 快速原子、子组操作不可用 | 采用两遍计数、前缀和与压紧。遮挡优先硬件光栅，避免把 64 位原子作为要求 |
| 追踪、设备地址或稀疏资源不可用 | 计算查询、页号与相对偏移、固定池和软件页表 |
| 预算不足或无 RD | 普通 HLOD/LOD、烘焙或低频探针、简化阴影及物理代理。明确降级的动态性和精度，保证玩法状态一致 |

## 4　同一套代码的跨驱动结果

同一个双后端 Windows Release 程序、同一 RTX 3050、同一共享场景。每项 3 轮，每轮 120 帧预热加 480 帧。下表为各轮分位数的中位数，单位 ms。硬件和系统负载单一，结果只说明这里的成本差异。[逐轮结果](driver_results.jsonl) 可重新汇总。

| 场景 | Vulkan GPU P50 / P95 / P99 | D3D12 GPU P50 / P95 / P99 | Vulkan / D3D12 主循环 P50 |
|---|---:|---:|---:|
| 方向光阴影 | 2.540 / 2.949 / 3.056 | 2.654 / 3.140 / 3.222 | 3.833 / 2.897 |
| 25 组 MultiMesh | 2.724 / 3.125 / 3.270 | 2.805 / 3.254 / 3.372 | 3.304 / 3.034 |
| 阴影加移动三级 SDFGI | 6.547 / 8.433 / 11.005 | 8.877 / 11.313 / 14.504 | 7.845 / 9.098 |
| 阴影加三级 SDFGI、SSR 和体积雾 | 7.661 / 9.309 / 11.714 | 10.344 / 12.992 / 16.068 | 9.094 / 10.486 |
| 同上，25 组、两级 GI、半分辨率 GI | 5.214 / 8.584 / 10.729 | 5.959 / 10.898 / 14.233 | 6.206 / 6.463 |

两端调低 GI 和改变分组均改善中位耗时，但覆盖范围和精度也变了。D3D12 组合场景 P99 仍达 14.233 ms。建议先拆分移动时的体素重建、探针、屏幕应用和资源状态转换耗时，再决定跨端工作组、图集格式及更新配额。方向光组甚至出现 GPU 时间和主循环时间的排序不同，不能由此为玩家强选某个驱动。

**额外的 RD 正确性试验。** [共享探针](probe/probe.gd) 的 `check_indirect` 用本地 RD 创建两条计算列表。第一条写入 `8 × 1 × 1` 工作组数，第二条从同一缓冲间接调度，以每组 8 个线程写入 64 个值。两端各跑 3 次，64 个值及第 65 个保护值全部通过。仅在测试结束同步一次。这验证了简单的计算写入到间接读取链条，尚未验证 GPU 间接绘制、多命令步长、真实虚拟几何或光追。正式渲染需在主设备中执行。

## 5　跨端验收矩阵

- 每个变更运行 CPU 参考剔除与 GPU 可见集合对照，检查零实例、非零偏移、多个桶、队列溢出、随机丢页、跨帧释放、反向 Z、切镜、多个视口及设备重建。分别强制关闭可选特性。可见性不能漏掉真实可见项。
- Windows 测 Vulkan 与 D3D12，同机同镜头。Linux 测 Vulkan。Apple Silicon 真机测 Metal，分别测统一内存峰值、编码开销和可用的时间戳精度。至少覆盖不同厂商独显和集显。支持移动时另跑 Mobile RD，记录带宽、持续功耗与降频。Compatibility 验证可玩性和资源回退。
- 每个后端分别出昼夜、浓雾、雪坡、涉水、传送和局部破坏的图像与时间序列。对静态金图设置容差，对动态画面计算重投影后闪烁与遮挡解除拖影。超出阈值追查 shader 翻译、精度、资源依赖及历史。将着色器编译失败、错误降级、越界和资源泄漏列为阻断项。

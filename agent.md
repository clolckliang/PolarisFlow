# PolarisFlow 编程助手协作指南

适用于在此仓库工作的编程助手和维护者。自动发现入口为 [AGENTS.md](AGENTS.md)。

## 项目目标与当前边界

围绕 Windows、RX 590 8GB、PotPlayer 和 MPC Video Renderer 开发视频插帧。第一目标是高质量的 1080p 24/30 → 60 fps，兼顾 24000/1001 → 60000/1001。4K 指显示输出，原生 4K 插帧另行验证。优先保留片源细节、运动边界和正确的切镜时序。

当前交付物是 C++20 离线 NV12 转换器、可选 Vulkan 运动搜索与合成及 Windows D3D11 能力探针。可选的 [MPC-VR 接入预览](docs/mpcvr.md) 提供 DirectShow 适配器和输入 PTS 观察。Windows [FRC 包装器](docs/frc-quickstart.md) 已支持逐行 NV12 插帧和 P010/P016 直通。高位深插帧、HDR 与神经融合仍待验证。控制面板、预览和增强接口见 [实施清单](docs/deepseek-tasks.md)。查看[设计说明](docs/design.md)了解取舍。需要引入外部库或权重时，记录来源、版本、许可、硬件要求和无该依赖时的行为。

## 从哪里开始修改

先查看 `git status --short`、当前任务相关的实现和现有测试，保留工作区已有改动。按任务选择入口。

| 任务 | 优先阅读 | 验证重点 |
| --- | --- | --- |
| 帧率、时间和片尾 | [Cadence](src/flow.cpp)、[转换循环](apps/convert.cpp) | 有理数长期无漂移、首尾、非整数倍率 |
| 运动搜索 | [Matcher 接口](include/polaris/flow.hpp)、[CpuMatcher](src/search.cpp)、[多尺度搜索](src/pyramid.cpp) | 位移正负、SAD、平局、右下残块 |
| Vulkan 资源与着色器 | [主机端](src/vulkan.cpp)、[计算端](shaders/sad.comp)、[合并](shaders/merge.comp) | 布局、同步、资源寿命及 CPU 对照 |
| 切镜、置信度和合成 | [Pair](src/flow.cpp)、[投影](src/synthesis.cpp)、[共享内核](shaders/warp.inc) | 静止、平移、遮挡、UV 顺序和留出帧画质 |
| 渲染器接入 | [host.cpp](renderer/host.cpp)、[prepare.py](renderer/prepare.py)、[probe.hpp](renderer/probe.hpp) | 不改子模块工作树和已安装 MPC-VR 的 CLSID。默认不采集时间戳，不注入帧 |
| 插帧滤镜 | [frc/](renderer/frc/)、[filter_graph.cpp](tests/filter_graph.cpp)、[filter_graph_io.cpp](tests/filter_graph_io.cpp) | 开启 `PF_FRC`，跑 `filter-graph`、`filter-dll` 与 `filter-graph-io`；默认透传，只有 `POLARISFLOW_FRC=1` 才插帧，输入必须逐行 NV12。安装与实播步骤见 [frc-quickstart](docs/frc-quickstart.md) 与 [install_frc.ps1](tools/install_frc.ps1) |
| Windows 视频能力 | [pf-probe](apps/d3d11_probe.c) | 区分枚举成功、创建成功和实际处理成功 |
| 工程与命令行 | [CMake](CMakeLists.txt)、[cli.py](tests/cli.py)、[自动构建](.github/workflows/build.yml) | 默认 CPU 路径、可选依赖、输入输出保护 |

## 保持一致的行为

1. **帧的生命周期**。输入是紧密排列的 8-bit NV12，Y 后跟交错 UV。宽高均为偶数。Pair 借用匹配器和两帧的只读视图，匹配器也必须始终有效，最后一次渲染完成前不得复用或释放对应缓冲。后续接入 D3D11 时单独处理行跨度。
2. **时序**。保留 Cadence 的整数余数。不要用累计浮点时间或固定中点替代分数相位。命中原始时刻时逐字节复制。硬切前保持左帧，到右端点切换，片尾保持最后一帧。
3. **运动场**。Search 的步长为 4 或 8，块为 8×8，向量单位是 1/pel 个亮度像素。CPU 与 GPU 先比 SAD，再比长度平方和有符号 dy、dx。整数赢家和零位移都参与局部细化。pyramid 的粗层候选只在原始亮度残差严格下降时替换。不可越过像素边界和指定半径。
4. **Vulkan 接口**。搜索缓冲区为紧密排列的两帧 Y 和正反向三整数记录。合成缓冲区为两个分别补齐到 4 字节的 NV12、三个整数一组的投影场和输出。CPU 与 GLSL 共用 warp.inc。工作组所有线程必须参与屏障。修改布局后重建 sad、warp、merge 三个着色器，检查边界、重用、缩放和非中点相位。
5. **参考与实验**。等价优化应与 CPU 基线逐字节比较。若新算法有意改变运动场，保留可选基线，补充针对差异的画质和时序测试。不要仅放宽原有断言来通过测试。

## 验证和交付

以 [README](README.md) 的构建命令为准。默认 CPU 构建无需 Vulkan SDK。Python 可用时确认 CTest 列出 `cli`。只启用 `PF_VULKAN` 不会注册 `gpu-parity`，还要开启 `PF_GPU_TESTS`。

| 变更范围 | 对应检查 |
| --- | --- |
| MPC-VR | 初始化子模块，开启 PF_MPCVR，运行 edition-timing 和 edition-overlay。Windows 另跑 adapter-com，有后端时检查 --backend 和实播 |
| 说明文档 | 核对相对链接、文件名大小写、命令与预期帧数，执行 `git diff --check` |
| C++ 核心和 CLI | 构建 Release，执行 `core`、`cli`，在 [tests/core.cpp](tests/core.cpp) 或命令行测试中增加能复现问题的样例 |
| Vulkan 和 GLSL | 重新生成 sad.spv、warp.spv 和 merge.spv，运行 `gpu-parity`，记录设备名。安装 SPIR-V Tools 时分别用 spirv-val 检查；sad/warp 已验，merge 待补。`gpu-parity` 已含层级用例（测试内设置 `EXP_HIER=1`），会覆盖 merge 的 CPU/Vulkan 对照 |
| 画质或性能 | 执行[留出帧实验](docs/validation.md)，列出改动前后的差异、输入哈希、后端和配置，区分每对输入帧与每个输出帧的耗时 |

提交前只暂存本次变更，检查 `git diff --cached --check` 和 `git diff --cached --stat`。遵循仓库 .clang-format，避免无关格式化。不要提交凭据、个人路径、电影片段、生成的二进制或本机探针日志。修改参数或行为时同步更新示例。报告实际执行的检查、环境和限制，软件 Vulkan 结果不能用于声明 RX 590 实时性能。

## 后续实验顺序

若任务未指定优化方向，优先在同一片段上定位误差和瓶颈。优先排查 bikes 的快速遮挡、块边界及低置信度区域。避免根据单段片源调整默认档位。性能方向先分开计时上传、搜索、回读和合成，再评估复用资源或并行调度。播放器接入阶段增加 PTS、seek、flush、设备重建和外挂字幕测试。

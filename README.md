# PolarisFlow

自有代码采用 [Apache-2.0](LICENSE)。已有单独许可声明的文件和上游代码保留原许可。包含 MPC-VR-Edition 的 GPL 代码时，分发要求见 [NOTICE.md](NOTICE.md)。

面向 **Radeon RX 590 8GB（Polaris）** 的视频插帧实验项目。目标是在 Windows 上用 PotPlayer 播放电影，先在 1080p 源分辨率完成插帧，再由 MPC Video Renderer 输出到 4K 显示器。优先解决人物轮廓重影、镜头平移抖动和切镜混帧。

**v0.4 播放器实验** 新增独立的 x64 DirectShow 滤镜 PolarisFlowFRC.ax。它接收系统内存中的逐行 NV12，按输入时间戳生成 60 或 59.94 fps 样本，再送给 MPC-VR。默认关闭插帧。请先看 [Windows 免注册自检、PotPlayer 配置与卸载](docs/playback.md)。尚待 Windows 实播验证。

**离线核心** 支持双向半像素匹配、多尺度运动搜索和 Vulkan NV12 合成。默认 balanced，快速横移可试 pyramid。用 [pf-bench](apps/benchmark.cpp) 测量本机耗时。尚未在 RX 590 上实测。

**旧版观察工具** 保留 [v0.2 MPC-VR 接入预览](docs/mpcvr.md) 的只读属性页和可选 PTS 观察器。当前适配器不向播放器插帧。需要旧接口时切换到 [archive/v0.2-preview](https://github.com/clolckliang/PolarisFlow/tree/archive/v0.2-preview)。新 CLI 以 `--vulkan` 取代旧的着色器路径，旧画质对照使用 `--mode=reference`。

[算法设计](docs/design.md) · [复现实验与画质结果](docs/validation.md) · [开发协作指南](agent.md)

## 一帧是怎样生成的

```mermaid
flowchart TD
    A["相邻两帧 NV12"] --> B{"输出时刻与原帧重合？"}
    B -->|是| C["复制原帧"]
    B -->|否| D{"重复帧、切镜或片尾？"}
    D -->|是| E["保持前帧"]
    D -->|否| F["双向块匹配与半像素细化"]
    F --> G["投影到目标时刻并评估置信度"]
    G --> H["CPU 或 Vulkan 合成 NV12"]
    C --> H
    E --> H
```

以 24 → 60 fps 为例，前五个输出时刻落在源帧位置 0、0.4、0.8、1.2、1.6。第一个帧对可以复用同一组运动向量生成 0.4 和 0.8 两张画面。每对帧只补一张中间帧只能得到 48 fps。

## Windows 快速开始

在项目根目录打开 PowerShell。准备 Visual Studio 2022 的“使用 C++ 的桌面开发”组件、Windows SDK 和 CMake 3.21 或更高版本。Python 3 用于命令行测试，FFmpeg 和 FFplay 用于生成及预览样片。

### 1. 构建 CPU 版本

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

可选运行 `.\build\Release\pf-probe.exe`。它枚举 D3D11 视频处理能力和可创建的处理器，不修改驱动设置。FRC 能力标志只能说明驱动公布的能力，实际插帧效果需要播放验证。

### 2. 生成并预览一秒测试片

以下命令只用 CPU。请使用未占用的文件名，重复测试时可换一个工作目录或文件名。文件保存在构建目录中。

```powershell
ffmpeg -v error -n -f lavfi -i "testsrc2=size=320x180:rate=24:duration=1" -pix_fmt nv12 -f rawvideo build/input.nv12
.\build\Release\pf-convert.exe 320 180 24 60 build/input.nv12 build/cpu.nv12 4
(Get-Item build/cpu.nv12).Length
ffplay -f rawvideo -pixel_format nv12 -video_size 320x180 -framerate 60 build/cpu.nv12
```

应得到 24 帧输入、60 帧输出，输出文件为 **5,184,000 字节**。裸视频没有记录分辨率和帧率，预览时要显式传入。

### 3. 对照 Vulkan 结果

安装 Vulkan SDK，确认能找到 `glslangValidator` 和支持计算的 Vulkan 设备。保留上一步的输入及 CPU 输出。

```powershell
cmake -S . -B build-vk -G "Visual Studio 17 2022" -A x64 -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-vk --config Release --parallel
ctest --test-dir build-vk -C Release -V
.\build-vk\Release\pf-convert.exe 320 180 24 60 build/input.nv12 build/gpu.nv12 4 --vulkan --stats
Get-FileHash -Algorithm SHA256 -Path build/cpu.nv12,build/gpu.nv12
```

检查 `Vulkan:` 后的设备名和两行哈希。相同输入、半径和构建环境下，参考实现的输出应逐字节一致。Vulkan 版已内嵌两段 SPIR-V。省略 `--vulkan` 走 CPU。GPU 版保留主机投影、同步和回读。不要把本地软件 Vulkan 的计时当作 RX 590 性能。

### 4. 跑 RX 590 基准

```powershell
.\build-vk\Release\pf-tests.exe --vulkan
.\build-vk\Release\pf-bench.exe --vulkan
```

先确认 Vulkan 设备名。默认用 1920×1080 合成平移，预热两个源帧间隔，再记录 48 个间隔。加 `--quick` 只做 192×108 冒烟检查。每个源帧间隔 41.67 ms，60 Hz 每次显示间隔 16.67 ms。程序不计解码、字幕、4K 缩放和呈现，无法从计时直接推断掉帧率。

## 命令行参数

```text
pf-convert WIDTH HEIGHT SRC_FPS DST_FPS IN.nv12 OUT.nv12 [radius] [--mode=balanced|pyramid|dense|overlap|blend|reference] [--vulkan] [--stats]
```

| 参数 | 约束与示例 |
| --- | --- |
| 宽、高 | 2 到 8192 的偶数。输出尺寸与输入相同。Vulkan 还受设备缓冲区限制 |
| 输入、输出帧率 | 正整数或正整数分数，如 `24000/1001 60000/1001`。倍率范围 1 到 16。不能填 `23.976` |
| 输入 | 逐行、8-bit NV12，Y 平面在前、UV 交错在后，无行填充。每帧字节数为宽 × 高 × 3 / 2 |
| 输出 | 使用新文件名。程序拒绝覆盖已有文件。帧数为输入帧数乘帧率比后向上取整，最后一帧保持到片尾 |
| 搜索半径 | pyramid 默认 16，其余默认 4。允许 0 到 16，单位为亮度像素。0 只搜索零位移 |
| --mode=balanced | 默认。8×8 块，步长 8，半像素细化 |
| --mode=pyramid | 最多三层搜索。半径大于 4 时启用粗层，超过 8 时尝试第三层 |
| --mode=overlap / dense | 步长 4，分别使用整数或半像素搜索。用于拆分重叠与精度的影响 |
| --mode=blend / reference | 按时间线性混合或使用旧版整数块算法。两者均保护硬切 |
| --vulkan | 使用 Vulkan 执行搜索和新合成内核。reference 只加速搜索。blend 不接受此参数 |
| --stats | 输出帧对准备与每次合成的墙钟耗时分位数，含传输和等待，不含文件读写 |

## Linux 开发与回归

需要支持 C++20 的编译器。Vulkan 配置另需 Vulkan 开发文件、glslangValidator 和计算设备。没有独立显卡时可用 Mesa lavapipe 检验结果。

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure

cmake -S . -B build-vk -DCMAKE_BUILD_TYPE=Release -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-vk --parallel
ctest --test-dir build-vk -V
```

## 如何判断进展

| 问题 | 已有证据 | 还要验证 |
| --- | --- | --- |
| 采样时刻是否正确 | 分数帧率、整数倍率、原帧和片尾保护有回归测试 | 播放器实际时间戳、跳转和丢包 |
| 两种后端是否一致 | CPU 与软件 Vulkan 在测试片上逐字节一致 | RX 590 驱动上的相同测试 |
| 插帧是否提高画质 | [合成样片实验](docs/validation.md)中，balanced 在四组测试上均超过旧版，30→60 合成片仍低于线性混合 | 运动边界、遮挡和真实电影片段 |
| 1080p 能否实时播放 | 尚无 RX 590 实机数据 | 分阶段计时、帧间隔和丢帧数 |

下一步验证 RX 590 上的同步与传输开销，然后评估 D3D11 共享纹理、遮挡区域和字幕后合成。[设计说明](docs/design.md) 记录了取舍和参考资料。

## 代码导航

| 文件 | 职责 |
| --- | --- |
| [播放器滤镜](player/filter.cpp)、[送帧](player/delivery.cpp) 和 [流调度](src/stream.cpp) | NV12 协商、按时间戳插帧、重置与片尾 |
| [适配器](renderer/host.cpp) 和 [后端准备脚本](renderer/prepare.py) | DirectShow 聚合、属性页及可选时间戳观察 |
| [MVUtensils 对照](tools/compare_mvu.py) | 在相同的留出帧上比较整像素、半像素和重叠块 |
| [flow.hpp](include/polaris/flow.hpp) 和 [flow.cpp](src/flow.cpp) | 帧率调度、帧对、切镜和旧参考路径 |
| [search.cpp](src/search.cpp) 和 [pyramid.cpp](src/pyramid.cpp) | CPU 搜索、多尺度候选验证 |
| [synthesis.cpp](src/synthesis.cpp)、[warp.inc](shaders/warp.inc) 和 [warp.comp](shaders/warp.comp) | 目标时刻投影、共享定点内核和 Vulkan 合成 |
| [vulkan.cpp](src/vulkan.cpp) 和 [sad.comp](shaders/sad.comp) | 设备选择、数据传输、计算派发和块匹配 |
| [convert.cpp](apps/convert.cpp) 和 [d3d11_probe.c](apps/d3d11_probe.c) | 离线转换与 Windows 能力查询 |
| [core.cpp](tests/core.cpp) 和 [cli.py](tests/cli.py) | 算法、后端一致性和命令行测试 |
| [CMakeLists.txt](CMakeLists.txt) 和 [build.yml](.github/workflows/build.yml) | 构建选项与自动测试配置 |

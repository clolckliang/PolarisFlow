# PolarisFlow

面向 Windows 和 Radeon RX 590 8GB 的视频插帧实验工程。首个里程碑是建立可以复测的参考实现，用相同片源比较不同运动估计算法。长期目标是在 PotPlayer 和 MPC Video Renderer 中稳定播放 1080p 插帧、4K 输出的视频。

**当前版本 0.1.0** 可以离线转换定帧率 NV12 文件。暂未提供 DirectShow 滤镜、音频同步、HDR 或实时播放功能。项目采用独立编写的块匹配算法，未集成 AMD SDK、Arm 权重或其他播放器的代码。

## 从 Windows 开始

准备 Visual Studio 2022 的 C++ 桌面开发组件、Windows SDK 和 CMake 3.21 以上版本。在项目根目录用 PowerShell 执行以下命令。Python 3 可选，用于命令行测试。

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
.\build\Release\pf-probe.exe
```

`pf-probe` 查询 D3D11 的视频处理能力及可创建的处理器。它不会更改驱动配置。它报告的 FRC 标志无法证明实际插帧画质或性能。

### 可选 Vulkan 计算路径

安装桌面 Vulkan SDK，确保 PATH 可以找到 glslangValidator。使用带 Vulkan 驱动的显卡运行下列命令。测试会打印选中的设备名称，有多个 GPU 时优先选择 AMD。

```powershell
cmake -S . -B build-vk -G "Visual Studio 17 2022" -A x64 -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-vk --config Release --parallel
ctest --test-dir build-vk -C Release -V
```

### 处理第一段视频

先用 FFmpeg 生成一秒钟的测试片段。下面的文件名需未被占用，转换器会拒绝覆盖已有文件。

```powershell
ffmpeg -f lavfi -i "testsrc2=size=320x180:rate=24:duration=1" -pix_fmt nv12 -f rawvideo input.nv12
.\build\Release\pf-convert.exe 320 180 24 60 input.nv12 cpu.nv12 4
.\build-vk\Release\pf-convert.exe 320 180 24 60 input.nv12 gpu.nv12 4 .\build-vk\sad.spv
Get-FileHash cpu.nv12,gpu.nv12
ffplay -f rawvideo -pixel_format nv12 -video_size 320x180 -framerate 60 cpu.nv12
```

预期输入 24 帧，输出 60 帧，每个输出文件 5,184,000 字节。两次转换的 SHA-256 应当相同。没有 Vulkan SDK 可以只执行 CPU 转换。只加载由工程内着色器编译得到的 SPIR-V。

```text
pf-convert WIDTH HEIGHT SRC_FPS DST_FPS IN.nv12 OUT.nv12 [radius [sad.spv]]
```

- 输入和输出均为无头、无行填充、逐行扫描的 8-bit NV12，宽高为 2 到 8192 之间的偶数。
- 帧率使用整数或分数，例如 `24000/1001 60000/1001`。支持 1 到 16 倍。搜索半径范围 0 到 16 个亮度像素，默认 4。
- 输出覆盖整个输入时长，最后一帧保持到输入结束。切镜时保持前一帧到边界。输出采样时刻与原帧重合时直接复制该帧。
- Vulkan 仅加速运动搜索，仍有同步回读，CPU 执行遮挡启发式判断及画面合成。该路径优先保证结果可比，尚未优化速度。

### Linux 开发与回归

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Vulkan 测试还需要 Vulkan 开发文件、glslangValidator 和计算设备。Linux 可使用 Mesa lavapipe 做软件验证。构建时添加 `-DPF_VULKAN=ON -DPF_GPU_TESTS=ON`。

## 代码导航

| 入口 | 职责 |
| --- | --- |
| [核心接口](include/polaris/flow.hpp) | 采样时序、运动场契约、帧对生命周期 |
| [CPU 基线](src/flow.cpp) | 切镜检测、双向搜索、置信度和 NV12 合成 |
| [Vulkan 后端](src/vulkan.cpp) 与 [计算着色器](shaders/sad.comp) | 可对照的 GPU 运动估计 |
| [命令行](apps/convert.cpp) 与 [Windows 探针](apps/d3d11_probe.c) | 处理裸帧和查询 D3D11 能力 |
| [测试](tests) | 分数帧率、运动方向、边界、切镜、文件与 CPU/GPU 一致性 |
| [设计与验证计划](docs/design.md) | 已知限制、性能测量与后续集成 |

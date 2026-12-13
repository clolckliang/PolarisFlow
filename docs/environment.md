# Windows 开发环境基线

记录一次完整的 Windows 构建与验证环境，便于复现问题、比较性能。所有数字来自仓库 commit `363fef7`，不随上游文档变化。

[构建与使用](../README.md) · [算法设计](design.md) · [画质验证](validation.md) · [开发协作](../agent.md)

## 1. 工具链

| 项 | 验证过的版本 |
| --- | --- |
| OS | Windows 11 10.0.26200 |
| 编译器 | MSVC 19.51（Visual Studio 18.6 社区版，v14.51 工具集）+ Windows SDK 10.0.26100 |
| CMake | Visual Studio 自带的 4.2.3，生成器 `Visual Studio 18 2026` |
| Vulkan SDK | 1.4.363.1（`glslangValidator` 16.6、SPIRV-Tools v2026.4） |
| Python | 3.12 用于 `tools/`，3.13 由 CTest 使用 |
| FFmpeg | 8.1.1（含 ffplay） |
| 可选验证 | vapoursynth 82、vapoursynth-mvutensils 10、numpy、sk-video 1.1.10 |

[README](../README.md) 的 Windows 命令按 Visual Studio 2022 书写。装了更新版本时可换成对应生成器：

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
```

PATH 里较早的 CMake 可能不认识新生成器，此时用 Visual Studio 自带的 `cmake.exe`，或 `tools/run_tests.ps1` 自动挑选。

## 2. 构建配置

```powershell
# CPU
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release --parallel

# Vulkan + GPU 对照 + MPC-VR 适配器
cmake -S . -B build-vk -G "Visual Studio 18 2026" -A x64 `
  -DPF_VULKAN=ON -DPF_GPU_TESTS=ON -DPF_MPCVR=ON
cmake --build build-vk --config Release --parallel
```

两种配置均为 0 警告（`/W4 /permissive-`）。`PF_VULKAN` 需要先设 `VULKAN_SDK` 并让 `glslangValidator` 可执行；`PF_MPCVR` 需要初始化 `renderer/mpc-vr` 子模块。

## 3. 测试矩阵

CPU 构建：`core`、`benchmark-smoke`、`cli`、`metrics` 4/4 通过。
全量构建：上述四项加 `gpu-parity`、`edition-timing`、`edition-overlay`、`adapter-com`，8/8 通过。

`metrics` 需要 numpy，缺失时打印 `skip` 并以成功退出；它只校验指标函数本身，不读样片。

`sad` 与 `warp` 两段 SPIR-V 已通过 `spirv-val`；新增的 `merge.spv` 尚未单独跑 `spirv-val`，但其 dispatch 已由 `gpu-parity` 内的层级用例（测试自行设置 `POLARISFLOW_EXP_HIER=1`、`LIMIT=16`、`SCALES=2`）覆盖，需开启 `PF_GPU_TESTS`。`pf-ax-check PolarisFlow.ax --backend` 在已安装 x64 MPC-VR 后端、未注册本适配器的机器上报告 `Existing MPC-VR backend (no PTS probe)` 并通过。

CPU 与 Vulkan 输出逐字节一致，包括 1080p 的两个主模式、`24000/1001 → 60000/1001` 和 2×2 极小帧。1080p 输入及输出哈希与 [画质验证](validation.md) 第 3 节记录相同，说明 Windows/MSVC 与记录用的 Linux/GCC 构建结果一致。

## 4. 性能参考

`pf-bench` 1920×1080 合成平移，24 → 60，每源帧间隔预算 41.67 ms：

| 设备 | 模式 | pair p50 | synthesis p50 | interval p50 |
| --- | --- | ---: | ---: | ---: |
| 集成显卡 | balanced | 18.9 ms | 25.0 ms | 68.1 ms |
| 集成显卡 | pyramid | 50.9 ms | 28.2 ms | 106.9 ms |
| 独立显卡（笔记本） | balanced | 14.2 ms | 23.2 ms | 61.1 ms |
| 独立显卡（笔记本） | pyramid | 51.7 ms | 27.1 ms | 106.8 ms |

合成内核本身远快于预算：320×180 上 pair 约 0.5 ms、synthesis 约 0.7 ms。1080p 的开销集中在每间隔的传输、投影与栅栏等待，以及 pyramid 粗层搜索的 CPU 部分。这与[设计说明](design.md)中「先把投影和帧对留在显存」的判断一致。

v0.4 的 P0 改动后这些数字已过期：回读改用 HOST_CACHED staging、帧对常驻显存，balanced 1080p interval 降到 26.2 / 17.7 ms。见 [v0.4 计划](plan-v0.4.md)。

这些数据来自桌面 CPU 和笔记本 GPU，**不能**用于声明 RX 590 的实时能力。

## 5. 已知限制

- 未在 RX 590 上验证；上表设备名和驱动版本见提交记录，换机器需重测。
- `renderer/build-edition.ps1` 的可选 Edition 后端未构建：需要 MFC/ATL 和上游依赖下载。
- 未执行：Linux 侧 ASan/UBSan、Mesa lavapipe、PotPlayer 实播、4K 呈现、P010/HDR、外挂字幕。
- 部分受限环境（如沙箱或只读临时目录）下测试无法写入 `%TEMP%`。`tools/run_tests.ps1` 会把 CTest 的临时目录指到 `build-vk/.ctest-tmp` 以绕开该限制。

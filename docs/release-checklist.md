# 发布检查清单（M8）

在打 tag 或分发前逐项执行并记录结果。区分本机核显、软件 Vulkan 和真实 RX 590 数据。

## 1. 构建与测试

```powershell
cmake -S . -B build -G "Visual Studio 18 2026" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure

cmake -S . -B build-vk -G "Visual Studio 18 2026" -A x64 -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-vk --config Release --parallel
ctest --test-dir build-vk -C Release -V
```

- 期望 9/9 通过（core、benchmark-smoke、cli、filter-graph、filter-dll、filter-graph-io、filter-mpcvr、filter-renderer，以及启用 GPU 测试时的 gpu-parity）。
- 记录 `Vulkan:` 后的设备名；软件 Vulkan（lavapipe）结果不能当作 RX 590 实时性能。
- `gpu-parity` 默认不启用层级；若本次改动了 `merge.comp`，另跑一次 `POLARISFLOW_EXP_HIER=1` 的 CPU/Vulkan 对照。

## 2. 诊断输出

```powershell
.\build-vk\Release\pf-convert.exe --version   # 版本、vulkan、frc 构建特性
.\build-vk\Release\pf-bench.exe --version
.\build\Release\pf-probe.exe                  # 只读 D3D11 能力
```

播放侧检查 `%TEMP%\PolarisFlowFRC-play.log` 的 `start:` 行或滤镜属性页：backend、rate、size、stride、dropped。

## 3. 安装/卸载演练（不写注册表）

```powershell
.\tools\install_frc.ps1 -DryRun
.\tools\install_frc.ps1 -Register -DryRun
.\tools\install_frc.ps1 -Unregister -DryRun
.\tools\install_renderer.ps1 -DryRun
.\tools\install_renderer.ps1 -Uninstall -DryRun
```

- 真实注册/还原只在测试机执行，并记录 CLSID 指向的副本路径与 MPCVR 备份路径。
- 确认失败路径：错误 `-Path`、缺少导出、非管理员、CLSID 指向其他目录。

## 4. 文档

```powershell
python tools\check_links.py     # 期望 broken=0
git diff --check
```

核对 README、`docs/frc-quickstart.md`、`docs/validation.md`、`docs/roadmap.md` 的命令、文件名大小写与当前构建选项。

## 5. 画质与性能记录

- 四组样片（testsrc2 30/24、Big Buck Bunny、bikes）的 Y/UV/occ/flicker；
- 真实电影片段的留出帧结果（`tools/real_eval.py`）；
- 1080p `pf-bench --vulkan` 的 pair/synthesis/interval p50、p95 与 `above_41.67_ms`，注明 GPU、半径与环境开关；
- 未默认启用的实验开关必须在记录中列全。

## 6. 依赖与许可

- 按 [third-party.md](third-party.md) 核对依赖矩阵：Vulkan-Headers 仅构建期，FFmpeg/Python 只用于测试与样片；
- **仓库目前没有 `LICENSE`**：公开或分发前先由所有者决定许可证并添加；
- **GPL 边界**：`PolarisFlowRenderer.ax` 引用 MPC-VR-Edition 的 `AutoCadence.h`（GPL-3.0-or-later），分发时需附许可证文本与源码获取方式；`PolarisFlowFRC.ax` 不含该头文件；
- 样片、电影片段、`.ax`/`.exe`/`.spv` 与探针日志不入库；
- 若引入神经网络权重或第三方库，记录来源、版本、许可、硬件要求和无该依赖时的行为。

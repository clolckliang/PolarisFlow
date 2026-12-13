# 发布检查清单（M8）

在打 tag 或分发前逐项执行并记录结果。区分本机核显、软件 Vulkan 和真实 RX 590 数据。

## 0. 本次发布记录（v0.4.0）

- 标签：`v0.4.0`（发布提交 `8323159`，`origin/dev`）；
- Release：<https://github.com/clolckliang/PolarisFlow/releases/tag/v0.4.0>；
- 资产：`PolarisFlow-v0.4.0-win64.zip`，SHA256 `9e06e2ec0c47f924211ed604240a6ead1ede1151055f915de281f8d99bf2259b`（含 NOTICE 与 GPL 全文；以包内 `SHA256SUMS.txt` 为准）；
- 本机验证：Release 构建 + CTest **11/11**；`pf-convert --version` 为 0.4.0；面板自检通过；
- 未完成：AV-05 30 min 长播、RX 590 实机、OSD 截图/字幕/跨屏、AB-01、M7。
- 许可：根目录新增 `NOTICE.md`，渲染器包装必须随包分发 `third_party/mpc-vr-GPL-3.0.md`。

## 1. 构建与测试

```powershell
cmake -S . -B build-frc -G "Visual Studio 18 2026" -A x64 -DPF_FRC=ON -DPF_VULKAN=ON
cmake --build build-frc --config Release --parallel
ctest --test-dir build-frc -C Release --output-on-failure

cmake -S . -B build-vk -G "Visual Studio 18 2026" -A x64 -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-vk --config Release --parallel
ctest --test-dir build-vk -C Release -V
```

- 当前 `build-frc` Release 为 **11/11**（含 `panel-selftest`、`panel-window-selftest`）；GPU 专项测试以实际输出为准。
- 记录 `Vulkan:` 后的设备名；软件 Vulkan（lavapipe）结果不能当作 RX 590 实时性能。
- `gpu-parity` 内含层级用例（测试自行设置 `EXP_HIER=1`），会 dispatch `merge.comp`，无需手工加环境变量。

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

核对 README、`docs/README.md` 索引、`docs/frc-quickstart.md`、`docs/validation.md`、`docs/roadmap.md` 的命令、文件名大小写与当前构建选项。

## 5. 画质与性能记录

- 四组样片（testsrc2 30/24、Big Buck Bunny、bikes）的 Y/UV/occ/flicker；
- 真实电影片段的留出帧结果（`tools/real_eval.py`）；
- 1080p `pf-bench --vulkan` 的 pair/synthesis/interval p50、p95 与 `above_41.67_ms`，注明 GPU、半径与环境开关；
- 未默认启用的实验开关必须在记录中列全。

## 6. 依赖与许可

- 按 [third-party.md](third-party.md) 核对依赖矩阵：Vulkan-Headers 仅构建期，FFmpeg/Python 只用于测试与样片；
- 自有代码采用 [Apache-2.0](../LICENSE)。检查发布包是否包含根目录的 `LICENSE` 和 [NOTICE.md](../NOTICE.md)，并保留第三方组件的适用声明。
- 旧版 `PolarisFlow.ax` 引用 MPC-VR-Edition 的 `AutoCadence.h`（GPL-3.0-or-later）。渲染器包保留 [GPL-3.0 全文](../third_party/mpc-vr-GPL-3.0.md)，核对具体版本、所含组件与对应源码获取方式。区分 `renderer/frc` 的 `PolarisFlowRenderer.ax`、`PolarisFlowFRC.ax` 和旧版适配器。
- 样片、电影片段、`.ax`/`.exe`/`.spv` 与探针日志不入库；
- 若引入神经网络权重或第三方库，记录来源、版本、许可、硬件要求和无该依赖时的行为。

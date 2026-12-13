# NOTICE · 许可与第三方声明

## 项目代码

Copyright 2026 PolarisFlow contributors

除另有标注外，PolarisFlow 的自有代码和文档采用 [Apache License 2.0](LICENSE)（SPDX `Apache-2.0`）。独立插帧滤镜、运动估计核心和命令行工具可在遵守该许可的前提下用于开源或闭源项目。分发时请附上许可证和适用的声明，保留署名及相关通知，修改过的文件应标明改动。

第三方代码、子模块及已有单独许可声明的文件遵循各自的条款。例如，`renderer/build-edition.ps1` 保留 `GPL-3.0-or-later` 标记。

## 二进制与 GPL 边界

| 产物 | 许可状态 |
| --- | --- |
| `PolarisFlowFRC.ax` | 只包含本仓库自有代码与系统头文件，不引用 MPC-VR-Edition 的 GPL 头文件 |
| `PolarisFlow.ax`（旧版适配器） | 通过 `renderer/host.cpp`、`probe.hpp`、`cadence.hpp` 引用上游 `AutoCadence.h`，组合程序按 GPL-3.0-or-later 分发 |
| `PolarisFlowRenderer.ax`（FRC 渲染器） | 当前 `renderer/frc` 构建与旧版适配器分开。保留 v0.4.0 已发布包随附的 GPL 声明，按具体版本核对再分发要求 |
| `pf-*.exe` | 本仓库自有代码；运行期依赖系统库与用户环境（FFmpeg/LAV/MPC-VR 等） |

分发包含上游 GPL 代码的组合程序时，请保留 Apache-2.0 声明，按 GPL-3.0-or-later 分发组合程序，并提供对应版本的完整源码、所需构建脚本和对上游的修改。

- 许可证全文：[third_party/mpc-vr-GPL-3.0.md](third_party/mpc-vr-GPL-3.0.md)；
- 对应源码：<https://github.com/clolckliang/PolarisFlow>（含 `renderer/mpc-vr` 子模块，MPC-VR-Edition 版本 `v0.3.1`，提交 `240ad482f538b2ccaf4917d70d17c11f99c58f89`）；
- 本软件按“无担保”提供，不附带任何明示或暗示担保。

独立的 `PolarisFlowFRC.ax` 不引用上述 GPL 头文件，其自有代码适用 Apache-2.0。播放器、MPC-VR 和 LAV 等组件保留各自许可。

## 第三方依赖

完整依赖矩阵、版本与使用位置见 [docs/third-party.md](docs/third-party.md)。发布包中的 `NOTICE.md` 与 `third_party/mpc-vr-GPL-3.0.md` 必须随 `PolarisFlowRenderer.ax` 一起分发。

## 数据与隐私

诊断导出、实例握手与预设文件不包含个人路径、片名或影音内容；配置保存在 `%LOCALAPPDATA%\PolarisFlow`，由用户本地控制。

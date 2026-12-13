# NOTICE · 许可与第三方声明

## 项目代码

PolarisFlow 仓库当前**未声明开源许可证**（私有项目，GitHub `clolckliang/PolarisFlow`）。在项目所有者选择并添加许可证之前，不得把本仓库代码当作开源项目再分发。

## 二进制与 GPL 边界

| 产物 | 许可状态 |
| --- | --- |
| `PolarisFlowFRC.ax` | 只包含本仓库自有代码与系统头文件，不引用 MPC-VR-Edition 的 GPL 头文件 |
| `PolarisFlowRenderer.ax` | 通过 `renderer/cadence.hpp` / `renderer/host.cpp` 引用 MPC-VR-Edition 的 `Source/Mfg/AutoCadence.h`，属于 **GPL-3.0-or-later 派生作品** |
| `pf-*.exe` | 本仓库自有代码；运行期依赖系统库与用户环境（FFmpeg/LAV/MPC-VR 等） |

`PolarisFlowRenderer.ax` 的再分发必须同时满足 GPL-3.0-or-later：

- 许可证全文：[third_party/mpc-vr-GPL-3.0.md](third_party/mpc-vr-GPL-3.0.md)；
- 对应源码：<https://github.com/clolckliang/PolarisFlow>（含 `renderer/mpc-vr` 子模块，MPC-VR-Edition 版本 `v0.3.1`，提交 `240ad482f538b2ccaf4917d70d17c11f99c58f89`）；
- 本软件按“无担保”提供，不附带任何明示或暗示担保。

如果只分发 `PolarisFlowFRC.ax`（独立滤镜），不包含上述 GPL 头文件的派生代码；但仍需遵守其运行环境（播放器、MPC-VR、LAV 等）各自的许可。

## 第三方依赖

完整依赖矩阵、版本与使用位置见 [docs/third-party.md](docs/third-party.md)。发布包中的 `NOTICE.md` 与 `third_party/mpc-vr-GPL-3.0.md` 必须随 `PolarisFlowRenderer.ax` 一起分发。

## 数据与隐私

诊断导出、实例握手与预设文件不包含个人路径、片名或影音内容；配置保存在 `%LOCALAPPDATA%\PolarisFlow`，由用户本地控制。

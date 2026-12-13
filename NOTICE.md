# PolarisFlow 许可与第三方声明

Copyright 2026 PolarisFlow contributors

除另有标注外，PolarisFlow 的自有代码和文档采用 [Apache License 2.0](LICENSE)（SPDX `Apache-2.0`）。独立插帧滤镜、运动估计核心和命令行工具可在遵守该许可的前提下用于开源或闭源项目。分发时请附上许可证和适用的声明，保留署名及相关通知，修改过的文件应标明改动。

第三方代码、子模块及已有单独许可声明的文件遵循各自的条款。例如，`renderer/build-edition.ps1` 保留 `GPL-3.0-or-later` 标记。

## 可选 MPC-VR 适配器

独立的 `PolarisFlowFRC.ax` 不引用 MPC-VR-Edition 的 `AutoCadence.h`。构建独立滤镜时无需初始化 MPC-VR 子模块。

启用 `PF_MPCVR` 后，旧版渲染器适配器 `PolarisFlow.ax` 通过 `renderer/probe.hpp` 和 `renderer/cadence.hpp` 引用 [MPC-VR-Edition v0.3.1 的 AutoCadence.h](https://github.com/kannagi0303/MPC-VR-Edition/blob/240ad482f538b2ccaf4917d70d17c11f99c58f89/Source/Mfg/AutoCadence.h)。该头文件采用 `GPL-3.0-or-later`。

分发包含该 GPL 代码的组合程序时，按 GPL 要求分发组合程序，附上 [GPL 第三版全文](third_party/mpc-vr-GPL-3.0.md)，并按所采用的分发方式提供对应版本的完整源码和构建脚本。保留其中 Apache-2.0 代码的许可证与适用声明。发布时应指明 [PolarisFlow](https://github.com/clolckliang/PolarisFlow) 的具体提交和子模块版本，包含对上游所做的修改。

播放器、显卡驱动、系统 SDK 和外部测试工具各自的许可保持不变。

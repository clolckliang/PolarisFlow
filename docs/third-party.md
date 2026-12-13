# 第三方依赖与许可证

本文件记录仓库当前的依赖事实，便于发布前审查；不构成法律意见。

## 仓库许可状态

- 自有代码采用 [Apache-2.0](../LICENSE)。单独标注的文件、子模块和其他第三方代码保留各自许可。组合分发要求见 [NOTICE.md](../NOTICE.md)。
- 自有代码范围：`src/`、`include/`、`apps/`、`shaders/`、`renderer/frc/`、`tests/`、`tools/`（不含子模块与生成物）。

## 二进制与运行时依赖

| 组件 | 使用位置 | 许可 | 是否随仓库分发 |
| --- | --- | --- | --- |
| 自有代码 | 核心库、CLI、FRC 滤镜、测试 | Apache-2.0 | 源码在仓库；`.ax`/`.exe` 不入库 |
| MPC-VR-Edition 子模块 | `renderer/mpc-vr`（可选离线构建） | GPL-3.0-or-later | 子模块指针在库，内容按需拉取 |
| `Source/Mfg/AutoCadence.h` | `renderer/host.cpp`、`renderer/cadence.hpp` 引用 | GPL-3.0-or-later | 随子模块获取，旧版 `PolarisFlow.ax` 适配器使用 |
| DirectShow / Windows SDK 头 | FRC 滤镜、渲染器 | Microsoft SDK 条款 | 否（构建期） |
| Vulkan-Headers | `pf-convert`/`pf-bench`/渲染器 | Apache-2.0（头文件） | 否（构建期）；运行期使用系统 Vulkan loader/驱动 |

**GPL 边界**：`PolarisFlowFRC.ax` 只包含自有代码与系统头文件（`renderer/frc/` 不引用 `AutoCadence.h`）；旧版 `PolarisFlow.ax` 适配器通过 `host.cpp` 和 `cadence.hpp` 引用 MPC-VR-Edition 的 GPL 头文件。`PolarisFlowRenderer.ax` 是独立构建目标。保留已发布包的 GPL 声明，按实际包含的代码核对对应版本。渲染器发布包应包含 [Apache-2.0](../LICENSE)、[NOTICE.md](../NOTICE.md) 与 [GPL-3.0 全文](../third_party/mpc-vr-GPL-3.0.md)，并说明源码获取方式。

## 开发/测试工具（不随二进制分发）

| 依赖 | 用途 | 许可 |
| --- | --- | --- |
| FFmpeg / FFplay | 生成样片、`tools/compare_mvu.py`、`tools/real_eval.py` | 取决于用户安装的构建（LGPL-2.1+ 或 GPL） |
| Python 3 + numpy | 画质/真实素材评估脚本 | Python-2.0；numpy BSD-3-Clause |
| scikit-video 示例数据 | `build-samples/` 本地样片 | 仅本地，不入库 |
| MVUtensils 参考源码 | `build-ref/` 研究对照 | 仅本地，不入库 |

## 未来依赖（M6 门控网络）

尚未引入神经网络权重或推理库。引入时必须记录：来源 URL、版本/哈希、许可证、硬件要求、失败时的回退行为，并由项目所有者确认后再进入仓库或安装包。

## 发布注意

- 不要提交 `.ax`、`.exe`、`.spv`、`.nv12`、电影片段或本机探针日志；`.gitignore` 已覆盖常见生成物。
- 发布 `PolarisFlowRenderer.ax` 需附带 GPL-3.0-or-later 文本与对应源码获取方式；发布 `PolarisFlowFRC.ax` 时附上 Apache-2.0 全文与适用声明。
- 若将来引入 KrigBilateral、ONNX Runtime 或模型权重，在 [release-checklist](release-checklist.md) 第 6 节补一行来源与许可。

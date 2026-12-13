# M6 神经融合决策包（RFC）

状态：**仅决策材料，未引入任何权重或运行期依赖**。本文件用于 G3 决策门：纯算法是否已到天花板、神经融合能否过门槛。

## 1. 背景与证据

- 纯算法安全上限：bikes 27.615 dB（层级两层=pyramid），bikes 目标 27.9 未达成；宽粗层 28.5 在真实素材上退化（[validation](validation.md) §5.8）。
- 后处理类改进（遮挡软权重、运动场中值、时间一致性代价、四分之一像素）均无稳定收益，且已回退（§5.4/§5.10/§5.12）。
- 1080p 层级配置 interval p95 38.9 ms，绝对预算达标、20% 余量需异步/零拷贝（§5.9）。M6 若占满剩余预算，会与 4K/字幕余量冲突。

## 2. 候选模型与许可（初步核实，最终以引入时锁定版本为准）

| 模型 | 许可 | 备注 |
| --- | --- | --- |
| RIFE（Practical-RIFE / ECCV2022-RIFE） | MIT，© Megvii | 权重镜像标注 MIT；全分辨率推理，1080p 远超 2 ms |
| IFRNet（CVPR 2022） | MIT | 有轻量变体，需核实官方权重发布页 |
| FILM（Google） | Apache-2.0 | 面向大运动/高分辨率，推理较重 |
| SepConv | 镜像标注 MIT，上游待核实 | 轻量但画质弱于 RIFE/IFRNet |
| DAIN | 仓库 MIT | 依赖深度与光流预训练权重，条款需逐项核对 |

来源：[RIFE 权重镜像](https://huggingface.co/TensorForger/RIFE-safetensors/commit/3cf1416af55c87254594abdc903cb71a93e6470d)、[IFRNet 镜像说明](https://huggingface.co/AbrahamPJ/nightmare-ifrnet/blob/main/README.md)、[FILM 许可](https://github.com/google-research/frame-interpolation/blob/main/LICENSE)、[DAIN 仓库](https://github.com/PeterZhouSZ/DAIN/commit/67562c6972966c5e911f15d798576faec4bc256c)、[Comfy-Org 许可汇总](https://huggingface.co/Comfy-Org/Frame-Interpolation/commit/308e00f486ec04d5b1d63bfd638980c23e7d0b8e)。

结论：候选权重许可总体可用（MIT/Apache），但**数据集与预训练依赖条款仍需逐项核对**；权重体积、推理库与运行时许可必须在引入时写入 [third-party](third-party.md) 并获所有者批准。

## 3. 性能可行性（估算，需实测）

路线图要求 ≤2 ms/帧。以 480×270（约 13 万像素）小网络为例：

- 3 层 32 通道 3×3 卷积约 129,600 × 32 × 32 × 9 ≈ 1.2 G MAC/层，3 层约 3.6 G MAC ≈ 7.2 GFLOP；
- RX 590 FP32 约 6.2 TFLOPS，理论 1.2 ms；按 30% 利用率约 4 ms，**超预算**；
- 若只对低置信度区域（10% 像素）推理：约 0.7 GFLOP，RX 590 约 0.1–0.4 ms，iGPU 约 1–3 ms，才有希望；
- 全帧 RIFE/IFRNet 1080p 推理不可能满足 2 ms，M6 必须**门控 + 低分辨率 + 局部推理**，或只做离线对照。

## 4. 推荐的最小评估路径（不动主构建）

1. **离线 oracle**：在开发机用 PyTorch/ONNX 跑 RIFE v4.25 或 IFRNet-S，对四组样片 + 真实素材的留出帧打分，得到“神经方法上限”的 Y/UV/flicker 与每帧耗时（含权重版本、设备名）。这一步只进实验环境，不入库、不影响 CTest。
2. **门控分析**：用现有 `Motion.sad`/cycle/trust 统计低置信度像素占比；若 >20%，局部推理也难过预算，M6 直接否决。
3. **运行期原型**（仅在第 1、2 步达标后）：Vulkan compute 推理小网络或经批准的轻量推理库；必须默认关闭、`POLARISFLOW_EXP_` 门控，并与 CPU 参考实现定义容差（浮点推理无法逐字节 parity）。
4. **验收**：四组样片与真实素材不退化，稳定 +0.3 dB 或消除可见伪影；RX 590 上 ≤2 ms/帧；无网络时字节级回退到现有路径。

## 5. 风险

- 权重与训练数据许可（尤其衍生权重、非商业条款）；
- 推理库/模型体积与安装包大小、GPU 驱动兼容性；
- 数值不确定性：GPU 推理与 CPU 参考无法逐字节一致，需要容差标准与回归策略；
- 若门控比例高，2 ms 门槛无法达成，投入将打水漂；
- 与 M3 零拷贝/4K 余量的预算竞争。

## 6. 需要所有者决定

- **A（推荐，若暂不投入）**：M6 暂缓，保持纯算法基线；等 RX 590 实机数据与 M3 余量明确后再评估。
- **B（低风险）**：批准“离线 oracle 评估”只用于开发环境（PyTorch/ONNX 不入库、不参与构建），产出报告后再决定是否进入运行期。
- **C**：直接批准某个模型/推理库进入运行期（需指定模型、权重版本、许可、依赖与目标硬件）。

选择 B 时，我会先跑第 4 节的第 1、2 步并给出量化结论；在获得明确许可前不会增加任何依赖或权重。

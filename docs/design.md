# 运动估计与渲染器边界

## v0.3 的取舍

每对帧只估计一次运动场，重复使用到下一帧。24 → 60 的输出相位循环为 0、0.4、0.8、0.2、0.6。因此仅验证中点会漏掉所有需要生成的时间位置。Cadence 用整数余数计算时序。原始时刻、相同帧、片尾和切镜绕过合成。切镜仍使用 32 桶亮度直方图，总变差距离超过 0.65 时保持左帧，闪光与同直方图硬切仍可能误判。

| 参考 | 在本项目中的决定 |
| --- | --- |
| [MVUtensils](https://github.com/myrsloik/mvutensils/tree/858d6c9909fc5f6c1c53ffb7189e7ffaf177032a) | 将半像素细化和重叠块分开测试。保留外部 FlowFPS 对照，播放器不依赖 VapourSynth |
| [AMD FidelityFX Optical Flow](https://gpuopen.com/manuals/fidelityfx_sdk/techniques/optical-flow/) | 用亮度金字塔提出大位移候选，回到原始分辨率检查残差。未链接 FidelityFX SDK |
| [mpv 时间重采样](https://mpv.io/manual/master/#options-interpolation) 与 [akFace 配置](https://github.com/akFace/mpv.config/blob/82e8a54b320402709d2da62c109ce439b715e2fe/src/common/scripts/interp_switch.lua) | 设置廉价的线性时间混合基线。未复现 mpv 的具体滤波核，也未引入它的超分着色器 |
| [ICLR 2026 RDVFI](https://proceedings.iclr.cc/paper_files/paper/2026/hash/1a1f7aeb1f9bd9052cfd11181430b806-Abstract-Conference.html) | 任意时间轨迹值得单独验证。当前只有两帧线性运动假设，尚未引入多帧高阶轨迹、扩散模型或权重 |

## 从两个端点估算目标时刻

- Pair 借用匹配器和两个连续的逐行 NV12 帧。原始画面不做锐化、降噪或放大。先在源分辨率验证插帧，再把缩放留给 MPC-VR。
- 正反方向均以 8×8 块搜索，边缘使用实际面积。每个块比较整数候选，在最佳整数点及原点周围进一步比较半像素候选，避免重复纹理把细化引向远处。完全匹配的整数点直接保留。比较顺序为 SAD、位移平方、dy、dx。
- pyramid 保留原分辨率半径 4 的搜索。按需对 2×2 亮度求均值，补齐到偶数尺寸，在半宽和四分之一宽上以 4 像素步长提出候选。粗层向量先换算到原分辨率，对每个细块最多检查每层附近四个候选。仅在原始分辨率 SAD 下降且边界合法时更新。此处增加了位移范围和计算量。
- 两个方向的位移按时间投影至中间网格。权重考虑时间距离、往返位移误差和每像素残差。平均残差超过 32 且往返 L1 误差超过 2 像素时丢弃该假设。仅依靠一致性和残差近似遮挡，尚无显式遮挡分割。
- CPU 和 GLSL 共享 [warp.inc](../shaders/warp.inc)。以 12 位小数表示合成相位，8 位小数表示采样坐标。按空间权重和置信度插值，反向读取两端画面，UV 位移减半且通道独立。对齐后差异增大时降低运动补偿权重。运动估计可能在薄线、遮挡和亮度突变处失效。

## Vulkan 和播放器

每个搜索工作组用 64 个线程缓存源块和搜索区域，分摊候选位置，在 Z 维一次提交正反两个方向。每个亮度样本占 1 字节，程序复用描述符、命令缓冲和栅栏。三段 SPIR-V（搜索 sad、合成 warp、粗层 merge）随构建内嵌，旧版外部着色器布局不兼容。一个匹配器串行使用。

帧对在估计时写入 device-local 缓冲，并常驻到本帧对的最后一次合成；合成只上传投影场、只回读一帧，上传与回读各用独立 staging。回读必须落在 HOST_CACHED 内存：从 write-combined 映射逐字节读取会把 1080p 单帧回读拖到二十毫秒量级，这是 v0.4 之前的主要瓶颈。每次提交仍等待栅栏。

CPU 仍处理金字塔缩小、相位投影，以及后端不支持单次提交时的粗层复核回退；Vulkan 路径把粗层搜索与 merge 放进同一条 command buffer。下一阶段应验证同一适配器上的 D3D11 共享纹理、同步、解码表面寿命、跳转和设备重建，并继续减少每帧回读。实机耗时需要按 [验证方法](validation.md) 单独测量。

[DirectShow 适配器](mpcvr.md) 仍只观察时间，不注入生成帧。未来评估 CfL、KrigBilateral、RAVU 或 CNN 时，应固定同一批插帧输出，分别对比色边、纹理和 4K 呈现时间。原生 4K、高位深、HDR 和外挂字幕还需单独验证。

# PolarisFlow 验证记录

## v0.4 流处理和播放器接入

Linux Release 的纯 CPU 构建通过 4 项测试。ASan 和 UBSan 构建也通过 4 项，未启用泄漏检查。开启 Vulkan、GPU 测试和 MPC-VR 选项后通过 8 项，设备为软件 Vulkan llvmpipe（LLVM 19.1.7）。两个 SPIR-V 均通过 spirv-val。覆盖 24 和 24000/1001 的时序、变帧率、切镜保持、取消、片尾、后端失效和不同的 NV12 行跨度。

独立复核 64×32 的两张灰度样本，起点为 0 和 416667，结束于 833333，单位为 100 ns。输入 Y 值 40 和 46。在流核心中，blend 和软件 Vulkan balanced 均输出 5 张，起点为 0、166667、333333、500000、666667，Y 值为 40、42、45、46、46。

Windows x64 的 CPU 和 Vulkan 滤镜及检查程序已交叉编译。尚未运行 Windows COM 测试、原版 MPC-VR 连接和 PotPlayer 实播。按[实机步骤](playback.md)分别记录各项结果。以下 v0.3 画质数据仅供离线算法对照。

## v0.3 离线结果

[构建与使用](../README.md) · [算法设计](design.md) · [完整测量输出](results-v03.txt) · [v0.2 历史记录](https://github.com/clolckliang/PolarisFlow/blob/7a1730c941941429584d9e1d42c3e18ec546985c/docs/validation.md)

## 1. 只在留出帧评分

下表为亮度 PSNR，单位 dB，越高越好。固定 320×180 逐行 NV12。旧版用 reference，线性混合用 blend，默认模式为 balanced。pyramid 的原分辨率位移上限为 16，其他 PolarisFlow 模式为 4。因此表内比较的是不同配置的最终效果，未控制搜索范围或算力相等。MVU 列固定用 MVUtensils 10 的 8×8 块、重叠 4、pel=2、AnalyseMany radius=1、FlowFPS extramask=True 和 blend=True。该 radius 指时间范围。

| 样片与帧率 | 留出帧 | 旧版 | 线性混合 | balanced | overlap | dense | pyramid | MVU |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| testsrc2 30→60 | 30 | 29.831 | 31.001 | 30.902 | 30.705 | 30.711 | 30.906 | 31.232 |
| testsrc2 24→60 | 48 | 30.973 | 30.951 | 31.690 | 31.586 | 31.588 | 31.661 | 31.199 |
| Big Buck Bunny 12.5→25 | 30 | 33.193 | 31.986 | 33.349 | 33.464 | 33.297 | 35.346 | 34.689 |
| bikes 12.5→25 | 30 | 26.777 | 26.577 | 26.937 | 26.948 | 26.944 | 27.615 | 28.354 |

- 默认模式在四组样片上都超过旧版。重叠搜索没有稳定收益。pyramid 在动画片段上提高明显，在 bikes 上仍落后于 MVU 约 0.74 dB。30→60 合成片上，默认模式的亮度略低于线性混合，但 UV 更高。分数无法概括局部重影、时间稳定性和影片观感。
- 30→60 和 12.5→25 取前 61 帧中 31 个偶数位置作为输入。24→60 从 121 帧 120p 参考序列每 5 帧抽一次作为输入，每 2 帧抽一次作为 60p 目标。排除 13 个与原始时刻重合的位置。各组均排除末尾额外保持帧。
- 检查重合位置的 Y、U、V 完整内容。将其余位置统一累计平方误差，按峰值 255 分别计算 Y 和交错 UV 的 PSNR。两段视频通过等比例缩放后居中补边，评分包含补边。不要跨样片比较绝对值。样片也参与过开发调试，独立电影长片验证仍待进行。

## 2. 复现

在 Linux x86-64、GCC 14.2 Release、FFmpeg 7.1.6、Python 3.12 上执行。准备好 README 中的 Vulkan 构建。以下可选依赖只服务离线评估。scikit-video 包只提供本地样片，未在仓库内分发视频。

```sh
python -m pip install numpy==2.3.5 vapoursynth==82 vapoursynth-mvutensils==10
python -m pip install --no-deps --target build-samples sk-video==1.1.10
python tools/compare_mvu.py build-vk/pf-convert --vulkan --samples build-samples/skvideo/datasets/data
```

Windows 使用 build-vk/Release/pf-convert.exe。仅比较 CPU 时去掉 --vulkan。去掉 --samples 和后面的目录仅运行两组合成样片。加 --no-mvu 可跳过 VapourSynth，仍需 NumPy 和 FFmpeg。先核对 [输入哈希](results-v03.txt)。同一构建下，--vulkan 会逐字节检查所有支持 GPU 的模式，任一帧不同即失败。

## 3. 回归与后端

- 默认 CPU 构建通过 core、benchmark-smoke、cli。启用 PF_VULKAN、PF_GPU_TESTS 和 PF_MPCVR 后另外通过 gpu-parity、edition-timing、edition-overlay。Windows 专属 adapter-com 未在本环境运行。两段着色器均通过 spirv-val。CPU 的 ASan 和 UBSan 测试通过。运行环境不支持 LeakSanitizer，已关闭泄漏扫描。
- 覆盖分数调度、正负半像素、12 像素平移、不可整除的边缘、极小帧、随机色度、零半径、切镜和端点保护、跨尺寸复用、旧参数报错和文件保护。
- 软件 Vulkan 使用 Mesa lavapipe，设备名 llvmpipe (LLVM 19.1.7, 256 bits)。上述四组评估通过 CPU 与软件 Vulkan 全帧对照。另用 FFmpeg testsrc2 1920×1080 24p 的前 3 帧转换到 60p，输出 8 帧，两种主模式分别与 CPU 完全一致。

| 1080p 文件 | SHA-256 |
| --- | --- |
| 输入 | `5c303302069e9c843512eec34d2b84128cf170291467c93c0e97f5224ae30055` |
| balanced | `780deb21758788db0a2e5f94aa71a9e362ed33b2984212645866821643874031` |
| pyramid | `d47dfd544efec2daaaf2b2988d7238328b3009288b5a1a51c25fa01a283c1cab` |

## 4. RX 590 记录方法

用 pf-tests --vulkan 验证硬件结果，再用 pf-bench --vulkan 跑 1080p 合成平移。记录设备名、Windows 版本、驱动、刷新率和提交号。程序在预热两个源间隔后，分别测量 48 次帧对准备、96 次非原帧合成和 48 个完整源间隔。P95 使用最近秩。P99 在小样本下接近或等于最大观测值。

interval 覆盖一次帧对准备和本间隔所需的生成帧。above_41.67_ms 是计算时间超过 1/24 秒的次数。该计数不等于播放器丢帧。实际播放还需记录 16.67 ms 显示节奏、4K 缩放、解码、传输、字幕、音画偏移、跳转恢复和掉帧数。目前没有 RX 590 实测数据。

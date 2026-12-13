# PolarisFlow v0.3 验证记录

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

- 默认 CPU 构建通过 core、benchmark-smoke、cli。启用 PF_VULKAN、PF_GPU_TESTS 和 PF_MPCVR 后另外通过 gpu-parity、edition-timing、edition-overlay。Windows 专属 adapter-com 未在本环境运行。`sad`/`warp` 两段着色器通过 `spirv-val`；`gpu-parity` 新增了 128×64 的层级用例（测试内设置 `EXP_HIER=1`/`LIMIT=16`，分别跑 `SCALES=2` 与 `SCALES=4`），覆盖 `merge.comp` 的单次与连续两次 dispatch；`merge` 的 `spirv-val` 仍待补。CPU 的 ASan 和 UBSan 测试通过。运行环境不支持 LeakSanitizer，已关闭泄漏扫描。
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

## 5. 时序与运动区域指标

PSNR 表看不出两类播放时最容易注意到的差异：运动边界上的错误，和连续帧之间的闪烁。两项指标由 [tools/metrics.py](../tools/metrics.py) 计算，`compare_mvu.py` 会一并输出。

- **运动区 PSNR（occ）**：用源帧对逐像素差大于 16 的像素作为代理掩码，只在这些位置累计平方误差。它不是遮挡分割真值，只表示「这里正在动，插帧的取舍会体现在这里」。
- **时序比（flicker）**：生成序列相邻帧的平均绝对差除以参考序列相邻帧的平均绝对差。小于 1 表示比参考更平滑，大于 1 表示更抖。`hold` 恒为 0，可作为该指标是否接反的合理性检查。

复现（两组合成样片，无需外部视频）：

```powershell
python tools/compare_mvu.py build-vk/Release/pf-convert.exe --vulkan --no-mvu
```

320×180 合成样片的亮度指标：

| 方案 | 30→60 全帧 | 30→60 运动区 | 30→60 时序比 | 24→60 全帧 | 24→60 运动区 | 24→60 时序比 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| hold | 28.707 | 15.165 | 0.000 | 28.196 | 15.320 | 0.477 |
| reference | 29.831 | 17.163 | 0.984 | 30.973 | 19.166 | 0.890 |
| blend | 31.001 | 17.979 | 0.798 | 30.951 | 18.649 | 0.759 |
| balanced | 30.902 | 17.769 | 0.832 | 31.690 | 19.539 | 0.781 |
| overlap | 30.705 | 17.511 | 0.837 | 31.586 | 19.396 | 0.786 |
| dense | 30.711 | 17.515 | 0.833 | 31.588 | 19.401 | 0.783 |
| pyramid | 30.906 | 17.778 | 0.833 | 31.661 | 19.523 | 0.784 |

读法：

- 运动区普遍比全帧低 10 dB 以上，误差确实集中在那里，后续遮挡处理应直接看这一列。
- 30→60 上线性混合在运动区仍高于 balanced（17.979 对 17.769），与全帧结论一致；24→60 上 balanced 反超（19.539 对 18.649）。
- 所有模式的时序比都小于 1，说明当前算法比参考序列更平滑。这不等于观感更好——过平滑会表现为运动拖影，需要实播和真实片源判断。
- 这些数字只覆盖两组合成样片，不构成对电影素材的结论。

### 5.1 四组样片的运动区与时序

装上 sk-video 后可复现完整四组（`bikes.mp4` 0.5 MB、`bigbuckbunny.mp4` 1.0 MB，本地生成，不入库）：

```powershell
python -m pip install --no-deps --target build-samples sk-video==1.1.10
$env:PYTHONPATH = "$PWD/build-samples"
python -c "import skvideo.datasets as d; d.bikes(); d.bigbuckbunny()"
python tools/compare_mvu.py build-vk/Release/pf-convert.exe --vulkan --samples build-samples/skvideo/datasets/data
```

运动区 PSNR（occ）与时序比，取三个代表方案：

| 样片与帧率 | balanced occ / 时序比 | pyramid occ / 时序比 | MVU 2/4 occ / 时序比 |
| --- | ---: | ---: | ---: |
| testsrc2 30→60 | 17.769 / 0.832 | 17.778 / 0.833 | 18.324 / 0.916 |
| testsrc2 24→60 | 19.539 / 0.781 | 19.523 / 0.784 | 19.067 / 0.980 |
| Big Buck Bunny 12.5→25 | 23.086 / 0.948 | 25.568 / 0.978 | 25.287 / 1.431 |
| bikes 12.5→25 | 17.707 / 1.088 | 18.416 / 1.111 | 19.113 / 1.219 |

读法：

- 运动区的排序基本跟随全帧：pyramid 在动画与实拍上最好，24→60 上 balanced 仍领先 MVU。
- bikes 上 MVU 的运动区领先 pyramid 0.70 dB，全帧领先 0.74 dB，两者同量级。因此 bikes 的差距不能只归因于遮挡；搜索与细化本身同样落后，G2 需要分别验证这两项再决定 M5 的重点。
- 时序比在 BBB 与 bikes 上 MVU 明显高于 1（1.43 / 1.22），我们接近 1。哪个更好需要主观对照，指标本身不判断方向。

### 5.2 未采用的实验：4 像素网格金字塔


把金字塔搜索的细网格从 8 像素改成 4 像素（名义 `pyramid4`）在四组样片上全部退化：30→60 30.785（对照 30.906）、24→60 31.551（31.661）、Big Buck Bunny 33.652（35.346）、bikes 26.899（27.615）。实验同时暴露并修复了 `merge` 硬编码 8 像素步长的问题；修复后 8 像素路径的输出哈希不变，4 像素路径仍全面落后，因此没有保留该模式。结论：在当前合成核与投影方式下，加密细网格不带来收益，后续画质工作应转向搜索质量与遮挡置信度，而不是采样密度。

### 5.3 搜索半径与 bikes 差距（G2 证据）

固定 `balanced`、只改搜索半径（半像素单位），bikes 与 1080p Vulkan 合成平移的代价：

| radius | bikes Y | bikes occ | interval p50 / p95 | above 41.67 ms |
| ---: | ---: | ---: | ---: | ---: |
| 4 | 26.937 | 17.707 | 24.2 / 28.3 ms | 0/48 |
| 6 | 27.020 | 17.795 | 29.7 / 33.1 ms | 0/48 |
| 8 | 27.130 | 17.915 | 31.5 / 36.5 ms | 0/48 |
| 12 | 27.464 | 18.260 | 42.7 / 44.6 ms | 37/48 |
| 16（pyramid） | 27.615 | 18.416 | ≈40 / 60 ms | ≈17/48 |

四组样片 `balanced` radius 6 对 4：testsrc2 30→60 30.902→30.910、24→60 31.690→31.668、Big Buck Bunny 33.349→**34.127**（+0.78）、bikes 26.937→27.020（+0.08）。

读法：半径 4→16 能拿回约 0.7 dB 中的大部分，说明 bikes 与 MVU 的差距有相当一部分来自**搜索范围**而不只是遮挡；半径 12 起超出 41.67 ms 预算。滤镜默认取 **6**（`POLARISFLOW_FRC_RADIUS=1..16` 可覆盖），1080p p95 33.1 ms 保留约 20% 余量；剩余约 0.6–0.7 dB 仍需遮挡/细化，属于 M5 后续工作。

复现（不需要 MVU）：

```powershell
python tools/compare_mvu.py build-vk/Release/pf-convert.exe --no-mvu --samples build-samples/skvideo/datasets/data --no-testsrc --mode balanced --radius 6
.\build-frc\Release\pf-bench.exe --vulkan --radius 6
```

### 5.4 被否决的实验：遮挡权重、运动场中值、额外细化

在 `balanced`、radius 6 上试了三种改动（均由环境变量门控，验证后全部回退）：

| 实验 | bikes Y / occ | Big Buck Bunny Y / occ | 结论 |
| --- | ---: | ---: | --- |
| 基线 | 27.020 / 17.795 | 34.127 / 24.082 | — |
| 遮挡权重二次惩罚（`cycle²`） | 26.951 / 17.719 | 33.958 / 23.820 | 退化，否决 |
| 一致性硬门限（`cycle > 3` 视为遮挡） | 26.952 / 17.719 | 33.964 / 23.829 | 退化，否决 |
| 硬门限 + 更强惩罚 | 26.915 / 17.679 | 33.724 / 23.508 | 更差，否决 |
| 3×3 运动场中值滤波 | 26.986 / 17.758 | 33.955 / 23.859 | 退化，否决 |
| 半像素细化再加两轮爬山 | 27.021 / 17.796 | 34.129 / 24.085 | 与基线持平（+0.001/+0.002），说明已到局部最优 |
| 邻块运动传播（额外候选向量），r4 | 26.937 / 17.707 | 33.348 / 23.085 | 与 r4 基线一致 |
| 邻块运动传播，r6 | 27.023 / 17.798 | 34.121 / 24.078 | 与 r6 基线一致（±0.006） |

读法：遮挡软权重、运动场后处理、额外细化与邻块传播都没有带来收益，说明当前 SAD 块匹配 + 双向投影已经接近这套架构的上限；真正的差距在**搜索架构本身**（半径 4→16 可拿回约 0.7 dB 中的大部分，但半径 12 起超预算）。要再往上走需要更强的匹配（层级/金字塔细化、多假设或稠密光流），而不是后处理或候选补丁。后续若在 RX 590 上有预算余量，可把半径提高到 8（1080p p95 36.5 ms，余量约 12%）。

### 5.5 层级扩展：GPU 单次提交 + GPU merge

`balanced` 按常规半径估计全分辨率场，再叠加 1/2（可选 1/4）粗层候选。当前实现把降采样后的粗层搜索、细层搜索和 merge **录进同一条 Vulkan command buffer**，只做一次 submit、一次 fence，并只回读最终细层字段（`shaders/merge.comp` 逐行复刻 CPU merge 的候选/边界/tie 规则）。用环境变量门控，默认关闭：

```powershell
$env:POLARISFLOW_EXP_HIER = '1'
$env:POLARISFLOW_EXP_HIER_LIMIT = '16'
$env:POLARISFLOW_EXP_HIER_SCALES = '2'   # 只跑 1/2 层；4 表示 1/2 + 1/4
```

四组样片（CPU/Vulkan 逐字节一致）：

| 配置 | ts2 30→60 | ts2 24→60 | BBB | bikes |
| --- | ---: | ---: | ---: | ---: |
| 默认 balanced r6 | 30.910 | 31.668 | 34.127 | 27.020 |
| balanced r4 + 1/2 层 | 30.905 | 31.659 | 35.059 | 27.112 |
| balanced r4 + 两层 | 30.906 | 31.661 | 35.346 | 27.615 |

两层输出与 `pyramid` 逐项一致；单层是 1080p 预算下的折中。

1080p Vulkan 合成平移（48 间隔）：

| 配置 | interval p50 / p95 | above 41.67 ms |
| --- | ---: | ---: |
| balanced r4（基线） | 25.7 / 28.7 ms | 0/48 |
| balanced r4 + 1/2 层 | 33.5 / 38.9 ms | 0/48 |
| balanced r4 + 两层 | 37.0 / 43.7 ms | 7/48 |
| pyramid r16（历史数据） | 64.0 / 98.3 ms | 48/48 |

真实素材（两集《Shameless》、每集 3 段、留出 30 帧；对比默认 r6）：

| 片源/位置 | ΔY | ΔUV |
| --- | ---: | ---: |
| E01 120 s | −0.014 | −0.002 |
| E01 400 s | +0.094 | +0.048 |
| E01 800 s | +0.055 | +0.069 |
| E02 120 s | −0.101 | −0.105 |
| E02 400 s | +0.101 | +0.119 |
| E02 800 s | +0.121 | +0.096 |

读法：单层层级在 5/6 个真实片段上 Y 正收益（+0.05～0.12），合成样片 BBB +0.93；绝对预算 41.67 ms 全部满足，但 20% 余量（p95 ≤ 33.3 ms）仍未达到，因此默认关闭，等 RX 590 实测与更多片段再决定。

**宽粗层搜索实验**：`POLARISFLOW_EXP_HIER_CRADIUS`（默认 4）放大 1/2 层的搜索半径，`r4 + 两层 + limit32 + window1.2`：

| CRADIUS | BBB Y | bikes Y | flicker（BBB / bikes） |
| ---: | ---: | ---: | ---: |
| 4 | 35.387 | 27.693 | 0.978 / 1.114 |
| 8 | 35.566 | 27.892 | 0.982 / 1.121 |
| 9 | — | 28.425 | — / 1.152 |
| 10 | 35.539 | 28.530 | 0.982 / 1.159 |
| 12 | 35.481 | 28.571 | 0.981 / 1.161 |

合成 bikes 在 CRADIUS≥8 时越过 27.9 目标（CPU/Vulkan 逐字节一致），但真实素材（`hier-wide` = CRADIUS9/两层/limit32/window）在 2 集 6 段上 ΔY 为 +0.03/−0.10/−0.03/−0.11/+0.62/+0.84，3 段退化，且 flicker 一致变差（+0.006～0.034）。说明长程粗层匹配会利用 bikes 的重复纹理，在真实内容上不可靠。**不采纳为默认或 M5 达成依据**，仅保留 `CRADIUS` 实验开关。

另一个降成本尝试是把粗层网格步长从 4 改成 8（块数 4× 减少）：同样 r4、单层、limit16 下 BBB 33.368 / bikes 26.941，明显低于 stride4 的 35.059 / 27.112，质量不可接受，未保留开关。

复现：

```powershell
python tools/compare_mvu.py build-vk/Release/pf-convert.exe --no-mvu --samples build-samples/skvideo/datasets/data --radius 4 --vulkan
python tools/real_eval.py "D:\path\to\movie.mkv" --start 400
.\build-frc\Release\pf-bench.exe --vulkan --radius 4
```

### 5.6 被否决的实验：全局时序 CfL（M7 预研）

在合成后按“亮度偏离直接时间混合的幅度”修正 UV：每帧用最小二乘拟合 `chroma = alpha·luma + beta`，输出像素 `U' = U + s·alpha·(Yout − Ynaive)`（`Ynaive` 为同位置直接时间混合），`POLARISFLOW_EXP_CFL` 门控、`_CFL_SCALE` 调强度。`balanced`、radius 6、四组样片：

| 配置 | ts2 30→60 UV | ts2 24→60 UV | BBB UV | bikes UV | flicker（ts2 30 / BBB） |
| --- | ---: | ---: | ---: | ---: | ---: |
| 基线 | 30.116 | 30.857 | 50.174 | 50.460 | 0.835 / 0.961 |
| s=0.1 | 30.134 | 30.874 | 50.151 | 50.460 | 0.838 / 0.961 |
| s=0.25 | 30.143 | 30.881 | 50.064 | 50.460 | 0.843 / 0.961 |
| s=0.5 | 30.107 | 30.839 | 49.793 | 50.456 | 0.852 / 0.962 |

只有合成彩条在弱强度下 +0.02 dB，BBB 单调退化（最高 −0.38），时序 flicker 变差。**否决**：色度不应该跟随“亮度相对直接混合的偏离”，该量主要反映运动/遮挡误差而不是真实的色度变化。

随后用离线脚本（[tools/cfl_offline.py](../tools/cfl_offline.py)）试了**空间 CfL** 的三种放置方式，`balanced`、radius 6、逐帧最小二乘拟合 alpha：

1. 插值后 `U' = U + s·alpha·(Y − blur(Y))`；
2. 插值后 `U' = blur(U) + s·alpha·(Y − blur(Y))`；
3. 对源帧先做同样修正再插值。

| 变体 | BBB UV | bikes UV |
| --- | ---: | ---: |
| 基线 | 50.174 | 50.460 |
| 插值后 add，s=0.25 | 50.069 | 50.450 |
| 插值后 replace，s=0.25 | 41.578 | 49.115 |
| 源帧 add，s=0.1 | 50.173 | 50.460 |

插值后 add 最好也只有 −0.01～−0.10；replace 直接损失 8.6 dB；源帧修正 s=0.1 持平、更强退化；flicker 全部持平或变差。**结论：在 NV12 4:2:0 输出链路上，CfL 的“亮度高频→色度高频”假设没有可确认的收益**，M7 的 CfL 方向暂停，除非将来输出改为 RGB/4:4:4（或引入 KrigBilateral 的上采样场景）。M7 剩余工作转向 4K 输出链路验证。

### 5.7 切镜运动一致性（可选，默认关闭）

历史直方图 TV 判据对整帧亮度突变（闪白/闪黑）会误判为切镜。`POLARISFLOW_EXP_CUT_MOTION=1` 在直方图判为切镜后仍做一次运动估计，并用**去均值块比较**复核：对每个 8×8 块，在估计向量或零位移处计算 `mean|(a−meanA)−(b−meanB)|`，要求 ≤6 且平均亮度梯度 ≥2（保证有纹理），至少 50% 块满足才撤销切镜。纯黑/白等平坦帧因梯度门限仍保持切镜。

验证：

- 单测（`tests/core.cpp`）：合成闪变帧（同一纹理 +128 亮度、直方图不重叠）默认判切，开关打开后不判切且端点仍逐字节正确；黑→白切镜在开关打开后仍判切；
- 320×180 两帧闪变片段：默认 `pf-convert` 输出 `cuts=1`，开关打开后 `cuts=0`；
- 全套 CTest 9/9（干净 worktree，HEAD `83962f9`）。

默认关闭：它只改变被直方图判为切镜的帧对，对正常片段无 PSNR 影响；真实素材上的误判/漏判率尚未统计，打开前应先在长片段上观察。

### 5.8 M5 验收结论：bikes 目标未安全达成

M5 的验收口径是 bikes ≥ 27.9 dB（与 MVU 差距 < 0.5），同时四组样片不退化。汇总本轮所有配置（320×180、balanced）：

| 配置 | BBB | bikes | 真实素材 / flicker |
| --- | ---: | ---: | --- |
| 默认 r6 | 34.127 | 27.020 | 基线 |
| pyramid / 层级两层 r4 | 35.346 | 27.615 | 5/6 段 Y 正收益，flicker +0.01～0.02 |
| 层级单层 + CRADIUS8 + window | 35.540 | 27.853 | 未单独测 |
| 层级两层 + CRADIUS8 + window | 35.566 | 27.892 | 未单独测（CRADIUS9 见下） |
| 层级两层 + CRADIUS9～12 | 35.48～35.57 | 28.43～28.57 | 3/6 段退化，flicker +0.006～0.034 |

结论：**bikes 27.9 没有在“四组不退化 + 真实素材不退化 + flicker 不恶化”的条件下达成**。27.615（层级两层，等价 pyramid）是当前安全上限；27.89 只差 0.008 但依赖 1/2 层更宽半径，真实素材与 flicker 未验证；28.4+ 依赖长程粗层匹配，已证实在真实内容上不可靠。

保留的实验开关（默认关闭）：`POLARISFLOW_EXP_HIER`/`_LIMIT`/`_SCALES`/`_CRADIUS`、`POLARISFLOW_EXP_WINDOW`、`POLARISFLOW_FRC_MVU*`。真正要继续缩小差距，需要把 MVU 的一致性代价/预测器搬进 Vulkan 着色器（mvu-06 已有单次提交多尺度与 GPU merge 基础设施），或引入 M6 门控网络；两者都不是本轮可安全默认的改动。

### 5.9 M4 实时化余量结论

1080p、`FRC_RADIUS=4`、`EXP_HIER=1`、`LIMIT=16`、仅 1/2 层：

| 阶段 | p50 / p95 |
| --- | ---: |
| pair | 17.3 / 22.9 ms |
| synthesis | 7.9 / 8.8 ms |
| interval | 33.5 / 38.9 ms |
| 超 41.67 ms | 0 / 48 |

分段计时：project ≈3.2 ms、warp ≈4.5 ms（cells 上传约 0.4 MB、输出回读约 3 MB、一次 fence）。绝对预算 41.67 ms 达标，20% 余量目标 33.3 ms 未达。

低风险优化都已试过：

- project 双向融合（一次遍历同时处理正反向）后 project 仍 3.1～3.3 ms，无收益，回退；
- 粗层网格 stride 4→8 使 BBB/bikes 掉到 33.368/26.941，质量不可接受，回退（§5.5）；
- synthesis 的环境变量读取已从每块移到每次调用（1080p 单次 project 140 ms → 3 ms，§7.9）。

结论：在当前“每相位一次 submit + 同步回读”的架构下，余量只能靠异步流水或 M3 零拷贝，不再做微调。

### 5.10 被否决：四分之一像素搜索（pel=4）

用 `POLARISFLOW_FRC_PEL=4` 在 CPU 路径实现通用分数采样（pel 分之一的双线性权重）与 ±2/4 子像素细化，并修正了 merge 写回时固定 `dx*2` 的假设（pel≠2 时应乘 fine pel）。320×180、balanced：

| 配置 | ts2 30→60 | ts2 24→60 | BBB | bikes |
| --- | ---: | ---: | ---: | ---: |
| pel=2 基线 r6 | 30.923 | 31.711 | 34.127 | 27.020 |
| pel=4 r6 | 30.920 | 31.712 | 34.123 | 27.013 |
| pyramid r16 pel=2 | 30.906 | 31.661 | 35.346 | 27.615 |
| pyramid r16 pel=4（merge 修正后） | — | — | 35.343 | 27.614 |

除 BBB 的 UV +0.046 外全部持平或 −0.01 内，画质没有提升；GPU 着色器未实现 pel=4（需要同步重写细化分支与 parity），因此不值得移植。代码已全部回退，只保留“merge 的 fine-pel 乘法”这一发现，供将来真正需要 pel≠2 时参考。

### 5.11 4K 离线链路（M7）

用 3 帧 3840×2160 NV12 合成平移（`build-frc/pan4k.nv12`，37 MB）验证离线转换器的 4K 输入/输出：

| 配置 | 结果 |
| --- | --- |
| radius 1，CPU | 5.1 s / 3 帧，8 帧输出 |
| radius 1，Vulkan | 0.57 s，SHA-256 与 CPU **完全一致** |
| radius 4，Vulkan | pair p50 43.3 ms、synthesis 24.5 ms（interval ≈68 ms） |
| radius 4 + 层级单层，Vulkan | pair p50 87.3 ms、synthesis 26.2 ms，无缓冲上限错误 |

结论：转换器在 4K 尺寸下工作正常（未触及 `maxStorageBufferRange`），CPU/Vulkan 逐字节一致；但**原生 4K 插帧在核显上不实时**（interval 约为 24→60 预算 41.67 ms 的 1.6 倍），与“4K 指显示输出”的路线一致——4K 显示应由 MPCVR 缩放实现，原生 4K 插帧需 RX 590/更强 GPU 另行验证。渲染器侧的 4K 显示输出仍待实机确认。

### 5.12 被否决：CPU 时间一致性代价

在 `CpuMatcher` 上试了“上一帧对的运动场作为时间预测器”：代价 `sad + λ·|v−v_prev|²>>8`，env `POLARISFLOW_FRC_TCOH` 门控，原始 SAD 仍写入字段。balanced r6：

| 配置 | ts2 30→60 Y / UV | ts2 24→60 Y / UV | BBB Y / UV | bikes Y / UV |
| --- | ---: | ---: | ---: | ---: |
| 基线 | 30.923 / 30.116 | 31.711 / 30.857 | 34.127 / 50.174 | 27.020 / 50.460 |
| λ=10 | 30.843 / 30.187 | 31.698 / 30.955 | 34.130 / 50.188 | 27.015 / 50.465 |
| λ=50 | 30.824 / 30.250 | 31.700 / 30.998 | 34.161 / 50.210 | 27.033 / 50.493 |
| λ=100 | 30.839 / 30.306 | 31.694 / 31.011 | 34.180 / 50.245 | 27.034 / 50.490 |

合成彩条的 UV 有 +0.07～+0.19 的收益，但 Y 在 ts2 30 掉 0.08～0.10；真实素材（2 集 6 段、λ=20）ΔY 为 −0.002～+0.016、ΔUV 为 −0.001～+0.015，flicker 持平或 ±0.002。收益集中在合成色条，真实电影上只有约 0.01 dB；且该代价只在 CPU 路径，实播 Vulkan 搜索不受影响。移植到 shader 需要额外的时间预测器状态与 raw SAD 输出处理，换不来可感知收益，因此代码全部回退。

## 6. M2 实播记录（PotPlayer + 渲染器包装）

2026-12-13，Windows 11 25H2，AMD Radeon(TM) Graphics（核显），PotPlayer 251230（1.7.22759，Pure Codec 版），LAV Filters 解码，MPC Video Renderer 渲染。

片源：`Shameless.US.S01E01.2011.1080p.Blu-ray.x265.10bit`，HEVC 10-bit，23.976 fps，经 LAV 输出 NV12 1920×1080。

安装与播放：

```powershell
.\tools\install_renderer.ps1            # 备份原版 MPCVR 并替换为 PolarisFlowRenderer.ax
.\tools\play_with_frc.ps1 -File "...mkv" # POLARISFLOW_FRC=1
```

日志（`%TEMP%\PolarisFlowFRC-play.log`）：

```
start: interpolation=on backend=vulkan rate=24000/1001->60000/1001 size=1920x1080 stride=1920
renderer: destination rectangle set
progress: in=337 out=841  dropped=0 interpolation=on
progress: in=433 out=1081 dropped=0 interpolation=on
progress: in=625 out=1561 dropped=0 interpolation=on
```

- 输出/输入 = 2.5，即 23.976 → 59.94；25 秒窗口内输入严格 24.0 帧/秒（实时节拍正确）。
- 丢帧计数为 0；首帧亮度均值 115（帧内容有效）。
- 关掉 `POLARISFLOW_FRC` 时 `out=in`，纯透传可用。
- 10-bit 源（LAV 输出 P010）走直通：日志 `source: 10-bit passthrough`、`progress ... bits=10`、`out=in`；MPCVR 正常出图（亮度 22–109）。插帧仍限 8-bit，要插帧需让 LAV 转 NV12。

实播中确认的关键缺陷：包装器必须替播放器调用 `IBasicVideo::SetDestinationPosition`，否则 MPCVR 的 DX11 路径清空后台缓冲后跳过绘制，表现为纯黑屏。目标尺寸取自内部 MPCVR 的 `IVideoWindow::get_Owner` 窗口客户区。

播放中改变窗口大小时，包装器会按内部 MPCVR 的 owner 客户区重设目标矩形（每帧检查尺寸变化，日志记 `destination updated`），不需要重新开始播放。拖动进度条后以首个输入样本 PTS 锚定输出时间戳（日志 `segment: start=...`，预览 `--seek 4` 实测继续播放、零丢帧）；10-bit/P010 仍依赖 LAV 先转 NV12。

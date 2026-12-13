# MVUtensils 实现研究（M5 参考）

对象：<https://github.com/myrsloik/mvutensils>，commit `858d6c9`（2026-11-17）。
本地参考副本在 `build-ref/mvutensils`（不入库）。它是 VapourSynth 插件，也是 [compare_mvu.py](../tools/compare_mvu.py) 里 MVU 基准的来源。我们与它的差距不是单一技巧，而是运动场的构造方式。

## 1. 管线

`Super` → `Analyse`（可再 `Recalculate`）→ `FlowFPS` / `FlowInter`。

- **Super**（`SuperPyramid.cpp`）：给帧加 pad、按 `pel` 生成子像素平面（1/2/4，`sharp`=双线性/双三次/Wiener），并建立**层级金字塔**（降采样滤波可选平均/双线性/三次）。
- **Analyse**（`MotionBlockPyramid.cpp`）：在金字塔上从粗到细估计块运动，输出块网格向量 + SAD。
- **FlowFPS/FlowInter**（`FlowFPS.cpp`/`FlowInter.cpp`）：投影向量、生成遮挡掩码、升采样掩码、按掩码混合两个方向。

## 2. Analyse 的关键设计（差距的核心）

1. **层级搜索**：粗层总是**穷举**，`searchparam` 默认 2（粗层 2 像素 = 细层 2ⁿ 像素），所以有效搜索范围随层数指数增长；最细层才用快速搜索（hex/UMH/菱形/穷举）加 `pelsearch`（默认 ±1 像素）。
2. **预测器**（`MotionBlockLevel::FetchPredictors`, L420）：左、上、右上邻块向量取**分量中值**作为主预测器；另有零向量、全局平移（`EstimateGlobalMVDoubled`）、父层插值预测器（`InterpolatePredictorsFromParent`, L15）。候选先按代价比较，再搜索。
3. **一致性代价**（`MotionDistorsion`, L284）：
   `cost(v) = λ·|v − predictor|² / 256 + SAD(v) (+ 色度 SAD) + 惩罚`
   其中 `penalty = pnew·SAD/256`（新候选）、`pzero`/`pglobal` 分别给零向量和全局向量。λ=`mvlambda`（默认 1000，按 8×8 归一化），并用 `lsad` 自适应：匹配好的块强约束、匹配差的块（遮挡/新细节）放松。**这使得场平滑、物理一致，正是插值想要的**；`mvlambda=0` 才退化成纯最小 SAD。
4. **坏块二次搜索**：`badsad`/`badrange`（默认 10000/24）对匹配极差的块再做一次大范围搜索。
5. **trymany**：保留多个候选（可在最细层也开），`meander` 蛇形扫描提高预测器命中率。
6. **子像素**：`pel` 1/2/4，`RescaleToPel`（L1079）保证跨层取整方向一致；Wiener 插值比我们的 2×2 平均锐利。
7. **Overlap**：块重叠 ≤ 半块（典型 8×8 块 + 4 重叠），重叠块在补偿时窗函数融合，场更平滑。

## 3. 遮挡与混合（FlowFPS/FlowInter）

- **遮挡掩码**（`MotionBlockPyramid::MakeVectorOcclusionMask`, L1916）：不看前后向一致性，而是看**相邻块向量的收敛/发散**——`vx(右) < vx(左)` 时按差值在中间画遮挡带，覆盖范围按 `motion × time` 展开；`ml` 控制归一化强度，`gamma` 调曲线；`extramask` 再用前后各一帧的向量做第二遍。
- **掩码升采样**：`MaskResizer` 把块级掩码按块几何升到像素域（tile 化），而不是最近邻放大。
- **混合**：补偿时按掩码选择前/后方向，并对遮挡区做 blend；切镜用 `SCDetection`（向量/SAD 统计，`thscd1/thscd2`）。

## 4. 与 PolarisFlow 的对照

| 维度 | MVUtensils | 我们（当前） |
| --- | --- | --- |
| 搜索范围 | 金字塔粗层穷举，等效范围指数级 | 单层 ±radius 穷举（默认 6） |
| 预测器 | 零/全局/邻块中值/父层，带惩罚 | 无 |
| 一致性 | `λ·|v−pred|²` + `lsad` 自适应 | 无（纯最小 SAD） |
| 坏块 | `badsad` 二次大范围搜索 | 无 |
| 子像素 | pel 1/2/4，Wiener 插值 | pel 2，2×2 平均 |
| Overlap | 有，窗函数融合 | 无（Dense 仅 stride 4） |
| 遮挡 | 块级发散掩码 + 升采样 + 单侧混合 | 双向加权投影（trust）；后处理实验全部失败 |
| 切镜 | 向量/SAD 统计 | luma 直方图 TV 距离 |

这解释了 §5.4 的负面结果：我们的场本身是纯最小 SAD 的噪声场，在噪声场上做遮挡后处理不会有效；MVU 先得到平滑一致的场，遮挡掩码才有意义。

## 5. 建议的推进顺序（每项都先用 env 门控 + `compare_mvu --clip/--mode` 验证）

1. **P1 一致性约束 + 预测器**（预期收益最大）：实现邻块中值预测器、零向量、全局平移预测器；搜索时按 `cost = λ·|v−pred|²/256 + SAD` 比较，`lsad` 自适应；λ 默认先取 0（不改基线），实验取 1000/2000。
2. **P2 Overlap 窗口化**：stride 4 的块向量在合成时按半块余弦窗加权，替代当前的最近邻/双线性单元插值。
3. **P3 发散型遮挡掩码**：按 MVU 的 `MakeVectorOcclusionMask` 思路在块网格上算遮挡带，升采样后做单侧混合；与 P1 配套才有意义。
4. **P4 子像素/插值质量**：quarter-pel + 更锐利的子像素插值（先双三次，Wiener 需 6 tap）。

风险与代价：P1 约增加 10–25% 搜索时间（多一次 SAD/候选），P2/P3 增加合成时间；都需要在 1080p 上重新测 p95 与 above_41.67_ms，最后才决定是否改默认。

## 6. 代码位置索引（本地参考副本）

- `src/MotionBlockPyramid.cpp:420` 预测器；`:284` 一致性代价；`:497`–`738` 各类搜索；`:773` PseudoEPZSearch；`:1916` 发散遮挡掩码；`:1036` SearchMVs。
- `src/SuperPyramid.cpp` 金字塔与 pel 平面；`src/MaskResize.cpp` 掩码升采样；`src/FlowFPS.cpp:158`–`190` 掩码与混合；`src/SCDetection.cpp` 切镜。

## 7. 移植进度（2026-12-13）

按 Codex 只读方案（`build-frc/codex-mvu-port.md`，本机 CLI 生成）落地了第一块：中值预测器 + 一致性代价 + lsad，全部由环境变量门控、默认关闭。关键单位换算：MVU 外部 `mvlambda=1000` 在 pel=2 下内部为 **250**（`nLambdaLevel = lambda / pel²`）；`lsad=400` 直接使用原始 8×8 Y SAD；首行 λ=0，预测器退化为左块。

实现位置：`src/search.cpp`，开关 `POLARISFLOW_FRC_MVU=1`、`POLARISFLOW_FRC_MVLAMBDA`（外部语义，默认 1000）、`POLARISFLOW_FRC_LSAD`（默认 400）。

在 320×180、balanced、radius 6 的实测（四组样片）：

| 配置 | testsrc2 30→60 | testsrc2 24→60 | BBB | bikes |
| --- | ---: | ---: | ---: | ---: |
| 基线（MVU 关） | 30.910 | 31.668 | 34.127 | 27.020 |
| 仅预测器（λ=0） | 30.921 | 31.708 | 34.127 | 27.022 |
| λ=250，无 lsad | 30.739 | 31.663 | 34.238 | 27.050 |
| λ=250，lsad=400 | 30.760 | 31.672 | 34.165 | 27.047 |
| 首行 λ=0 + 细化修正后（λ=250/lsad=400） | 30.768 | 31.676 | 34.166 | 27.049 |

结论：预测器本身中性偏正；一致性惩罚在真实素材上小涨（BBB +0.04、bikes +0.03），但 testsrc2 30→60 稳定下降约 0.14 dB，超过 Codex 建议的 0.05 dB 门槛，因此**保持实验开关、不改默认**。默认路径（开关关闭）的输出与测试保持原样（9/9）。

下一步（mvu-02）：按 Codex 建议实现粗到细与最细层局部搜索（Hex2/UMH + pelsearch），在此之前不要继续加大 λ；同时补 `predictor_sad = max(邻居 SAD)` 与 `pnew` 的消融，避免把搜索策略与代价函数的收益混在一起。

### 7.1 局部搜索（mvu-02 第一版）

新增 `POLARISFLOW_FRC_MVU_LOCAL=1`：预测器（零/中值/三个邻块）先测，再做步长从 radius 开始、失败后减半的菱形扩展，最后 ±1 tick 亚像素细化；所有候选都夹到搜索范围（否则 `verify` 会报 `bad motion vector`）。

四组样片（balanced，radius 6）：

| 配置 | ts2 30→60 | ts2 24→60 | BBB | bikes |
| --- | ---: | ---: | ---: | ---: |
| 基线 | 30.910 | 31.668 | 34.127 | 27.020 |
| 局部搜索 r6 | **30.949** | **31.727** | **34.159** | **27.051** |

四组全部小幅正收益，合成样片退化消失；但仍未达到 Codex 的 P1 目标（bikes ≥27.120）。

更高半径与层级：

| 配置 | BBB | bikes |
| --- | ---: | ---: |
| 局部搜索 r16 | 34.521 | 27.570 |
| pyramid + 局部搜索 r16 | 35.338 | 27.527 |
| 原 pyramid | 35.346 | 27.615 |

局部搜索在 pyramid 上几乎守住质量（BBB 持平、bikes −0.09），说明“粗层穷举 + 最细层局部”可行；下一步是把它接到 Vulkan 搜索器（实际播放走 GPU），并优化迭代上限与候选裁剪。

代价（1080p、CPU、48 个源间隔的 `pair` p50）：基线 r6 506 ms → 局部 659 ms；pyramid 787 ms → 1276 ms。CPU 只用于离线评估，播放路径是 Vulkan，因此性能结论要等 GPU 移植后再下。

### 7.2 发散型遮挡掩码（mvu-03 第一版，负面）

按 `MakeVectorOcclusionMask` 的公式在合成侧实现：相邻块向量收敛（右/下邻居更小）时产生遮挡权重
`occ = clamp(|Δv|·80/(ml·step·pel), 0, 1)`（ml 默认 100），按方向以 `mask = 1 − occ·time` 衰减该方向的投影权重。开关 `POLARISFLOW_EXP_DIVOCC=1`、`POLARISFLOW_EXP_OCCML`，默认关闭。

320×180、balanced、radius 6：

| 配置 | BBB | bikes |
| --- | ---: | ---: |
| 基线 | 34.127 | 27.020 |
| 遮挡 ml=50 | 33.758 | 26.929 |
| 遮挡 ml=100 | 33.954 | 26.966 |
| 遮挡 ml=200（近似关闭） | 34.095 | 27.008 |

结论：单独的发散遮挡权重仍然退化（与 §5.4 的后处理实验一致）。MVU 的 mask 是配合 FlowInter 的双向补偿与 overlap 使用的；在当前的加权投影里直接乘 mask 会把正常区域也压掉。保持默认关闭，代码留作后续与 overlap 联合实验的入口。

### 7.3 层级合并参数（mvu-02 续）

`POLARISFLOW_EXP_HIER=1` 在 Balanced 上叠加 1/2、1/4 粗层候选；新增 `POLARISFLOW_EXP_HIER_LIMIT`（默认 16）控制 merge 接受的最大位移。320×180、radius 4：

| limit | ts2 30→60 | ts2 24→60 | BBB | bikes |
| ---: | ---: | ---: | ---: | ---: |
| 16 | 30.906 | 31.661 | 35.346 | 27.615 |
| 12 | 30.906 | 31.661 | 35.335 | 27.251 |
| 8 | 30.905 | 31.659 | 35.059 | 27.112 |

limit=16 时输出与 `pyramid` 的 checksum 完全一致（1246410552），即“balanced 半径 4 + 粗层候选”等价于 pyramid 质量。

代价：本机干净会话的旧测量为 1080p Vulkan `pair` p50 32.9 / p95 38.5 ms（高于 20% 余量目标）；本轮复测时另一进程正在做 AV 采集，得到 44/66 ms，属于环境干扰，不作为结论。是否默认开启需要一次干净环境的 48 间隔复测（目标 p95 ≤ 33.3 ms）。

### 7.4 层级参数与代价（mvu-02 结论）

新增两个实验开关：`POLARISFLOW_EXP_HIER_SCALES`（2=只跑 1/2 粗层，4=两层）与 `POLARISFLOW_EXP_MERGE_MIN`（只对平均 SAD 超过该值的块做粗层验证，MVU 的 badsad 思路）。

质量（320×180、radius 4、limit 16）：

| 配置 | ts2 30→60 | BBB | bikes |
| --- | ---: | ---: | ---: |
| 基线 | 30.910 | 34.127 | 27.020 |
| 两层 | 30.906 | 35.346 | 27.615 |
| 仅 1/2 层 | 30.905 | 35.059 | 27.112 |
| 仅 1/2 层 + merge min 4 | 30.904 | 35.058 | 27.093 |
| 仅 1/2 层 + merge min 8 | 30.910 | 35.040 | 27.071 |

merge 门限几乎不影响质量（粗层贡献本来就集中在高残差块）。

代价（1080p Vulkan，干净会话，48 间隔）：

| 配置 | interval p50 / p95 | above 41.67 |
| --- | ---: | ---: |
| 基线 r4 | 27.3 / 29.9 ms | 0/48 |
| 两层 limit16 | 42.0 / 62.5 ms | 26/48 |
| 仅 1/2 层 limit16 | 38.2 / 53.4 ms | 16/48 |
| 仅 1/2 层 + merge min 8 | 37.6 / 53.8 ms | 16/48 |

另外试过把粗层估计改到 CPU（帧已在内存），结果 1080p 到 346 ms，已回退。

结论：层级粗到细的画质收益是真实的（BBB +0.9～1.2 dB），但当前“每层一次 GPU 提交 + CPU merge”的结构超出预算。要默认化必须把粗层与 merge 合并进同一 GPU 提交（或做成一次 dispatch 的多尺度），这属于下一阶段 GPU 搜索器重构；在此之前保持实验开关、默认关闭。

### 7.5 merge 候选数（mvu-02 收尾）

`POLARISFLOW_EXP_MERGE_POINTS=1` 只验证最近的粗层格点（默认 4 点）。仅 1/2 层、limit 16、radius 4：

| 配置 | ts2 30→60 | BBB | bikes | interval p50 / p95 | above |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1 点 merge（质量） | 30.891 | 34.676 | 27.067 | — | — |
| 1 点 merge（1080p） | — | — | — | 37.6–39.6 / 48.5–49.5 ms | 16–18/48 |
| 4 点 merge（质量） | 30.905 | 35.059 | 27.112 | — | — |
| 4 点 merge（1080p） | — | — | — | 38.2 / 53.4 ms | 16/48 |

把 merge 的 SAD 测试减少 4 倍只把 p95 从约 53 ms 压到约 49 ms，画质反而少了 0.38 dB。说明成本主要来自**每层一次 GPU 提交 + 字段回读**，而不是 CPU merge。层级路径要进实播，必须把多尺度搜索放进同一次 dispatch（或在 shader 内部做粗层预测），否则不值得继续调参。

### 7.6 coarse-before-fine 重排

把 `extendSearch` 拆成 `collectCoarse`（先算粗层）与 `mergeCoarse`（细层场算完后再合并），保证细层帧是最后一次上传、Vulkan matcher 在随后合成时仍持有它。质量不变（仅 1/2 层仍为 BBB 35.059 / bikes 27.112，CPU/Vulkan parity 通过）。

1080p Vulkan，仅 1/2 层、limit 16：

| 版本 | interval p50 / p95 | above |
| --- | ---: | ---: |
| 旧顺序（粗层后重传细层） | 38.2 / 53.4 ms | 16/48 |
| coarse-before-fine | 37.0–37.2 / 52.1–52.9 ms | 16/48 |

只拿回约 1 ms。剩下的约 10 ms 是**每次 GPU 提交的固定延迟**（上传 + dispatch + fence 等待），不是带宽或重传。结论：层级默认化必须在单次 dispatch 内完成多尺度，继续在提交次数上做小修小补收益很低。重排本身无回归，保留。

### 7.7 overlap 窗（合成侧，首个正收益）

`POLARISFLOW_EXP_WINDOW=1` 把每块的投影从“最近 4 格双线性”改成半径 1 的余弦核（`POLARISFLOW_EXP_WINDOW_REACH` 控制 reach，默认 `radius+0.5`），累加后仍按权重归一。合成权重在 CPU 侧计算，因此 CPU/Vulkan 两种后端同时生效。

320×180、balanced、radius 6（括号为相对基线）：

| 配置 | ts2 30→60 Y / UV | ts2 24→60 Y / UV | BBB Y / UV | bikes Y / UV |
| --- | ---: | ---: | ---: | ---: |
| 基线 | 30.910 / 30.107 | 31.668 / 30.852 | 34.127 / 50.174 | 27.020 / 50.460 |
| r1，reach 1.5（默认） | 31.232 / 29.950 | 31.748 / 30.607 | 34.130 / 50.271 | 27.094 / 50.486 |
| r1，reach 1.2 | 31.056 / 30.081 | 31.744 / 30.797 | 34.191 / 50.250 | 27.067 / 50.480 |
| r1，reach 1.3 | 31.135 / 30.028 | 31.749 / 30.723 | 34.179 / 50.265 | 27.080 / 50.484 |
| r2，reach 2.5 | 31.378 / 29.721 | 31.689 / 30.235 | 33.865 / 50.202 | 27.091 / 50.470 |
| 层级（r4）+ 窗 r1 reach1.2 | 31.033 / 30.071 | 31.698 / 30.775 | 35.083 / 50.696 | 27.172 / 50.546 |

读法：reach 1.2 是 Y/UV 的折中点——Y 四组全涨（+0.05～0.15），UV 只有 ts2 24 掉 0.06；reach 1.5 的 Y 更高但 UV 掉到 −0.25。与层级叠加时还能再拿 +0.02～0.06，说明两者可加。

代价：合成侧多一圈 3×3 核，1080p Vulkan r6 为 p50 29.6 / p95 35.8 ms（0/48 超 41.67），比基线多约 2–3 ms。

结论：这是 MVU 移植里第一个对画质有正收益的合成改动，且对两种后端都生效。先保持环境变量、默认关闭；下一步用 Codex 复审 + 更多真实素材决定是否默认开启（UV 的 0.06 回退需要主观确认）。

#### 真实素材验证（2026-12-13）

用 `Shameless.US.S01E01`（HEVC 10-bit，解码后缩到 320×180、转 8-bit NV12）做留出帧评估：每隔一帧作为 12 fps 输入，插到 24 fps，比较被插出来的 30 个奇数帧。脚本 `build-frc/real_eval.py`（构建目录，未入库）。

| 起始位置 | 基线 Y / UV | 窗 r1 reach1.2 Y / UV | ΔY | ΔUV |
| --- | ---: | ---: | ---: | ---: |
| 120 s | 15.886 / 31.474 | 15.879 / 31.477 | −0.007 | +0.003 |
| 300 s | 28.537 / 41.612 | 28.592 / 41.678 | +0.055 | +0.066 |
| 700 s | 36.332 / 52.104 | 36.362 / 52.095 | +0.030 | −0.009 |

真实素材上窗口接近中性、略偏正（+0.05/+0.03/−0.007 Y），合成样片的 +0.05～0.15 没有完全复现，但也没有实质退化。是否默认开启需要结合 Codex 复审与更多片段；在此之前保持关闭。

**第二个片源（S01E02）与更强 reach：**

| 片源/位置 | ΔY（reach1.2） | ΔUV（reach1.2） | ΔY（reach1.5） | ΔUV（reach1.5） |
| --- | ---: | ---: | ---: | ---: |
| E02 120 s | −0.040 | −0.049 | — | — |
| E02 400 s | +0.038 | +0.022 | — | — |
| E02 800 s | +0.001 | +0.001 | — | — |
| E01 120/300/700 s | −0.007/+0.055/+0.030 | +0.003/+0.066/−0.009 | −0.011/+0.049/+0.034 | +0.010/+0.090/−0.027 |

两个片源、六个片段合计：Y 平均约 +0.02 dB，方向不稳定；reach 加大也没有让真实素材出现合成样片那种 +0.05～0.15 的收益。**结论：overlap 窗默认关闭**，只作为实验开关保留；合成样片上的增益属于内容相关，不能外推。遮挡掩码同样保持关闭。

### 7.8 单次提交多尺度（mvu-06 第一步）

搜索着色器新增 `frameBase`/`fieldBase` 两个 push constant（单位：uint 字），所有帧读取与字段写入都按基址寻址；单层调用传 `frameBase=0, fieldBase=2*words`，行为与之前逐字节一致。

`Matcher::estimateMulti` 允许后端一次算出细层与各粗层：`Pair` 负责降采样（`reduceFrame` 已抽成公共函数），`VulkanMatcher` 在一次 command buffer 内完成

1. 一次 upload 拷贝（细层 + 各粗层帧，按 frame 布局留出字段间隙）；
2. 依次 dispatch 细层与各粗层搜索（各自 base 偏移）；
3. 把各层字段复制到 readback；
4. 单次 submit + 单次 fence 等待，最后在 CPU 侧 merge 粗层候选。

正确性：`--vulkan` 与 CPU 路径逐字节一致（仅 1/2 层、limit16、radius4：BBB 35.059 / bikes 27.112，与 §7.3 相同）。

1080p 计时（组件埋点）：reduce 约 2 ms，Vulkan 提交 13–33 ms（首次含 workspace 分配），但 **CPU merge 约 280 ms**，`pair` p50 仍 315 ms。每层提交/fence 的开销已经消除，剩下的瓶颈是 merge 的逐块候选 SAD。下一步：把 merge 也写成 compute shader，接在同一 command buffer 里，只回读最终细层字段。

### 7.9 GPU merge 与合成环境变量修复

`shaders/merge.comp` 逐行复刻 CPU `merge()`：同样的 4 点/1 点候选、`limit`/边界/`|dx|≤4 && |dy|≤4` 跳过、严格更小才替换、`minAverage` 门限；每个粗层在搜索之后于**同一条 command buffer** 内 dispatch，最后只回读细层字段。CPU/Vulkan `--vulkan` parity 逐字节通过（R4、1/2 层、limit16：BBB 35.059 / bikes 27.112，与 §7.3 相同）。

1080p Vulkan（`POLARISFLOW_EXP_HIER=1`、limit16、仅 1/2 层）：

| 阶段 | p50 / p95 |
| --- | ---: |
| pair（cut + 多尺度估计 + GPU merge） | 19.6 / 24.9 ms |
| synthesis（project + warp） | 7.9 / 8.8 ms |
| interval 总耗时 | 36.0 / 40.1–41.7 ms |
| 超 41.67 ms | 2–3 / 48 |

绝对预算基本压线，但离 20% 余量目标（p95 ≤ 33.3 ms）还差约 7 ms。

同时修掉一个真实 bug：`windowRadius()`/`windowReach()` 原本在合成的**每个块**里调用 `getenv_s`，1080p 下单次 project 要 140 ms；提升到每次 synthesize 读一次后降到约 3 ms。此前带合成窗的 1080p 计时可能因此偏高，后续复测窗口收益时需要重新取基线。

下一步候选：cut 检测约 2.6 ms、merge 候选数（points=1）、project 缓存/并行，或只对高残差区域启用层级。

### 7.10 性能收尾与可用的实验配置

cut 的直方图改成 4 路展开（4 份直方图求和，语义与单份完全一致）：1080p 下 pair 从 19.6 降到 17.3 ms。`MERGE_POINTS=1` 没有带来额外收益（18.0 ms），GPU merge 不是瓶颈。

最终（本机 AMD 核显、1080p、`FRC_RADIUS=4`、`EXP_HIER=1`、`LIMIT=16`、仅 1/2 层）：

| 阶段 | p50 / p95 |
| --- | ---: |
| pair | 17.3 / 22.9 ms |
| synthesis | 7.9 / 8.8 ms |
| interval | 33.5 / 38.9 ms |
| 超 41.67 ms | 0 / 48 |

绝对预算 41.67 ms 全部满足；20% 余量目标（p95 ≤ 33.3 ms）仍未达到，主要剩余成本是合成每相位约 8 ms（warp 提交/fence + project），以及 pair 里的细层搜索。

目前可作为可选实播配置：`POLARISFLOW_FRC_RADIUS=4` + `POLARISFLOW_EXP_HIER=1` + `LIMIT=16` + `SCALES=2`（见 [frc-quickstart](frc-quickstart.md)）。默认仍关闭，RX 590 上需重新实测后再决定是否默认。

### 7.11 predictor_sad 消融（M5）

Codex 方案里 `lsad` 的自适应应使用 `max(邻居 SAD)` 而不是预测器自身 SAD。新增 `POLARISFLOW_FRC_MVU_PREDMAX=1`（默认关，仅 CPU 局部搜索路径），320×180、balanced r6、MVU 局部搜索（λ=1000、lsad=400）：

| 配置 | ts2 30→60 | ts2 24→60 | BBB | bikes |
| --- | ---: | ---: | ---: | ---: |
| 基线 | 30.923 | 31.711 | 34.127 | 27.020 |
| 预测器自身 SAD | 30.949 | 31.727 | 34.159 | 27.051 |
| max(邻居 SAD) | 30.900 | 31.714 | 34.187 | 27.047 |

BBB +0.028，但 ts2 30 掉到基线以下（−0.023）、bikes −0.004，净负面。保留开关但默认关闭；且该路径只影响 CPU 离线，实播 Vulkan 搜索不读它，除非将来把一致性代价搬进 shader。

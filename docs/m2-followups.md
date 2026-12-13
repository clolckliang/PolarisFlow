# M2 后续任务分工

T1～T3 起始基线为 `dev @ 1afcd3a`。本文保留各阶段实测记录，后续工作见 [实施清单](deepseek-tasks.md)。

## T1 播放中窗口尺寸变化（已完成）

- 现状：`ensureDestination()` 只在开播时按内部 MPCVR 的 owner 窗口客户区设置一次 `IBasicVideo::SetDestinationPosition`。
- 目标：播放中改变 PotPlayer 窗口大小后，视频按新客户区重设目标矩形（不重启播放）。
- 做法：缓存内部 MPCVR 的 `IBasicVideo`/`IVideoWindow` 指针；每帧检查 owner 客户区尺寸，变化时重设并记日志。
- 验收：预览程序加 `--resize` 开关，播放中窗口改变尺寸，日志出现 `destination updated 984x661`，画面继续正常（2026-12-13 已验证）。

## T2 拖动进度条的起点偏移（已完成）

- 现象：滤镜输出的时间戳从 0 起算，seek 后与 segment 起点不一致，画面/同步偏移。
- 需要：梳理 `IMediaSample` 时间戳来源（`InputPin::NewSegment`、`onNewSegment`、`frc::Pipeline` slot 时间、`OutputPin::deliver`），给出 offset 的引入与应用的精确位置。
- 落地：每个 segment 开始时以**首个输入样本 PTS** 作为 `baseTime_`，输出时间戳 = `baseTime_ + slot.stamp`；`onNewSegment`/`onFlush(begin)`/`Stop` 清空基准，`NewSegment` 记日志 `segment: start=...`。不在 `NewSegment.start` 上叠加（Codex 指出会与 MPCVR 自己的 segment 起点重复）。
- 验收：`filter-graph-io` 新增 `seekOffset`（5 秒起点，首帧时间戳落在 5 秒内、步长 60 fps）；预览程序 `--seek 4` 实测 `segment: start=40000000`，播放继续、零丢帧。

## T3 P010（10-bit）直通与处理（阶段一已完成）

- 现状：`parseFormat` 只接受 `MEDIASUBTYPE_NV12`，10-bit 片源必须让 LAV 先转 NV12；P010/P016 连接会被拒。
- 需要：评估接受 P010 的完整改动面（格式解析、`Format`/`bytes()`、pipeline 帧类型 uint8→uint16、matcher/搜索、输出分配、MPCVR 是否接受 P010 输入），给出分阶段方案与工作量/风险。
- 阶段一落地：`parseFormat` 接受 `P010`/`P016`（`Format.bytesPerSample=2`、`bits` 记录 10/16），注册表引脚媒体类型补上两种；10-bit 在 `onSample` 直接 `forward`，不建 pipeline、不插帧。MPCVR 接受 P010 系统内存输入。
- 验收：`filter-graph-io` 新增 `tenBitPassthrough`（12 帧逐字节原样、in=out）；预览 + LAV 强制 P010 实测 `bits=10`、`out=in`、MPCVR 正常出图（亮度 22–109）。
- 阶段二（未做）：16-bit 原生插帧，按 Codex 方案改 pipeline/matcher 的 uint8 假设与 Vulkan 缓冲布局。

## 协作约定

- Codex 只做只读分析，输出到 `build-frc/codex-*.md`；不改仓库文件。
- 我负责代码修改、测试与提交；Codex 的结论我先复核再落地。
- 每个任务完成后更新本文件的「状态」。

## A 音画同步（AV 任务，2026-12-13 起）

AV-01～04 已完成。AV-05 仍缺对齐素材长播，按后续决定与 OSD 分开验收。

### AV-01 基线与可重复测试（已完成）

- **同图拖动测试**：`tests/filter_graph_io.cpp` 新增 `segmentSwitch`，一条图内走 `A → BeginFlush → EndFlush → NewSegment → B → EOS`，A 段 luma 64、B 段 luma 192，覆盖前跳（4 s）、回跳（1 s）、无 NewSegment 刷新、段起点 4 s 配首 PTS 0 与非零。断言：两段都产出、像素不跨段、前跳从新段首 PTS 起算、回跳跟随新 PTS、无 NewSegment 时按首样本 PTS 锚定；段起点与样本 PTS 不一致的用例记录当前行为，最终策略留给 AV-04。
- **调试事件记录**：`POLARISFLOW_FRC_DEBUG=1` 时 `renderer/frc/filter.cpp` 用固定 8192 条环形缓冲记录事件，在 EOS/Stop 时一次性写入 `%TEMP%\PolarisFlowFRC-sync.log`；流线程不做文件 I/O，默认关闭无开销。事件与字段（`code a b c d`）：
  - `run a=实例 b=tStart`；`clock a=实例 b=有无时钟`
  - `begin_flush`/`end_flush`、`segment a=start b=stop c=rate×1000`
  - `sample a=实例 b=(序号 | 标志<<32，bit0 discontinuity/bit1 preroll/bit2 sync) c=GetTime 结果 d=PTS`
  - `pace a=实例 b=media c=due d=实际等待 ms`
  - `deliver a=start b=end`；`receive a=HRESULT b=start c=end`（透传只记 HRESULT）
  - `stop`、`eos`
- **验收**：输入时间异常看 `sample`（`c≠0` 或 PTS 回跳）、等待过久看 `pace.d`（接近 5 ms 的循环或负等待）、下游拒收看 `receive.a`（`S_FALSE`/失败）。未接入音频测量，音画差字段标“未知/待实测”。
- 复现：`$env:POLARISFLOW_FRC_DEBUG='1'; .\build-frc\renderer\frc\Release\pf-frc-io-check.exe`，随后查看 sync 日志。

### AV-02 flush 并发与拒收计数（已完成）

- **入口闸门与代次**：`Filter` 增加 `generation_`，`Receive` 进入时取代次；`BeginFlush` 先 `flushing_=true`、`++generation_`、`SetEvent(wake_)`，再向下游 `BeginFlush` 解除阻塞，最后在 `pipelineLock_` 内重置 pipeline/基准；`EndFlush` 复位后重新开放入口。`Stop` 同样关闭入口、取消旧批次并唤醒等待。
- **锁内推送、锁外交付**：`onSample`/`onEndOfStream` 在锁内把生成帧**拷贝**到局部列表，释放锁后再 `pace`/`Receive`；因此刷新不必等下游阻塞调用。旧代次在推送后与每帧交付前各检查一次，取消的帧计入 `cancelled_` 且不发送。
- **结果分类**：`deliver`/`forward` 返回 `Delivered/S_OK`、`Rejected/S_FALSE`、`Failed`、`Cancelled`。拒收置 `stalled_`，后续样本直接 `S_FALSE`（不计数），直到 `EndFlush`/`Run` 清除；失败只终止当前批次。成功数只统计 `S_OK`，拒收/失败/取消分别计数（`FrcCounters` ABI 未变，`dropped` 为合计，细分见 sync 日志）。
- **自动测试**：`flushDuringDelivery`（下游 `Receive` 内屏障，另一线程 `BeginFlush` 2 s 内完成、无死锁、刷新后只出现新段像素）与 `rejectionStopsSending`（第 2 个交付被拒只计 1 次成功、后续样本停止、刷新后恢复）。`pace` 屏障无法在测试里稳定构造（独立 MPC-VR 未运行时拒收样本），留待 AV-05 实播观察，生产代码已用事件唤醒。

### AV-03 调度时钟（已完成，实播验证并入 AV-05）

- **时基公式**：新增 `renderer/frc/timing.hpp` 的 `Presentation`：`due = Run.tStart + (samplePTS − NewSegment.start) / rate`。`Run` 保存 `tStart`，`onNewSegment` 保存段起点与 rate；刷新、停止、换钟时清空，`Run` 重新建立。首次到达时间不再是基准，只在 `Run/NewSegment` 缺失时作为**降级**锚点（sync 日志中表现为无 `late` 事件）。
- **唯一调度者**：`innerInGraph_`（内层在图中、自己等时钟）时 wrapper 不 `pace`；无 `clock_` 时不等待（降级路径，不补偿固定延迟）。透传 `forward` 现在也走同一 `pace`，避免“插帧有节拍、透传抢跑”。
- **提交晚点**：同一时钟域内 `late = now − due`，在 `pace` 退出时写 `late` 事件（100 ns 单位，日志换算为 ms）；它只表示“相对图起点晚提交”，不是音画差，音画差留给 AV-05 实测。
- **自动测试**：`timingFormula` 覆盖段起点映射到 tStart、41.67 ms 帧间隔、2×/0.5×、负 PTS 预滚、`lateBy` 同钟域、以及与到达时刻无关；发现负 PTS 与变速时先按公式输出（策略细化在 AV-04）。
- **未测**：假时钟注入 0/40/80 ms 首帧延迟的整图测试仍受“独立 MPC-VR 空闲拒收”限制；实播的 `pace`/`late` 行为在 AV-05 用 sync 日志与真实音频对照验证。

  **2026-12-13 实播修正**：拖动后 LAV 的样本时间戳回到 **0 起的流时间**，`NewSegment.start` 只表示该零点的媒体位置。原公式 `tStart + (media − segment)/rate` 会把拖动后的视频判定为晚 5–14 s（sync 日志可复现）。已改为 `tStart + media/rate`；同机同一片段四下拖动实测 `late` 中位数 0 ms、P95 2 ms、拖动后最大 18 ms，`receive` 全部 `S_OK`。

### AV-04 缺戳、预滚、断点与变速（已完成，实播并入 AV-05）

- **缺戳回推**：段内按样本序号计数；首个有效 PTS 出现时 `base = PTS − index × 源帧长`，此前生成的帧暂存（上限 240 帧）并随基准一起补发；全部无戳时在 EOS 或超限时显式降级为 `base = 0` 并写 `source: no timestamps` 日志。刷新、停止、`NewSegment` 都清空基准与暂存，**不会沿用上一段**的时间。
- **断点/缺帧/VFR**：输入间隔为负、超过 1.5× 或低于 0.5× 源帧长时视为断点——重置 pipeline 并以当前帧重新锚定，跨断点不插值；连续 3 次触发则本段改用透传并写 `variable frame intervals` 日志（明确降级，不静默漂移）。
- **预滚/不连续**：输出时间戳为负的帧设置 `IsPreroll`；每段/每个断点后的首个输出设置 `IsDiscontinuity`，测试 sink 已记录这两个标志。
- **变速**：`NewSegment(rate)` 只用于 `Presentation.due` 的时钟换算（`/rate`），样本时间戳本身不缩放，避免重复应用；`timingFormula` 覆盖 2×/0.5×。
- **自动测试**：`timestampRecovery` 覆盖前 1/2 帧无戳回推、全部无戳降级、负 PTS 预滚标志、2 s 跳变不插值且带 discontinuity、上一段 5 s 基准后新段按 40 s 回推不复用旧基。
- **未测**：真实 VFR/可变速率片源与 0.5×/2× 实播表现仍在 AV-05 验证；`24→60`、`24000/1001→60000/1001` 整序列由既有 `fractionalRate`/`segmentSwitch` 覆盖。

### AV-05 实播同步验收（按时间顺序，最终状态见本节末）

- **自动测试**：`filter-graph`、`filter-dll`、`filter-graph-io`、`filter-renderer`、`filter-mpcvr` 等 9/9 通过。
- **实播**：PotPlayer + LAV + MPC-VR 播放 `syncflash40.mp4`（24000/1001→60000/1001，带同步白闪与 1 kHz 短音），插帧与透传均正常出声、零丢帧；本机 4 次拖动。
- **实播发现的真实缺陷**：拖动后 LAV 样本 PTS 从 0 重新计时，原调度公式多减 `NewSegment.start`，导致视频被判晚 5–14 s、不再按图时钟等待。修复（`78c466d`）后 sync 日志：`late` 中位数 0 ms、P95 2 ms、拖动后单帧最大 18 ms、`receive` 全部 `S_OK`。
- **稳态音画对照**（同进程窗口探针 + WASAPI loopback，10 次事件）：首样本法均值 +9.9 ms，但两模式采样率不同（透传 ~48 Hz、插帧 ~31 Hz）；改用阈值穿越插值后配对差均值 **+0.7 ms**、中位 +2.8 ms，逐事件 P95 24.2 ms。
- **拖动后的音画对照**（4 次拖动、12 次事件全部配对）：阈值穿越法均值 **+1.3 ms**、稳定期 +2.5 ms，逐事件 P95 20.0 ms（稳定期 19.0 ms）。
- **Codex 只读复审**（2026-12-13）确认 78c466d 的流时间修复正确，但判定 AV-05 不能通过：逐事件 P95 仍高于 16.68 ms，事件身份/音频包时间/抓取时刻尚未校准。复审指出的边界缺陷已修（`c0e981b`）：透传等待后代次复查、旧代次交付不污染新段、Flush 后不重新 Run 仍保留降级节拍、第三次 VFR 降级与 EOS、段内单帧缺戳、pending 内存上限、拒收后 EOS。
- **结论**：系统性延迟约 1–3 ms 且拖动前后不漂移，但测量链路精度不足以按任务书字面判据通过；当时 AV-05 待补测。下一步按复审建议改用 PresentMon/ETW 与原生 WASAPI 包 QPC 建立可校准时间轴。
- **复审遗留（未修，按优先级）**：① 变速 `due/rate` 可能与上游已按 rate 打戳的 PTS 重复缩放，需 0.5×/2× 实播抓 PTS 验证；② `late` 是 pace 退出晚点，不等于 Receive 前晚点，且日志已截断到 ms；③ Trace 固定 8192 条，约 31 s 即溢出，30 min 观察需要分段/低频聚合；④ pending 超限降级后零基准不会在后续有效 PTS 时恢复；⑤ 输入 `IsPreroll`/`IsDiscontinuity` 只进日志，未参与配对与输出标志决策；⑥ 换钟时 `clock_` 裸指针生命周期与 `pace` 并发。
- **测量升级进展**：wrapper 已加 `present`（QPC+Y 均值+PTS）与 `Receive` QPC；本机 PresentMon 与 loopback 已接入。Codex 复审指出 `CPUStartQPCTime` 语义、PID 会话选择、透传 PTS=0、白闪分段与音频配对问题，已按建议重写 `tools/pm_av_compare.py`（`P=C+CPUBusy`、Receive 窗口、迟滞白闪、歧义输出）。复算得到插帧 +16.2 ms、透传 +18.5 ms（相对 −2.3 ms），但 `FRAME_IDENTITY_AMBIGUOUS`——PresentMon 无内容身份，**仍不能作为 AV-05 证据**；下一步需固定刷新率对照，或在真实 Present 处记录 frame_id（受“禁止改 MPC-VR 子模块”约束，需决策），或外部光声采集。
- **验收口径调整（2026-12-13，用户确认）**：AV-05 的稳定期判据改为**插帧相对透传的新增偏差均值/中位数 ≤ 16.68 ms**，逐事件 P95 保留为测量边界参考（30 Hz 窗口采样本身即可产生约 24 ms 的逐事件量化）。在此口径下：阈值穿越法稳态 **+0.7 ms**、拖动 **+1.3 ms**、拖动稳定期 **+2.5 ms**；PresentMon 候选估计相对 **−2.3 ms**（帧身份未证明，仅作交叉参考）。三项均远低于 16.68 ms。
- **拖动矩阵（已补）**：前跳/后跳/暂停拖动/连续拖动各 10 次（2 批 × 5），透传与插帧同素材同动作。稳定期加权均值分别为 **+1.96 / −4.31 / −3.65 / −2.42 ms**，四类合计 **−2.10 ms**，全部低于 16.68 ms；逐事件 P95 14–26 ms 仍属窗口采样量化。方法见表见 [av-sync-method.md §3.7](av-sync-method.md)。
- **30 min 观察**：第一次长播（循环 120 s 素材）因素材自身的视频/音频事件周期差（2.002 s vs 2.000 s，每事件约 2–3 ms）在 30 min 内累计约 1.7 s，**不能用于判断播放器漂移**；已生成音频周期 2.002 s 的对齐素材并重跑，完成后汇报分段偏差与漂移斜率。`lessRedraws` 实验为负面（Present 仍 120 Hz）。

### AV-05 交接状态（2026-12-13，长播被用户终止）

- **已完成**：AV-01（段切换测试与事件环）、AV-02（代次/刷新/拒收）、AV-03（流时间调度与 `late`）、AV-04（缺戳/断点/VFR/标志）、实播发现的二次扣减缺陷修复、四类拖动矩阵（各 10 次）、PresentMon/QPC 观测与离线匹配器、负面实验（`lessRedraws`）记录。
- **未完成**：对齐素材的 30 min 长播在 2026-12-13 被用户终止，仅完成自动测试、矩阵与短时采集；**物理屏幕/扬声器端到端延迟未标定**（当前只覆盖 Windows 显示事件与音频端点），RX 590 未实机验证。
- **结论**：按用户确认的均值/中位口径，同步指标（矩阵四类合计 −2.10 ms、稳态 +0.7 ms）已达标；按任务书完整清单，缺少 30 min 观察，因此 AV-05 仍**不关闭**。
- **后续** 补齐对齐素材连续 30 min 记录，保留短测和长测各自的采集条件。
- **相关提交**：`ced94ef`、`db13cc8`、`5257293`、`d4bbd50`、`78c466d`、`c0e981b`、`b12507b`、`d3cda55`、`251d983`、`3a79245`、`d285711`、`d1845a5`、`637eec8`、`c0aa16a`。

## B OSD（2026-12-13 起）

- **授权**：用户明确选择“直接开始 OSD-01”，即接受 AV-05 长播未完成的风险；AV-05 保持待实测，不作为 OSD 的阻塞。
- **OSD-01 统计接口（已完成）**：保留 `IFrcStatus`，新增 `IFrcSnapshot`（`size/version/valid` + 单位明确的只读快照）；路径区分插帧/透传/P010 直通，计数、`pace` 晚点、内层 `IQualProp` 与帧率各有有效位；生产路径的音画差保持“未知”。设计与字段表见 [osd.md](osd.md)。
- **测试**：`snapshotApi` 覆盖插帧路径、P010 直通（`bits=10` 且不显示插帧）、关闭插帧、过小 buffer；`filter_renderer` 验证渲染器模式的路径/计数与音画差未知。9/9 通过。
- **后续** 按 [OSD 记录](osd.md) 补齐浮层与诊断页面验收，继续性能和算法视图。

### OSD-02 常驻简版（预览/属性页部分完成）

- 快照升级 v2：分辨率/步长/半径/后端；`renderer/frc/osd.hpp` 统一格式化“路径、格式、帧率、in/out/rejected、绘制、刷新率、late、A/V、半径”；未知值显示“—”。
- 属性页读取 `IFrcSnapshot` 并追加四行摘要；`pf-preview` 在窗口底部保留 56 px 状态条，用 GDI 绘制同样四行。
- 测试：`snapshotApi` 与 `filter_renderer` 覆盖 v2 字段；全套 9/9。
- **分层浮层**：`renderer/frc/overlay.hpp` 的 `OsdOverlay`（分层、点击穿透、不抢焦点、跟随 owner），预览 `--overlay` 播放正常；`--overlay-selftest` 全部检查 PASS。
- **渲染器接入**：`POLARISFLOW_OSD=1` 启动专用 OSD 线程；owner/偏移来自内层 `IVideoWindow`/`IBasicVideo`，500 ms 节流更新，F2（`POLARISFLOW_OSD_HOTKEY` 可改）切换，`Stop` 隐藏、析构 join。`filter_renderer` 已验证窗口样式、不抢焦点与销毁；9/9。
- **PotPlayer 实测**：浮层窗口存在且 `exstyle` 正确、主窗口仍是播放器；`POLARISFLOW_OSD_HOTKEY=120`（F9）可见性 True→False→True；关闭播放器后窗口销毁。后续全屏记录见下项。
- **几何跟随**：窗口播放 `dest=0,56` → `place=5,1036`；缩放到 900×620 后 `dest=0,13` → `place=155,258`；`Alt+Enter` 全屏 `dest=0,80 2560x1440` 浮层可见，退出恢复。同进程 `请求==实际`，DPI 一致；截图/字幕样式仍未做。

### OSD-03 数据层与诊断窗口（已完成）

- 新增 `IFrcDiag`：分段 timeline、异常/手动 ±5 s 环形记录（最多 8 条）、JSON/CSV 文本导出、`MarkNow`。
- 自动触发：拒收/失败/`late>50 ms`；flush/NewSegment/EOS/Stop 记录边界；4096 条环形事件。导出不含路径/片名/影音内容。
- `pf-preview --diag-export <前缀>` 实测生成 timeline/record 的 JSON+CSV；隐私扫描无路径/片名；`diagnosticsApi` 通过，9/9。
- 已完成：诊断窗口分段条/记录浏览、JSON/CSV 导出、`diagnosticsReplay` 回放回归；仅剩截图与字幕/跨屏验收。
- 浮层跟随情况见 OSD-02 记录。待补字幕避让、跨屏、不可用回退和截图验收。

## C v0.4.0 状态汇总（2026-12-13）

- **已发布**：v0.4.0 便携包（GitHub Release）；CTest 11/11。
- **已完成**：CP-01（配置事务/热应用/设备丢失/持久化）、CP-02（分页属性页与锁定/延迟保存）、CP-03（实例发现、通道读写、断连撤销、诊断/算法/预设、交互面板）、OSD-01…05。
- **保持开放/未完成**：
  - AV-05：对齐素材连续 30 min 长播、物理端到端延迟；
  - RX 590 实机性能与画质；
  - OSD 浮层截图、字幕避让、跨屏 DPI；
  - CP-03 托盘快捷（暂缓）；
  - AB-01 暂停擦除（已暂停，未进入发布）；
  - M7 增强与高精度色度。

# AV 同步测量方法与本机记录（2026-12-13）

AV-05 要求真实音频与视频对照，不能用“零丢帧”代替。本文件记录本机可复现的采集方法、已取得的数据和未能完成的部分，供复审与后续补测。

## 1. 素材

`build-frc/syncflash40.mp4`（本地生成，不入库）：

- 24000/1001 fps、640×360、40 s；每 2 s 一次白闪（0.3 s）与 1 kHz 短音（0.15 s）同时开始；
- 24→60 插帧路径可覆盖，8-bit H.264，LAV 输出 NV12。

生成命令：

```powershell
ffmpeg -f lavfi -i "color=c=black:s=640x360:r=24000/1001:d=40" `
       -f lavfi -i "aevalsrc='if(lt(mod(t\,2)\,0.15)\,0.5*sin(2*PI*1000*t)\,0)':s=48000:d=40" `
       -vf "drawbox=x=0:y=0:w=iw:h=ih:color=white:t=fill:enable='lt(mod(t\,2)\,0.3)'" `
       -c:v libx264 -preset veryfast -pix_fmt yuv420p -c:a aac -b:a 128k -shortest build-frc/syncflash40.mp4
```

## 2. 采集链路

- **音频**：WASAPI loopback（`soundcard` 包，`sc.get_microphone(default_speaker, include_loopback=True)`），48 kHz 立体声，录制开始记 `time.time()`。
- **视频**：`ffmpeg -f gdigrab -framerate 60 -i desktop` 录屏；gdigrab 日志里的 `start: <epoch>` 给出绝对起始时间。逐帧亮度用 `ffmpeg ... -vf scale,format=gray` 提取，白闪起点按亮度阈值和最小持续时长判定。
- **对齐**：`offset_i = (video_epoch + video_onset_i) − (audio_epoch + audio_onset_i)`，正值表示视频晚。两种模式使用同一脚本、同一顺序（先音频 300 ms 再视频），系统误差在相对比较中抵消。
- 辅助：sync 调试日志（`POLARISFLOW_FRC_DEBUG=1`）记录 `run/tStart`、`segment`、`flush`、`pace`（media、due、等待 ms）与 `late`（now−due，同钟域）。

## 3. 已取得的数据

### 3.1 稳态（无拖动，60 fps 屏捕，19 次事件）

| 模式 | 绝对偏差均值 | 说明 |
| --- | ---: | --- |
| 透传 | 56.0 ms | 含采集起点/设备延迟的常量偏置 |
| 插帧 | 59.9 ms | 同上 |
| **相对新增** | **+3.8 ms** | 小于一个 60 fps 输出周期（16.68 ms） |

逐事件差值受 60 Hz 屏捕相位量化影响，P95 约 27 ms，不能直接当作 A/V 误差；均值/中位数是更可靠的估计。两次采集的漂移斜率相同（≈0.9 ms/s），说明漂移来自采集时钟而非播放器。

### 3.2 拖动后的视频侧（sync 日志，四次拖动）

修复 `due = tStart + 样本流时间` 之后：

| 指标 | 数值 |
| --- | ---: |
| `late` 中位数 | 0 ms |
| `late` P95 | 2 ms |
| 拖动后单帧最大 `late` | 18 ms |
| `pace` 等待最大值 | 19 ms |
| `receive` | 全部 `S_OK` |

修复前同场景 `late` 为 5–14 s：LAV 拖动后样本 PTS 从 0 重新计时，原公式多减了一次 `NewSegment.start`，导致视频被判定为严重迟到而不再按图时钟等待。

### 3.3 同进程窗口探针（绕开录屏遮挡）

桌面上 DSH/终端会遮挡 PotPlayer，gdigrab 全屏与窗口捕获都不可靠。改用 `tools/sync_probe.py`：同一个 Python 进程里用 `PrintWindow(PW_RENDERFULLCONTENT)` 抓 PotPlayer 窗口的亮度，同时用 WASAPI loopback 录系统音频，两者共用 `perf_counter` 时钟。约 30 fps 亮度采样（433×340 窗口）、10 ms 音频 RMS 块；`/` 键由探针自己用 `keybd_event` 发送，播放器关闭“记忆进度”。

**稳态**（20 s，10 次白闪/蜂鸣配对）：

| 模式 | 视频−音频均值 | P95（逐事件绝对值） |
| --- | ---: | ---: |
| 透传 | +3.8 ms | 19.2 ms |
| 插帧 | +13.6 ms | 30.5 ms |

**拖动**（24 s，右跳 2 次 + 左跳 2 次，12 次事件全部配对）：

| 统计 | 透传 | 插帧 | 配对差（插帧−透传） |
| --- | ---: | ---: | ---: |
| 均值 | −3.2 ms | +7.6 ms | **+10.7 ms** |
| 中位数 | — | — | **+11.8 ms** |
| 稳定期均值（剔 seek±1/2 s，6 事件） | — | — | **+12.3 ms** |
| 逐事件 P95 绝对值 | 48.3 ms | 62.7 ms | 31.0 ms |
| 最大绝对值 | 81.4 ms | 87.7 ms | 36.6 ms |

读法：插帧相对透传的**系统性**视频延迟约 **10–12 ms**，在拖动前后一致，且小于一个 60 fps 输出周期（16.68 ms）；逐事件 P95（26–31 ms）主要来自 30 Hz 亮度采样网格（33 ms）与 seek 瞬态，不是持续漂移（差值正负都有）。按任务书“稳定期相对透传新增偏差绝对值 P95 ≤ 16.68 ms”的字面要求，本采集的逐事件 P95 仍超标，需要更高采样率或更多事件才能收紧；但系统性偏移已可判定在门槛内。

### 3.4 仍缺的验收项

- 拖动矩阵要求前跳/后跳/暂停拖动/连续拖动各 10 次，本轮只有 2+2 次；
- 30 min 连续播放观察未做；
- 逐事件 P95 受 30 Hz 采样限制，严格判据需要 60 Hz 以上的独立观测（或更多事件取均值）。

因此 AV-05 仍标“待实测”，OSD 不启动；上述数据已足够定位并验证 `due` 的流时间修复。

### 3.5 方法修正（Codex 复审后）

Codex 只读复审复算了四份原始 JSON，发现两种模式的亮度采样率并不相同：

| 文件 | 样本数/时长 | 平均采样率 | 间隔中位数 |
| --- | ---: | ---: | ---: |
| 透传稳态 | 969 / 20 s | 48.45 Hz | 17.69 ms |
| 插帧稳态 | 611 / 20 s | 30.55 Hz | 33.35 ms |
| 透传拖动 | 1159 / 24 s | 48.29 Hz | 17.64 ms |
| 插帧拖动 | 734 / 24 s | 30.58 Hz | 33.34 ms |

这解释了 3.3 里约 10 ms 的差异：首样本法在两边的采样滞后不同。改用**阈值穿越插值**估计起点后：

| 统计 | 稳态 | 拖动（全部 12 事件） | 拖动稳定期（6 事件） |
| --- | ---: | ---: | ---: |
| 配对差均值 | +0.7 ms | +1.3 ms | +2.5 ms |
| 中位数 | +2.8 ms | +2.5 ms | +3.2 ms |
| 逐事件 P95 绝对值 | 24.2 ms | 20.0 ms | 19.0 ms |

同时修正 3.3 的口径：拖动全部 12 事件的 P95 是 26.4 ms，31.0 ms 是“稳定期 6 事件”子集（首样本法）。

结论：插帧相对透传的**系统性**延迟约 1–3 ms，但现有采集链路的逐事件 P95（19–24 ms）仍高于 16.68 ms，且事件按数组下标配对、音频只有起点共钟、抓取时间记录在真正取图之前。Codex 判定 **AV-05 不能通过**；建议改用 **PresentMon/ETW 显示事件 + wrapper 帧身份（QPC） + 原生 WASAPI `GetBuffer` 的 `pu64QPCPosition`** 建立可校准时间轴，再做矩阵与长播。

2026-12-13 用户确认调整 AV-05 统计口径：**稳定期相对透传的新增偏差以均值/中位数 ≤ 16.68 ms 为准**，逐事件 P95 仅作测量边界参考。按此口径，上表三种估计（+0.7 / +1.3 / +2.5 ms）均达标；但拖动矩阵与 30 min 观察仍是 AV-05 的未完成部分。

复审同时指出的边界缺陷已修复（提交 `c0e981b`）：透传等待后代次复查、旧代次交付不得改写新段标志、Flush 后不重新 Run 仍保留降级节拍、第三次 VFR 降级直接透传且 EOS 不再补旧尾帧、段内单帧缺戳不误判断点、pending 上限从 240 帧降到 32 帧、拒收后的 EOS 不再交付。另修正：AV-04 的跳变测试实际是 0.2 s（`416667 → 2416667`），不是文档原先写的 2 s。

### 3.6 PresentMon + QPC 管线（已接通，配对待校准）

按复审建议补了两处观测，代码在 `POLARISFLOW_FRC_DEBUG=1` 下生效：

- wrapper 每交付一帧写 `present` 事件：`QPC(ms) + Y 均值 + 输出 PTS`，用于识别白闪帧；
- `Receive` 前后记录 QPC，实测 MPCVR 的 `Receive` 中位 0.59 ms、P95 8.25 ms、最大 536 ms——多数异步，少数等待，不能把 `Receive` 当作显示时刻。

本机已有 PresentMon（`C:\Program Files\AMD\CNext\CNext\PresentMon-x64.exe`），可输出 `CPUStartQPCTime`、`DisplayLatency` 等字段；Python `perf_counter` 与 QPC 实测只差 7.5 µs，loopback 音频可直接换算到 QPC。联合采集一次 20 s：

| 模式 | wrapper presents | PresentMon 行数 | 白闪 | 蜂鸣 |
| --- | ---: | ---: | ---: | ---: |
| 插帧 | 1206 | 2098 | 12 | 10 |
| 透传 | 491 | 2114 | 12 | 11 |

PresentMon 行数约为交付帧数的 2 倍（混入播放器 UI/合成呈现），最近邻匹配还不能保证帧身份，因此**暂不引用**由此得到的偏差数字。`tools/pm_av_compare.py` 已固化这套分析，下一步需要：

1. 识别真正的视频交换链（按 `SwapChainAddress`/`PresentRuntime`/`PresentMode` 分组或去重 1 ms 内的同一 Present）；
2. 用 wrapper 的 QPC 与 PTS 建立帧身份（而不是仅按时间最近）；
3. 校准音频起点后，再对透传/插帧各跑稳态与四类拖动。

离线拆解与 Codex 复审进一步修正了匹配语义：

- PresentMon 行距中位数 **8.3 ms**（120 Hz）：插帧每帧约 2 个显示周期、透传约 5 个，不能靠固定奇偶行去重；
- `CPUStartQPCTime` 是 CPU 帧工作起点，不是 Present 调用时刻，应使用 `P = CPUStartQPCTime + CPUBusy` 作为候选；
- 同一日志里有多个 session，必须按 PID + 交换链选择（插帧 50204，透传 39864）；
- 透传的 `present` 事件此前把 PTS 写成 0（已在代码中修正）；
- 白闪要按“黑→白”迟滞和媒体 PTS 连续性分段，启动阶段的长阻塞会把第一次白闪拆成两段；
- 音频应按媒体事件编号配对，而不是最近时钟贪心。

按上述规则重写 `tools/pm_av_compare.py`（PID 选择、`P` 语义、迟滞白闪、Receive 时长限定候选窗口、歧义输出）后，对同一批数据得到：

| 模式 | 白闪 | 唯一候选 | 歧义 | 未匹配 | 配对偏差均值 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 插帧 | 11 | 6 | 2 | 3 | +16.2 ms |
| 透传 | 11 | 7 | 1 | 3 | +18.5 ms |

相对差约 **−2.3 ms**，但工具输出 `FRAME_IDENTITY_AMBIGUOUS`：PresentMon 没有内容身份，无法证明唯一候选对应的就是白闪画面。Codex 复算给出的候选值（+0.52 ms 相对）同样不能作为证据。**这套数据仍然不能判 AV-05 通过**，只能说明匹配器已按正确的 Present 语义工作、剩余问题是帧身份。

下一步（按 Codex 建议排序）：固定刷新率/减少重绘做对照；或在真实 Present 处记录 `frame_id`（需要改 MPCVR 二进制，任务书禁止改子模块，需另行决定）；或采用光电传感器/外部采集做最终验收。

匹配器现在带合成数据自检：`python tools/pm_av_compare.py --selftest`。测试构造 10 次白闪、每帧两次 8.33 ms 间隔的 Present、已知 25 ms 视频延迟，匹配器恢复出 10 个唯一候选、均值 28 ms（在 ±5 ms 容差内）。自检只验证匹配逻辑与窗口/歧义处理，**不验证真实帧身份**。

**减少重绘实验（负面）**：MPCVR 暴露 `IExFilterConfig::Flt_SetBool("lessRedraws")`，包装器通过 `POLARISFLOW_FRC_LESS_REDRAWS=1` 在内层创建后调用（日志 `connect: inner lessRedraws hr=0x00000000` 证明生效）。实测 PresentMon 仍是 120 Hz 节奏（约 115 行/秒 vs 60 帧/秒交付），没有把每帧降为一次 Present，因此不能借此解决帧身份。该开关保留为实验项（默认关闭）。

## 4. 复现脚本（构建目录，未入库）

- `build-frc/capture_audio.py`：loopback 录音并写 `epoch`。
- `build-frc/capture_av.ps1`：启动 PotPlayer、最大化、按 Home 回到起点、同时录音与录屏。
- `build-frc/analyze_pts.py`：按 ffprobe 帧时间戳提取白闪起点与音频起点。
- `build-frc/av_report.py`：绝对时间对齐并输出统计。
- `build-frc/summarize_sync.py`：汇总 sync 日志的 `late`/`pace`/`receive`。
- `tools/sync_probe.py`：同进程窗口亮度 + loopback 探针（需 `soundcard` 包）。
- `tools/sync_compare.py`：两组探针结果的逐事件配对统计（`--seeks` 剔除拖动瞬态）。

## 5. 后续补测建议

1. 使用一台**独立采集设备**（手机/相机拍屏幕与扬声器，或采集卡拆分 HDMI 与音频）避免桌面窗口遮挡与 60 Hz 量化。
2. 或在无交互的专用桌面上运行：关闭 DSH GUI/终端前台抢占，PotPlayer 固定窗口置顶，禁用“记住播放位置”。
3. 拖动矩阵（前跳/后跳/暂停拖动/连续拖动各 10 次）建议用脚本发送 `Right/Left` 并在采集旁记录按键时刻，按时间段分别统计首事件、恢复后 2–5 s 与 60 s。
4. 30 min 长播观察单独执行，记录 `late` 漂移与渲染跳帧。

在取得可信的拖动后音频证据之前，AV-05 保持“待实测”，OSD-01～05 不启动。

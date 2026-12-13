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

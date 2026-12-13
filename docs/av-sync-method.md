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

### 3.3 拖动后的音画对照：未完成

多次尝试用屏捕 + loopback 测量拖动后的 A/V 偏差，但本机窗口被前台窗口（DSH GUI/终端）遮挡、PotPlayer 还会恢复上次进度，视频侧白闪检出数（5–6）与音频（13）不匹配，数据不可用。**因此 AV-05 不能判通过**，只能记录“稳态初步通过、拖动音画待实测”。

## 4. 复现脚本（构建目录，未入库）

- `build-frc/capture_audio.py`：loopback 录音并写 `epoch`。
- `build-frc/capture_av.ps1`：启动 PotPlayer、最大化、按 Home 回到起点、同时录音与录屏。
- `build-frc/analyze_pts.py`：按 ffprobe 帧时间戳提取白闪起点与音频起点。
- `build-frc/av_report.py`：绝对时间对齐并输出统计。
- `build-frc/summarize_sync.py`：汇总 sync 日志的 `late`/`pace`/`receive`。

## 5. 后续补测建议

1. 使用一台**独立采集设备**（手机/相机拍屏幕与扬声器，或采集卡拆分 HDMI 与音频）避免桌面窗口遮挡与 60 Hz 量化。
2. 或在无交互的专用桌面上运行：关闭 DSH GUI/终端前台抢占，PotPlayer 固定窗口置顶，禁用“记住播放位置”。
3. 拖动矩阵（前跳/后跳/暂停拖动/连续拖动各 10 次）建议用脚本发送 `Right/Left` 并在采集旁记录按键时刻，按时间段分别统计首事件、恢复后 2–5 s 与 60 s。
4. 30 min 长播观察单独执行，记录 `late` 漂移与渲染跳帧。

在取得可信的拖动后音频证据之前，AV-05 保持“待实测”，OSD-01～05 不启动。

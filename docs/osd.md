# OSD 接口、浮层与诊断记录

实施顺序见 [开发清单](deepseek-tasks.md)。AV-05 长播仍待补测，OSD 已独立推进。

## 1. 接口与 ABI

- **保留** `IFrcStatus::Read(FrcCounters*)`（IID `8d51c2a4-…`）不改；属性页继续使用它。
- **新增** `IFrcSnapshot::Read(FrcSnapshotV1*)`，IID `5e2b8d31-7a44-4c19-9f62-18d47b03a651`。
- 调用方在 buffer 里设置 `size` 与 `version`：`size=0` 表示“按当前版本填充”，小于结构体大小时返回 `E_INVALIDARG`，避免 ABI 误读。
- 快照只读、线程安全：计数字段走原子量，路径/格式/帧率在 `pipelineLock_` 内复制。

## 2. 快照字段

| 字段 | 单位/取值 | 有效位 |
| --- | --- | --- |
| `size`/`version` | 快照结构体大小、当前版本 2（类型名仍为 FrcSnapshotV1） | 始终 |
| `path` | `frcPathUnknown/Passthrough/Interpolated/TenBitPassthrough` | `frcValidPath` |
| `bits` | 8 / 10 / 16 | `frcValidPath` |
| `framesIn/Out/rejected/failed/cancelled` | 帧数 | `frcValidCounters` |
| `lateLastUs/lateMaxUs/lateSamples` | µs，pace 退出相对 `due` 的晚点 | `frcValidLate` |
| `framesDrawn/framesDroppedInRenderer/jitterMs/syncOffsetMs` | 内层 MPC-VR `IQualProp`，值为 0 时也可能表示“不可用” | `frcValidRenderer` |
| `sourceNum/Den、targetNum/Den` | 有理数帧率 | `frcValidRates` |
| `audioVideoUs` | 生产路径不测量，永远置 0 | `frcValidAudioVideo`（不置位） |
| `sampleQpc100ns` | 快照时刻，100 ns | 始终 |

约定：**没有有效位的字段一律显示“—”**，不能把 0 当作测量结果。特别是：

- P010/P016 输入时 `path` 为 `frcPathTenBitPassthrough`，`bits=10/16`，UI 不应显示“插帧中”；
- 内层未创建或 `IQualProp` 不可用时，`framesDrawn` 等无效；
- `IQualProp::get_AvgSyncOffset()==0` 在无参考时钟时可能表示不可用，UI 需结合有效位显示；
- `audioVideoUs` 只有在未来接入真实音画测量后才置有效位。

## 3. 实现位置

- 声明：`renderer/frc/filter.hpp`（`FrcSnapshotV1`、`frcSnapshotId`、`IFrcSnapshot`、有效位与路径枚举）。
- 实现：`renderer/frc/filter.cpp` 的 `Filter::Read`；`QueryInterface` 增加新 IID；`pace` 的退出晚点累计 `lateLastUs_/lateMaxUs_/lateSamples_`；渲染器模式通过本地 IID 查询内层 `IQualProp`（不改 MPC-VR 子模块）。
- 测试：`tests/filter_graph_io.cpp` 的 `snapshotApi`（插帧路径、P010 直通、关闭插帧、过小 buffer）；`tests/filter_renderer.cpp` 验证渲染器模式路径与计数、`audioVideoUs` 保持未知。

## 4. 后续 OSD 任务

| 编号 | 内容 | 依赖 |
| --- | --- | --- |
| OSD-02 | 预览、属性页、PotPlayer 浮层和几何跟随已实现。补截图、字幕避让及跨屏 DPI | OSD-01 |
| OSD-03 | 时间线与 JSON/CSV 导出已实现。补浏览页和回归样例生成 | OSD-01、AV 事件 |
| OSD-04 | 性能页（打包/上传/搜索/回读/合成/等待/Present 分列）——**已实现 lock/generate/deliver/pace；其余因缺数据源显示“—”** | OSD-01、GPU 计时 |
| OSD-05 | 算法页（相位、矢量、残差、置信度、切镜、ROI 冻结）——**已实现前五项；ROI 冻结未支持** | OSD-01、离线对照 |

OSD-01 只提供数据；不改变渲染、不引入图形依赖。

## 5. OSD-02 进展（预览/属性页）

- 快照升级到 **v2**：追加分辨率、步长、balanced 半径、后端字符串（`frcValidBackend`）。
- `renderer/frc/osd.hpp` 提供统一格式化：路径（interp/pass/10-bit pass）、格式（NV12/P010/P016）、源/目标帧率、in/out/rejected、绘制数、显示器刷新率（系统查询，失败显示“—”）、`late`、A/V（恒为“—”）、半径与步长。
- 属性页 `Page::Activate` 现在同时读取 `IFrcStatus` 与 `IFrcSnapshot`，在计数信息后追加四行 OSD 摘要。
- 预览工具 `pf-preview` 在窗口底部保留 56 px 状态条，每秒把同一四行文本用 GDI 绘制；视频子窗口只占上方区域。
- 自动测试：`snapshotApi`（v2 字段、路径、后端、半径、过小 buffer）与 `filter_renderer`（渲染器路径/分辨率/后端）通过，全套 9/9。
- **分层浮层（已实现并自检）**：`renderer/frc/overlay.hpp` 提供 `OsdOverlay`：`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW`，`WM_NCHITTEST` 返回 `HTTRANSPARENT`，`WM_MOUSEACTIVATE` 返回 `MA_NOACTIVATE`，跟随 owner 客户端左上角。
- 预览工具新增 `--overlay`（播放时在视频窗口上显示同一四行）与 `--overlay-selftest`。自检输出：`layered=1 transparent=1 noactivate=1 stoleFocus=0 clickThrough=1`，判定 PASS；`--overlay` 播放 6 s 正常结束。
- **渲染器接入（已实现）**：`POLARISFLOW_OSD=1` 时 `Filter::configure` 启动 `OsdThread`（专用线程创建/销毁窗口、处理热键）。owner 取内层 `IVideoWindow::get_Owner`，左上角偏移取 `IBasicVideo::GetDestinationPosition`；每次交付节流 500 ms 推送快照，`Stop` 隐藏、析构 `join` 线程。默认热键 **F2**，可用 `POLARISFLOW_OSD_HOTKEY=<虚拟键码>` 覆盖（如 `113` 为 F2）。
- **测试**：`filter_renderer` 设置 `POLARISFLOW_OSD=1`，验证浮层窗口存在、`WS_EX_LAYERED/TRANSPARENT/NOACTIVATE`、不抢焦点，并在 `Stop` + `Release` 后确认窗口销毁；全套 9/9。
- **PotPlayer 实播验证（2026-12-13）**：部署最新 `.ax` 后带 `POLARISFLOW_OSD=1` 播放，`EnumWindows` 找到 `PolarisFlowOsdOverlay`，`exstyle=0x80800A8`（LAYERED/TRANSPARENT/NOACTIVATE/TOPMOST/TOOLWINDOW）；设置 owner 后进程主窗口仍是 PotPlayer。`POLARISFLOW_OSD_HOTKEY=120`（F9）实测可见性 True→False→True，关闭播放器后窗口计数为 0。
- **缩放/全屏跟随（已实播）**：`updateOsd` 每次从 `IVideoWindow::get_Owner` 与 `IBasicVideo::GetDestinationPosition` 重取 owner/视频矩形；owner 不可见、最小化或目标矩形为 0 时隐藏。
  - 窗口播放：`dest=0,56 600x338` → 内部 `place req=5,1036 actual=5,1036`（owner 客户区原点 5,980）；
  - 程序化缩放到 900×620：`dest=0,13 1340x754` → `place req=155,258 actual=155,258`；
  - `Alt+Enter` 全屏：`dest=0,80 2560x1440`，浮层可见；退出全屏恢复窗口坐标。
  - 同进程内 `请求坐标 == GetWindowRect`，说明放置没有发生 DPI 缩放漂移；外部 PowerShell 查询会受 DPI 虚拟化影响，不能用于像素级验证。
- **字幕避让**：默认左上角，与常见底部居中字幕不重叠；显式字幕区域避让尚未实现。
- **未完成**：浮层截图/视觉验收（当前会话抓屏挂起）、字幕样式/位置可配置、跨显示器切换。

## 6. OSD-03 数据层（已完成）

- **接口** `IFrcDiag`（IID `7c93a2d5-…`）：
  - `GetTimeline(FrcSegmentV1*, capacity, &count, &total)`：每段起止 QPC(ms)、`NewSegment.start`、rate、in/out/rejected/failed/cancelled、`late_max_us`、路径/位深/flags；
  - `GetTimelineText(format, buffer, chars, &required)`：`0=JSON`、`1=CSV`，`buffer=nullptr` 只查询长度；
  - `GetRecordCount` / `GetRecordText`：异常或手动标记的环形记录（±5 s 窗口、最多 8 条），JSON/CSV 文本；
  - `MarkNow()`：立即落下一条手动记录，后续事件继续追加到该记录。
- **触发**：拒收、交付失败、`late > 50 ms` 自动触发；flush/NewSegment/EOS/Stop 记录分段边界；环形事件 4096 条。写入接口只返回文本，**不包含路径、片名或影音内容**。
- **预览导出**：`pf-preview ... --diag-export <前缀>` 在播放结束后写 `<前缀>-timeline.json/csv` 与 `<前缀>-record0.json/csv`，并在第 2 秒调用一次 `MarkNow` 供样例生成。
- **实测样例**（4 s 播放）：
  - `timeline.json`：`{"version":1,"segments":[{"start_ms":4858052944,...,"in":122,"out":301,"late_max_us":6000,"path":2,"bits":8}]}`；
  - `record0.json`：`reason=9`（手动标记），`t0/t1` 相差 10000 ms，事件含分段开始与 mark；
  - 隐私扫描：四个文件中没有 `syncflash`、`.mp4`、反斜杠路径或 `PotPlayer`。
- **测试**：`diagnosticsApi` 覆盖 flush 后新段、时间线 JSON/CSV、`MarkNow` 立即计数与记录 JSON；全套 9/9。
- **未完成**：属性页/浮层里的“分段拖动时间线”可视页面、异常前后 5 s 的 UI 浏览、以及“用一次记录生成可重复的同图回归样例”的自动生成。

## 7. OSD-02P · PotPlayer 实播浮层（待实现）

[交互样稿](potplayer-osd.html) 可本地打开，优先使用仓库已有 bikes 样片，也可自行选择视频。显示的读数均为模拟。此项仅改 PotPlayer 实播，Preview 工具继续承担开发诊断。

- 默认沿用现有启用方式和 F2 显隐。启用后先显示精简版，详情由属性页或可配置快捷键打开。样稿的 D 键仅用于网页演示，不注册为播放器全局热键。浮层无交互按钮，不抢焦点，保持鼠标穿透。
- 左上角距有效视频边缘约 20 DIP，避开黑边与字幕。基准宽 290 DIP，内边距 16 DIP，圆角 12 DIP。深蓝黑半透明底与不透明文字分层绘制。Segoe UI 配微软雅黑，主数字 26 DIP，标签 12–14 DIP，数字等宽对齐。薄荷绿表示插帧，浅蓝表示直通，琥珀色用于异常，颜色旁保留状态文字。
- 精简版只保留路径、输入与目标帧率、分辨率、格式、实际后端。直通时去掉目标倍率和插帧后端。详情补刷新率、算法、收发、拒收、渲染跳帧、提交晚点及实测音画差。缺失值显示“—”。异常提示限时显示，只有真实记录成功才显示标记。禁止把目标帧率当作实测显示率。
- 在 Filter::updateOsd 传递有有效位的结构化快照，经 OsdThread 复制到绘制线程。避免解析四行旧文本。为 OsdOverlay 增加独立绘制入口，保留 setLines 给 Preview。维持 500 ms 数据节流，复用画刷、字体与位图，几何变化和数据刷新分开。拖动、切源、缩放、DPI 变化后重排，窄窗口折叠次要项。
- 验收需提供 PotPlayer 明暗画面、P010 直通、窗口/全屏、100%/150%/200% DPI 对照。测 F2、鼠标穿透、字幕避让、最小化、停止销毁及开关前后交付晚点。网页与 Preview 截图不能替代实播。

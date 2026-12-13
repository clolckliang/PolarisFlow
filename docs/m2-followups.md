# M2 后续任务分工

当前基线：`dev @ 1afcd3a`，PotPlayer + 渲染器包装已实播通过（24→60、vulkan、零丢帧）。以下三项是 M2 收尾。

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

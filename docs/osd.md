# OSD 设计（OSD-01 已实现）

任务来源：`build-frc/codex-osd-plan.md`。2026-12-13 用户明确授权在 AV-05 长播未完成的情况下直接开始 OSD-01；OSD 界面仍按后续任务逐项验收。

## 1. 接口与 ABI

- **保留** `IFrcStatus::Read(FrcCounters*)`（IID `8d51c2a4-…`）不改；属性页继续使用它。
- **新增** `IFrcSnapshot::Read(FrcSnapshotV1*)`，IID `5e2b8d31-7a44-4c19-9f62-18d47b03a651`。
- 调用方在 buffer 里设置 `size` 与 `version`：`size=0` 表示“按当前版本填充”，小于结构体大小时返回 `E_INVALIDARG`，避免 ABI 误读。
- 快照只读、线程安全：计数字段走原子量，路径/格式/帧率在 `pipelineLock_` 内复制。

## 2. 快照字段

| 字段 | 单位/取值 | 有效位 |
| --- | --- | --- |
| `size`/`version` | 结构体大小、当前为 1 | 始终 |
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
| OSD-02 | 常驻简版与播放链显示（预览/属性页先行，再接 PotPlayer 浮层） | OSD-01 |
| OSD-03 | 同步页与异常导出（分段时间线、环形记录、本地 JSON/CSV） | OSD-01、AV 事件 |
| OSD-04 | 性能页（打包/上传/搜索/回读/合成/等待/Present 分列） | OSD-01、GPU 计时 |
| OSD-05 | 算法页（相位、矢量、残差、置信度、切镜、ROI 冻结） | OSD-01、离线对照 |

OSD-01 只提供数据；不改变渲染、不引入图形依赖。

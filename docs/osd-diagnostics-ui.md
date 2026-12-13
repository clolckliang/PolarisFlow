# OSD 诊断窗口（OSD-03 可视页，2026-12-13）

## 入口

```
pf-preview.exe <clip> --seconds N --diag-window --diag-export <前缀>
```

- `--diag-window`：打开 `PolarisFlowDiagWindow`（普通窗口，不置顶），每 500 ms 刷新；
- `--diag-export <前缀>`：第 2 秒调用一次 `MarkNow`，第 3/4 秒自动触发窗口的 JSON/CSV 导出（等价于点按钮）。
- 也可手动点击窗口底部 **Export JSON / Export CSV**。导出只写本地文件，内容不含路径、片名或影音数据。

## 窗口内容

- 顶部：分段总数与导出状态；
- 时间线条：按 QPC 起止时间映射每个 `FrcSegmentV1`，绿色为当前段、蓝色为已关闭段；
- 灰色框：异常/手动记录的 ±5 s 窗口；
- 下方文本：`recN reason=R <ms> ms events=E`（最多 8 条）。

## 导出文件

| 文件 | 内容 |
| --- | --- |
| `<前缀>-window-timeline.json` | `{"version":1,"segments":[...]}` |
| `<前缀>-window-timeline.csv` | 分段表头 + 行 |
| `<前缀>-window-records.json` | `{"records":[{reason,t0_ms,t1_ms,segment,events},...]}` |
| `<前缀>-window-records.csv` | `index,reason,t0_ms,t1_ms,events` |
| `<前缀>-window-replay.txt` | 归一化回放：`version/reason/segment/events` + 相对记录起点的 `event <offset_ms> <type> <a> <b>` |

## 实测（5 s 播放）

```
diag window=0000000001030474
records json ok: count=1 reason=9 events=2
timeline json ok: segments=1
records csv:
index,reason,t0_ms,t1_ms,events
0,9,4858855285,4858865285,2
```

窗口创建成功、两个导出按钮的自动触发均产生可解析 JSON 与单表头 CSV；时间线/记录框绘制在 `WM_PAINT` 中执行无崩溃。

## 回放回归

`GetRecordReplayText` 生成不含路径/片名的规范化事件序列。自动测试 `diagnosticsReplay` 把记录中的 flush/分段事件回放到一个全新 Harness：源记录跨两段，回放后目标同样得到两段且第一段 `flags==2`（由 flush 关闭），证明分段边界可从一次记录重复。全套 9/9。

## 仍未完成

- 截图/视觉验收（当前桌面会话抓屏挂起）；
- 从一条记录自动生成可重复的“同图回归样例”（需要把记录事件映射回合成帧序列与断点）；
- 在播放器属性页内嵌同一视图（当前只在预览工具）。

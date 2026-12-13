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

## 性能页（OSD-04）

- `IFrcPerf` 提供按阶段滚动统计（128 样本）：`last/avg/p95/max`、样本数、`valid`、`cpu` 标志；
- 已测量：`lock`（等 pipeline 锁）、`generate`（Pair 搜索+合成提交）、`deliver`（下游 Receive）、`pace`（提交等待）；
- 明确未支持：`upload/search/readback/synthesis/present` 置 `valid=0`，UI 显示“-”；
- 内存：`frameBytes = stride*height*3/2`、`bufferedFrames`、`estimatedBytes`（渲染缓冲估算，非 GPU 显存）。
- 诊断窗口底部显示三行：`gen/lock/deliver/pace`（avg/p95/max ms）、`upload/search/readback/synthesis/present`、内存；`pf-preview --perf` 同时打印到控制台。

实测（1080p→60，5 s）：

```
perf lock      avg=0.00ms p95=0.00ms max=0.00ms n=128
perf generate  avg=0.43ms p95=0.56ms max=0.76ms n=128
perf deliver   avg=16.39ms p95=17.77ms max=20.09ms n=128
perf pace      avg=16.20ms p95=18.00ms max=19.00ms n=128
perf upload/search/readback/synthesis/present -
perf mem frame=337.5KB buffered=2 estimated=675.0KB
```

`deliver` 与 `pace` 接近帧间隔，说明下游提交在等待显示节奏；GPU 内部阶段与 Present 仍无 API 数据，保持未支持。

## 算法页（OSD-05）

- `PairStats` 从已估计的 `Fields` 汇总：块数、平均矢量（像素）、平均 SAD/像素（残差）、低残差块比例（置信度）、`cut`、`same`；不改变搜索或合成。
- `IFrcAlgo` 快照字段与有效位：`1 phase`、`2 motion`、`4 residual`、`8 confidence`、`16 cut`、`32 frozen ROI`（当前不支持，始终为 0）。
- 诊断窗口在性能面板下方显示一行 `algo phase ... vec ... resid ... conf ... cut ... ROI -`；`pf-preview --algo` 同时打印到控制台。

实测（bikes.mp4，1080p→60，4 s）：

```
algo phase=0.83 cut=0 same=0 frozen=0 blocks=2720 valid=0x1F
algo motion meanX=-1.96 meanY=1.12 px
algo residual=3.36 confidence=0.91
```

静止画面（syncflash40 的黑/白保持段）返回 `same=1 blocks=0`，UI 将 motion/residual 显示为“-”，不会把 0 当作测量值。

**限制**：`cut` 是 Pair 的直方图切镜判定（含 motion-consistency 第二意见），不是逐输出帧；ROI 冻结没有算法实现，保持未支持；相位取最近一次交付的 slot phase。

## 仍未完成

- 截图/视觉验收（当前桌面会话抓屏挂起）；
- 从一条记录自动生成可重复的“同图回归样例”（需要把记录事件映射回合成帧序列与断点）；
- 在播放器属性页内嵌同一视图（当前只在预览工具）。

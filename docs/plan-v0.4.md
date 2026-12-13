# v0.4 开发计划（草案）

基于 commit `363fef7` 的环境基线：[Windows 环境](environment.md) · [画质记录](validation.md) · [设计取舍](design.md)。

## 起点数据

1080p 24 → 60 的每源帧间隔预算是 41.67 ms。当前在参考机（笔记本 3050 Ti / 集成显卡）上：

| 指标 | balanced | pyramid |
| --- | ---: | ---: |
| interval p50 | 61.1 / 68.1 ms | 106.8 / 106.9 ms |
| above_41.67_ms | 48/48 | 48/48 |

同一构建在 320×180 上 pair ≈ 0.5 ms、synthesis ≈ 0.7 ms，说明小尺寸下内核很快；1080p 的差距来自每间隔的传输、投影、分配与栅栏等待，以及 pyramid 粗层搜索的 CPU 部分。因此 P0 不是优化着色器，而是消除固定开销。

## P0 显存常驻与分阶段计时

目标：balanced 1080p interval p50 ≤ 41.67 ms（参考机）。

- 帧对、投影场、金字塔中间层常驻 device-local 缓冲，跨间隔复用；staging 缓冲按尺寸缓存，不再每间隔新建。
- 上传与回读只处理当前帧对；生成帧回读仍然必要（输出给文件或播放器）。
- `pf-bench` 增加上传 / 搜索 / 投影 / 合成 / 回读五段计时，保留现有 `pair`、`synthesis`、`interval` 字段以便与旧数据对比。
- 主要改动集中在 [vulkan.cpp](../src/vulkan.cpp)、[flow.hpp](../include/polaris/flow.hpp) 与 [benchmark.cpp](../apps/benchmark.cpp)。

验收：

- 1080p balanced p50 ≤ 41.67 ms，pyramid 同步改善；`above_41.67_ms` 计数为 0。
- 输出哈希不变：1080p balanced `780deb21…74031`、pyramid `d47dfd54…3c1ab`，320×180 对照不变。
- `core`、`gpu-parity`、`cli` 全部通过；不新增 Vulkan 专属断言。

风险：单帧回读 3.1 MB，60 fps 约 187 MB/s，仍在 PCIe 范围内；若回读成为新瓶颈，提前进入 P1 的零拷贝路径。

### P0 结果（2026-12-13）

1080p 24 → 60 合成平移，每源帧间隔预算 41.67 ms：

| 指标 | 优化前（集成 / 独立） | 优化后（集成 / 独立） |
| --- | ---: | ---: |
| balanced interval p50 | 68.1 / 61.1 ms | **26.2 / 17.7 ms** |
| balanced above_41.67_ms | 48/48 | **0/48** |
| pyramid interval p50 | 106.9 / 106.8 ms | 49.6 / 32.0 ms |
| pyramid above_41.67_ms | 48/48 | 35/48 / 20/48 |
| pair p50（balanced） | 18.9 / 14.2 ms | 11.9 / 8.5 ms |
| synthesis p50（balanced） | 25.0 / 23.2 ms | 6.9 / 4.5 ms |

balanced 已达到 P0 验收线。pyramid 仍超预算，瓶颈在 `pair`：三层搜索的粗层缩小与 `merge` 复核留在 CPU，且每个粗层都要一次完整提交，`pair` 在 20–34 ms 之间波动。

定位过程中排除的假设：

- 先让帧对常驻、去掉合成前重复上传两帧（6.2 MB），只省下约 1.4 ms，说明 CPU 拷贝不是主因。
- 改用 device-local 缓冲并把两帧搬进显存，没有变化。
- 把合成内核改成每线程 1 字节，没有变化；保留上游 4 字节/线程版本。
- 真正原因是回读：staging 映射为 write-combined，逐字节读只有约 120 MB/s，1080p 单帧 3.1 MB 约 25 ms。换成 HOST_CACHED 回读缓冲后降到 4–7 ms。

## P1 D3D11 共享纹理

目标：播放路径不再经过 CPU 中转。

- 用 `VK_KHR_external_memory_win32` 把 D3D11 的 NV12 纹理包成 `VkImage`，与[适配器](../renderer/host.cpp)的输出队列直连。
- 保留纯 CPU 路径与 `--vulkan` 离线路径，互操作仅是新增后端。
- `pf-probe` 已确认两块设备都能创建视频处理器：集成显卡公布 `FRC=1` 但 `past=0 future=0`，独立显卡 `FRC=0` 并给出 6 条 custom 帧率转换表。能力标志只说明驱动公布，不等于可用插帧。

验收：

- 离线对照哈希不变；`adapter-com` 与 `pf-ax-check --backend` 仍通过。
- 没有 D3D11 设备的环境自动跳过新测试，不阻断 CI。

## P2 画质：遮挡与切镜

现状：bikes 上 balanced 26.937 dB、pyramid 27.615 dB，MVUtensils 28.354 dB；其余三组样片已领先旧版。

- 遮挡：用正反向一致性膨胀生成近似遮挡区域，降低该区域运动补偿权重，保持切镜与端点保护逻辑不变。
- 切镜：32 桶直方图的 TV 距离对闪光和同分布硬切会误判，增加运动一致性判据后再决定保持左帧。
- 只在留出帧上评分，按[画质记录](validation.md)的规则更新表格与哈希。

验收：

- bikes 亮度 PSNR ≥ 27.9（与 MVU 差距 < 0.5 dB），其余样片下降不超过 0.1 dB。
- 原有切镜、端点、重复帧测试全部保留并通过，不放宽既有断言。

## P3 播放器注入

- 适配器目前只观察时间戳、不插入生成帧。注入需要输出队列、帧率切换、`flush`/`seek`、设备重建与时钟对齐。
- 保持 `PF_MPCVR=ON` 才能构建，默认构建不受影响。

验收：1080p 24 → 60 连续播放 30 分钟，属性页计数与丢帧记录一致；没有 RX 590 时记录实际设备并在文档中注明。

## 基础设施

- CI：Windows job 目前只做 CPU 构建。若能在 CI 上提供 Vulkan 设备（或 Windows 上的软件 Vulkan），增加 `PF_VULKAN=ON` + `gpu-parity`；否则保留 Linux 的 vulkan job 作为一致性门禁。
- 本地回归：`tools/run_tests.ps1 -Quality`（有 GPU 时再加 `-Nvidia` 覆盖第二块设备）。
- 提交前照 [agent.md](../agent.md)：`git diff --cached --check`、只暂存本次改动、不提交生成的二进制或个人路径。

## 里程碑

| 里程碑 | 内容 | 判定 |
| --- | --- | --- |
| M1 | P0 显存常驻 + 分阶段计时 | balanced 1080p ≤ 41.67 ms，哈希不变 |
| M2 | P1 D3D11 互操作 | 离线哈希不变，适配器检查通过 |
| M3 | P2 遮挡与切镜 | bikes ≥ 27.9 dB，其余不退化 |
| M4 | P3 播放器注入 | 30 分钟连续播放记录完整 |

顺序固定：没有 M1 的计时拆分，后续优化无法判断收益来自哪一段；没有 M1 的哈希门禁，P1 的互操作改动容易悄悄改变像素。

## 暂不做

- 原生 4K 插帧、P010/HDR、外挂字幕合成：需要先有播放器内合成路径。
- 神经网络或扩散模型融合：先解决遮挡与遮挡区域的置信度。
- 调整默认档位迎合单段片源：现有结论要求避免按单段样片调参。

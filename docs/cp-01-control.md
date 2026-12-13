# CP-01 配置服务进度（2026-12-13）

## 已实现

### ABI（`renderer/frc/filter.hpp`）

- `IFrcControl`（IID `6d4a1f73-…`），与旧 `IFrcStatus` / `IFrcSnapshot` / `IFrcDiag` 分离；
- `FrcConfigV1`：`size/version/instanceId/expectedRevision/enabled/mode/radius/gpu`；
- `FrcValidationV1`：`ok`、`requiresReconnect`、`revision`、固定宽度 `reason[96]`；
- `FrcActiveV1`：当前配置 + `revision` + 来源（default/saved/environment/control）；
- `FrcStageDescriptorV1`：阶段 ID `frc`、算法版本、后端、输入/输出格式、位深、倍率、历史帧数、内存上限、4 个参数范围（enabled/mode/radius/gpu）、回退 `passthrough`；
- `FrcApplyV1`：应用结果与失败原因。

### 事务语义

| 操作 | 行为 |
| --- | --- |
| `GetCapabilities` | 返回唯一已注册阶段；`paramCount=4`；后端来自实际构建 |
| `GetActive` | 返回修订号、来源和当前配置；每个滤镜实例有独立 `instanceId` |
| `Validate` | 越界（radius 不在 1..8、enabled/gpu/mode 非 0/1）、实例不匹配、`expectedRevision` 过期均返回 `ok=0` 与原因；GPU/模式变更返回 `requiresReconnect=1`，`enabled/radius` 可热应用 |
| `BeginPreview` | 校验通过后分配自增 `previewId`，保存 B 副本；修订号在 Apply 时再次校验 |
| `Apply` | 预览不存在、过期或需要重连 → `ok=0`，**A 不变**；`enabled/radius` 在 `pipelineLock_` 内重建 pipeline（等价帧对边界）成功后 `revision+1`；重建失败保留 A 并写原因；配置与 A 相同 → 直接 `revision+1` |
| `Cancel` | 删除预览，缺失也返回 `S_OK`（幂等） |

环境变量（`POLARISFLOW_FRC`、`POLARISFLOW_FRC_GPU`）作为显式覆盖，`GetActive.source` 标为 `environment`。

### 设备丢失回退

- `IFrcControl::GetHealth(FrcHealthV1*)`：`fallbackActive`、`synthesisFailures`、`lastFailureQpcMs`、定宽 `reason[96]`；
- 合成 `push/end` 抛异常时：清空本批输出、`enabled_` 置 false、`passthroughSegment_` 置 true，当前帧立即走原样本透传；后续帧继续透传，不中断解码；
- 回退状态保留到显式 `Apply` 成功重建 pipeline 为止；`Apply` 用**实际生效的** `enabled_` 判断是否需要重建，因此设备恢复后重新应用同一请求配置即可恢复插帧；
- 后端不会自动重连；UI 需通过 `GetHealth` 展示回退原因；
- 测试注入：`POLARISFLOW_FRC_TEST_SYNTH_FAIL=1` 让下一次合成抛 `injected synthesis failure`（仅测试用）。

### 持久化

- 路径：`%LOCALAPPDATA%\PolarisFlow\config.bin`，可用 `POLARISFLOW_CONFIG_PATH` 覆盖（测试用）；
- 内容：单个定长 `SavedConfig`（magic `PFC1`、version、revision、enabled、mode、radius、gpu）；
- 写入：先写 `<path>.tmp`、`FlushFileBuffers`，再 `MoveFileEx(REPLACE_EXISTING | WRITE_THROUGH)` 原子替换；
- 读取：长度/magic/version/范围任一不符即视为损坏，回退默认透传，不阻塞播放；
- 来源优先级：**环境变量 > 保存文件 > 默认**；`GetActive.source` 相应为 `environment` / `saved` / `default`；
- `Apply` 成功（含热应用）后立即保存新 revision。

## 测试

`controlApi`（`tests/filter_graph_io.cpp`）：

- 能力表：1 个阶段、ID/参数数量；
- 双实例 `instanceId` 不同；
- 越界 radius、过期 revision 拒绝并带原因；
- 相同配置预览→应用→`revision+1`；重复 Cancel 幂等；
- radius 热应用成功（revision+1），随后 push 一帧确认播放继续；
- 插帧开关 toggle 热应用成功、播放继续、`GetActive.enabled` 更新；
- GPU 变更仍返回 `requiresReconnect`、Apply 失败且 A 的 revision/gpu 不变；
- 打开慢预览 → 另一个预览先应用 → 慢预览 Apply 报 stale 并保留 A；
- 环境来源标记。
- `controlHealth`：注入一次合成异常 → 当前帧透传、`GetHealth.fallbackActive=1`、原因含 `injected`、后续帧继续交付；重新 `Apply` 同一请求配置成功，`fallbackActive` 清零，后续帧恢复插帧。
- `persistence`：删除保存文件后新实例为 `default`；Apply 后新实例读到 `saved` 且 enabled/radius 正确；设置 `POLARISFLOW_FRC=0` 时 `source=environment`、enabled 被覆盖而 radius 仍来自保存值；写入 8 字节损坏 blob 后新实例回退 `default`（enabled=0、radius=6）。

全套 9/9。

## 尚未完成（后续轮次）

1. **CP-02 面板**：草稿 B/实际生效值/回退原因的 UI 展示。
2. **热应用回滚测试**：当前只在 pipeline 构造失败时回滚；缺少可控失败注入用例。
3. **跨进程控制**：CP-03 的本地通道与实例握手尚未开始。

## 设计约束

- 所有结构体字段偏移固定，字符串为定宽数组；新字段只能追加并提升版本；
- 请求携带 `size/version/instanceId/expectedRevision`；
- 修改失败的 apply 必须保持 A 的修订号与配置不变；
- 面板只显示当前设备支持的可选值（radius 1..8、mode 0..1、gpu 0..1）。

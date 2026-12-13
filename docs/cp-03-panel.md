# CP-03 独立面板进度（2026-12-13）

## 已实现：实例发现层

`renderer/frc/instance_registry.hpp`（header-only，filter 与后续面板共用）：

- 每个滤镜实例构造时发布一个定长握手记录：
  - magic `PFI1`、version、`pid`、`instanceId`、当前 `revision`、QPC；
- 路径：`%LOCALAPPDATA%\PolarisFlow\instances\<pid>-<instanceId>.bin`；
  - 测试/便携场景可用 `POLARISFLOW_INSTANCE_DIR` 覆盖；
- 写入：临时文件 → `FlushFileBuffers` → `MoveFileEx(REPLACE_EXISTING | WRITE_THROUGH)`，读者不会看到半条记录；
- 生命周期：
  - 构造/`Run` 发布；`Apply` 成功后更新 revision；`Stop` 与析构删除；
  - 进程异常退出时文件残留，由 `pruneInstances()` 按 PID 存活检查清理；
- 查询：`listInstances()` 读取并校验 magic/version/size；`processAlive()` 用 `OpenProcess(SYNCHRONIZE)` + `WaitForSingleObject(0)`。

## 测试

`instanceRegistry`：

- 构造后目录中恰好 1 条记录，`pid/instanceId/revision` 与 `GetActive` 一致；
- radius 热应用后记录 revision 跟随新 active；
- 第二个实例出现后共 2 条且 ID 不同；销毁/停止后恢复 1 条；
- 写入 PID 999999 的伪记录后 `listInstances` 可见，`pruneInstances()` 删除；
- 作用域结束后目录为空。

全套 9/9。

## 尚未完成

1. 交互式面板窗口（当前为命令行最小工具）；
2. 本地通道握手（命名管道/共享内存）与断开后撤销未提交预览；
3. 面板中的算法对照与故障恢复。

## `pf-panel` 最小工具

```
pf-panel --list                 # PID / instanceId / revision / 存活
pf-panel --prune                # 清理已退出实例的握手文件
pf-panel --query <pid> <id>     # 通过命名管道读取 active/health/osd
pf-panel --set <pid> <id> radius=7[,enabled=1]   # 预览并热应用
pf-panel --window               # 交互式面板（实例列表 + 状态 + radius + 预设）
pf-panel --export <preset>      # 把当前保存配置导出为预设
pf-panel --import <preset>      # 校验并原子写入保存配置
pf-panel --selftest             # 自检（CTest: panel-selftest）
```

### 预设格式

- `PresetFile`：magic `PFP1`、version 1、内嵌 `SavedConfig`（`PFC1`）；
- 导出读取当前 `config.bin` 后原子写入目标路径；
- 导入先完整校验 magic/version/字段范围，全部通过才通过临时文件原子替换 `config.bin`；损坏预设返回失败且**不修改**现有保存配置；
- 预设与保存配置都不含路径、片名或媒体数据。

### 自检覆盖

- 死 PID 实例列出 → prune 删除；活 PID 保留；
- 保存配置写入/读取一致 → 导出预设 → 删除保存文件 → 预设读回一致 → 导入后保存配置一致；
- 写入 8 字节损坏预设 → 导入失败且保存配置仍为原值；
- 目录与文件清理后输出 `panel selftest PASS`。

CTest 现有 10 项（新增 `panel-selftest`）。

## 只读本地通道

- 管道名：`\\.\pipe\PolarisFlow-<pid>-<instanceId>`，每个实例一个服务端线程；
- 协议 `PFCP` v1：固定 `ChannelRequest {magic,version,command}` → `ChannelResponse {status,active,health,osd}`；
- 命令：`1 GetActive`、`2 GetHealth`、`3 GetOsdState`、`7 GetDiag`、`8 ExportDiag`、`9 GetAlgo`；未知命令返回 `status=1`；
- 只读：服务端只调用三个查询方法，没有写入/Apply 命令；
- 生命周期：实例构造/Run 启动，Stop/析构关闭；`channelQuery` 对 `FILE_NOT_FOUND/PIPE_BUSY` 短暂重试；
- `controlChannel` 测试：active revision 匹配、health/osd 可读、未知命令被拒、Stop 后查询失败。
- 诊断导出：`GetDiag` 计数 ≥1；JSON 文件存在且含 `segments`；CSV 含 `start_ms` 表头；文件在测试后删除。
- 算法视图：`GetAlgo` 返回 phase/vec/residual/conf/cut，通道测试要求 phase 有效且 ROI 冻结位仍为 0。
- `ExportDiag` 默认写到 `%LOCALAPPDATA%\PolarisFlow\diag-channel-<tick>.{json,csv}`，可用 `POLARISFLOW_DIAG_DIR` 覆盖（测试用 `.`）；响应返回实际路径。
- **写事务（v2）**：同一连接内可连续发送 `BeginPreview/Apply/Cancel`；
  - `BeginPreview` 携带 `expectedRevision` 与 enabled/mode/radius/gpu，复用 `IFrcControl` 校验；
  - 连接断开时服务端自动 `Cancel` 该连接所有未提交 preview；
  - `--set` 打开会话 → 读 active → 构造草稿 → BeginPreview → Apply，打印新 revision；
- `controlChannelWrites`：打开预览后直接断开 → 旧 preview Apply 失败（已撤销）；重新预览并 Apply 成功、active revision/radius 更新；非法 radius 在通道侧被拒。

## 交互式面板窗口

- `pf-panel --window`：左侧实例列表（PID/ID/revision/存活，1 s 刷新），右侧显示 active/health/OSD；
- radius 下拉 + Apply radius：走 v2 通道 BeginPreview/Apply，失败显示 validation/apply 原因；
- Export preset / Import preset：路径来自可编辑文本框（默认 `%LOCALAPPDATA%\PolarisFlow\panel-preset.bin`），Browse 使用 `GetOpenFileNameW`；导入失败不改变现有保存配置；
- Export diag JSON / Export diag CSV：通过通道生成诊断文件；状态区显示分段/记录数与导出路径；
- `algo:` 行显示 phase、平均矢量、残差、置信度、cut；ROI 冻结固定显示 `roi=-`（算法未实现）。
- 选中实例后若通道不可用会显示提示；断开时服务端自动撤销未提交预览；
- `pf-panel --window-selftest` 验证窗口与 11 个控件（含路径编辑框、Browse）创建、Refresh 不崩溃；CTest 现为 11 项。

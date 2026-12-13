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

1. `pf-panel` 独立进程（枚举实例、选择、只读状态展示）；
2. 本地通道握手（命名管道/共享内存）与断开后撤销未提交预览；
3. 预设导入导出（版本化、原子写、损坏回退最近有效值）；
4. 面板中的算法对照与故障恢复。

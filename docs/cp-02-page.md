# CP-02 属性页进度（2026-12-13）

## 已实现

### 页模型 `renderer/frc/page_model`（`page_draft.hpp`）

- `PageDraft::Load(IFrcControl*)`：读取 `GetActive`（A）与 `GetCapabilities`；
- 草稿 B 与 A 分离，`dirty()` 判断差异；
- 参数写入：`setEnabled/setMode/setRadius/setGpu`，单项锁定 `setLock` 拒绝修改；
- `Validate()`：带当前 `instanceId/expectedRevision` 调用 `IFrcControl::Validate`，保存 `ok/requiresReconnect/reason`；
- `Apply()`：校验→拒绝重连项→`BeginPreview`→`Apply`→重新读取 A；失败保留 A 并展示原因；
- `Cancel()`：B 回到 A；`Defaults()`：透传、radius 4、CPU。

### 属性页窗口

- 分页：Overview / Interpolation / Diagnostics / Enhance / OSD / Presets（按钮行切换；当前页按钮禁用）；
  - **Overview**：运行概览；
  - **Interpolation**：插帧开关、radius、锁定；
  - **Diagnostics**：分段/记录计数 + 本地导出 JSON/CSV（`%LOCALAPPDATA%\PolarisFlow\diag-page-*.{json,csv}`，导出前 QI `IFrcDiag`，不含路径/片名/媒体数据）；
  - **Enhance**：只读说明（M7 才有增强参数）；
  - **OSD**：环境变量/热键说明；
  - **Presets**：说明预设属于 CP-03，当前持久化已生效。

- 从只读 `STATIC` 升级为容器窗口，包含：
  - 运行概览：revision、来源（default/saved/environment/control）、A/B 的 enabled/radius、后端、帧率、in/out/dropped、健康状态（含 FALLBACK 原因）；
  - 插帧开关、radius 下拉（1–8）、锁定插帧、锁定 radius；
  - Apply / Cancel / Defaults 按钮与状态行（校验原因、`requiresReconnect` 提示）；
- GPU/模式变更由控制器拒绝并提示“需要重连”，不做静默重建；
- 概览复用 `IFrcStatus`，健康复用 `IFrcControl::GetHealth`。

## 测试

`pageDraftController`：

- 加载 A、修改 radius → dirty → Validate（不需要重连）→ Apply 成功、A/resolution 更新；
- 修改 GPU → `requiresReconnect=1`、Apply 拒绝且 A 不变；
- Cancel 恢复 A；锁定 radius 后写入被拒；Defaults 为透传/radius 4。

`pageWindow`：

- `createPage` → `SetObjects` → `Activate`，找到 `PolarisFlowPage` 容器与控件；
- 通过 `CB_SETCURSEL` + `WM_COMMAND(CBN_SELCHANGE)` 修改草稿，`Apply` 按钮后 `GetActive` 的 radius 等于目标值。

全套 9/9。

## 尚未完成

1. GPU 后端下拉与“需要重连”确认流程尚未做成可选项；
2. 增强页参数（等 M7）、OSD 页开关（OSD 仍由环境变量控制）、预设导入导出（CP-03）；
3. mode/gpu 的单项锁定；
4. 截图/视觉验收（当前桌面抓屏仍挂起）。

# PolarisFlow v0.4.0（2026-12-13）

Windows DirectShow 实时插帧 + MPC-VR 渲染器包装 + 控制/诊断面板。

## 发行内容

| 文件 | 说明 |
| --- | --- |
| `PolarisFlowFRC.ax` | 独立 DirectShow 变换滤镜（解码器 → 本滤镜 → 渲染器） |
| `PolarisFlowRenderer.ax` | 渲染器包装（注册为 MPC-VR CLSID，内部加载原版 MPC-VR） |
| `pf-preview.exe` | 无播放器的预览工具（LAV + 本渲染器，含 OSD/诊断实验开关） |
| `pf-panel.exe` | CP-03 独立面板：实例发现、只读/写通道、预设、诊断、算法视图 |
| `pf-bench.exe` / `pf-convert.exe` / `pf-probe.exe` | 离线基准、转换与设备能力探测 |
| `install_frc.ps1` / `install_renderer.ps1` | 安装/替换脚本（需管理员） |
| `run_tests.ps1` | 运行 CTest |
| `NOTICE.md` / `third_party/mpc-vr-GPL-3.0.md` | 许可与 GPL 再分发声明（必须随渲染器包装一起分发） |

## 主要能力

- NV12 8-bit 插帧（24/30 → 60，balanced 搜索），P010/P016 原样直通；
- AV 调度：同图 A→flush→B、代次闸门、Presentation 时基、缺戳/断点/VFR 降级；
- CP-01 配置服务：能力表、修订号、预览事务、帧对边界热应用、设备丢失回退、环境 > 保存 > 默认；
- CP-02 属性页：概览/插帧/诊断/增强/OSD/预设 分页，A/B/生效值/回退原因，锁定、重连延迟保存；
- OSD-01…05：版本化快照、分层浮层（F2/自定义热键）、分段与异常记录、JSON/CSV 导出、性能与算法页；
- CP-03 面板：实例握手、命名管道读写事务、断连撤销预览、诊断导出、算法视图、预设导入导出。

## 验证

- 全套 CTest **11/11 通过**（core、benchmark-smoke、cli、metrics、filter-graph、filter-dll、filter-graph-io、filter-mpcvr、filter-renderer、panel-selftest、panel-window-selftest）；
- 本机（AMD 核显 + Vulkan）1080p 24→60：`generate` 均值约 0.4 ms，`deliver`/`pace` 约 16 ms（帧间隔节奏）；
- 拖动矩阵四类加权均值约 **−2.1 ms**（插帧相对透传）；稳态约 **+0.7 ms**；
- PotPlayer 实播验证：浮层 owner/热键/缩放/全屏跟随、停止清理；面板通道读写与断连撤销。

## 已知限制

- **AV-05 的 30 分钟长播未完成**：用户终止了长播；30 min 观察缺失，物理屏幕/扬声器端到端延迟未标定；
- **RX 590 未实测**：所有实时数据来自本机 AMD 核显 + Vulkan；CPU 构建可用但未做 RX 590 性能验收；
- OSD 浮层截图未捕获（当前会话桌面抓屏受限）；字幕避让仅按左上角默认布局；
- CP-03 托盘快捷操作未做（roadmap 标注最后做）；
- M7 增强/高精度色度未实现，属性页增强页为只读占位；
- `pairStatistics` 的切镜判定是 Pair 级（非逐输出帧），ROI 冻结未实现。

## 安装（便携）

1. 解压到任意目录；
2. 关闭播放器；
3. 管理员 PowerShell 运行 `scripts\install_renderer.ps1`（或 `install_frc.ps1` 安装独立滤镜）；
4. 设置环境变量后启动播放器：
   - `POLARISFLOW_FRC=1` 启用插帧；
   - `POLARISFLOW_FRC_GPU=0` 使用 CPU（默认尝试 Vulkan）；
   - `POLARISFLOW_OSD=1` 启用浮层，`POLARISFLOW_OSD_HOTKEY=<虚拟键码>` 改热键。

安装脚本会用 `MpcVideoRenderer64.stock.ax` 备份原版；卸载时恢复。

## 构建

```
cmake -S . -B build-frc -G "Visual Studio 18 2026" -A x64 -DPF_FRC=ON -DPF_VULKAN=ON
cmake --build build-frc --config Release --parallel
ctest --test-dir build-frc -C Release
```

无 Vulkan SDK 时使用 `-DPF_VULKAN=OFF` 保留 CPU 构建。

## 说明

本版本从发布提交打标签 `v0.4.0`；工作树中并行文档改动未包含在标签内。AB-01（暂停擦除）尚未实现，未包含。

## 许可

`PolarisFlowRenderer.ax` 引用 MPC-VR-Edition 的 `AutoCadence.h`，属于 **GPL-3.0-or-later 派生作品**。再分发时必须附带包内 `NOTICE.md` 与 `third_party/mpc-vr-GPL-3.0.md`，并保留源码获取方式（本仓库 + 子模块 `v0.3.1` / `240ad482`）。`PolarisFlowFRC.ax` 不包含该 GPL 头文件。

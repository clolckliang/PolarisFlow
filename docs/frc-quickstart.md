# PolarisFlowFRC.ax 实播接入

把插帧滤镜接进 PotPlayer + MPCVR 的完整步骤。滤镜只做插帧，缩放、色彩、字幕和 4K 输出仍由 MPCVR 负责；它不会替换或覆盖已安装的渲染器。

## 1. 构建与安装

```powershell
# 普通终端：构建两个配置并跑全部测试
.\tools\run_tests.ps1 -Filter

# 管理员 PowerShell：注册滤镜
.\tools\install_frc.ps1 -Register
```

`install_frc.ps1` 会检查文件、四个 COM 导出、CLSID 与滤镜登记，并报告 MPCVR / PotPlayer 是否存在。不带参数运行时只检查、不改注册表。若该 CLSID 已指向另一个目录的副本，脚本会拒绝覆盖，要求先卸载旧副本。

## 2. 播放器添加外部滤镜

1. PotPlayer → 选项 → 滤镜 → **视频滤镜**（部分版本在「全局滤镜」）→ 添加外部滤镜。
2. 选择 `build-frc\renderer\frc\Release\PolarisFlowFRC.ax`，勾选启用。
3. 打开视频后右键 → 滤镜，确认列表里有 **PolarisFlow FRC**；没有则说明滤镜没有进入图。

滤镜注册为 `MERIT_DO_NOT_USE`，不会被自动插入，必须像上面这样显式选择。

## 3. 关掉硬件加速

第一次验证必须把完美解码的**硬件加速改成「无」**（或让 LAV 视频解码器输出系统内存 NV12）。D3D11 硬解送来的样本是纹理，当前版本的滤镜只处理系统内存帧，会直接透传。

10-bit 片源（HEVC 常见）LAV 默认输出 **P010**。滤镜现在会接受 P010/P016 并**原样透传**（不插帧）；要插帧请在 LAV 视频解码器的 **Output Formats** 里取消 `P010`/`P016`、勾选 `NV12`，让 LAV 先转 8-bit。HDR 元数据暂不处理。

解码器给出的 NV12 常带行对齐（例如宽度 1920、步长 2048），滤镜会按 `biSizeImage` 还原步长，内部转成紧密排列再计算，输出时再按同样步长写回；`FORMAT_VideoInfo` 与 `FORMAT_VideoInfo2` 都接受。协商仍然失败时，原因会写进 `%TEMP%\PolarisFlowFRC-play.log`（格式类型、尺寸、`biSizeImage`）。

## 4. 开启插帧

在启动播放器的同一个终端里设置环境变量：

```powershell
$env:POLARISFLOW_FRC = '1'
& 'C:\Program Files\DAUM\PotPlayer\PotPlayerMini64.exe'
```

不设置时滤镜完全透传，播放器行为与未安装时一致。排查时可用 `$env:POLARISFLOW_FRC_GPU = '0'` 强制 CPU 后端。

搜索半径默认 6（半像素单位，1080p 下 p95 约 33 ms），可用 `$env:POLARISFLOW_FRC_RADIUS = '4'`（1–16）改回或加大；半径越大画质略好、代价更高，取舍见 [validation.md](validation.md) §5.3。

可选的高级实验（默认关闭）：半径 4 + 粗层候选（`POLARISFLOW_EXP_HIER`）在 1080p 上为 interval p50 33.5 / p95 38.9 ms（48/48 在 41.67 ms 内），合成样片 BBB 35.06 / bikes 27.11，对比默认档 34.13 / 27.02。CPU/Vulkan 输出逐字节一致，但实测数据来自本机 AMD 核显，不等同于 RX 590：

```powershell
$env:POLARISFLOW_FRC_RADIUS = '4'
$env:POLARISFLOW_EXP_HIER = '1'
$env:POLARISFLOW_EXP_HIER_LIMIT = '16'
$env:POLARISFLOW_EXP_HIER_SCALES = '2'
```

也可以直接用脚本：

```powershell
.\tools\play_with_frc.ps1 -File "D:\movie.mkv"
```

脚本会设置开关、启动 Pure Codec 或 DAUM 路径下的 PotPlayer，并检查 DLL 是否加载、打印 `%TEMP%\PolarisFlowFRC-play.log` 的最后几行。

## 5. 验证

右键 → 滤镜 → PolarisFlow FRC → 属性，属性页会显示：

| 字段 | 期望 |
| --- | --- |
| Interpolation | `on` |
| Backend | `vulkan`（或 `cpu (...)` 并附回退原因） |
| Rate | 源帧率 → 目标帧率，例如 `24/1 -> 60/1` |
| Frames in / out | 出帧约为进帧的 2.5 倍（24 → 60） |
| dropped | 0 |

观感上，24 fps 片源在 60 Hz 屏幕上应明显更平滑；切换 `POLARISFLOW_FRC` 做 A/B 即可对照。

## 6. 回滚

```powershell
# 播放器里取消勾选或移除该外部滤镜
# 管理员 PowerShell：
.\tools\install_frc.ps1 -Unregister
```

## 7. 故障排查

| 现象 | 可能原因 | 处理 |
| --- | --- | --- |
| 黑屏或无法起播 | 滤镜被当成渲染器，或被插在渲染器之后 | 只作为视频滤镜使用，MPCVR 仍是渲染器 |
| 帧率不变、计数为 0 | 外部滤镜未启用、硬件加速仍开着、`POLARISFLOW_FRC` 未设置 | 逐项核对第 2–4 节 |
| Backend 显示 `cpu (...)` | 设备不可用，或构建时没开 `PF_VULKAN` | 读回退原因；重建时加 `-DPF_VULKAN=ON` |
| 卡顿、dropped 增长 | CPU 后端在 1080p 跑不动 | 用 GPU 构建；先用 720p 验证链路 |
| 属性页显示 no status | 打开的是别的滤镜属性页 | 确认选中的是 PolarisFlow FRC |

安装失败时脚本会打印 `DllRegisterServer` 的 HRESULT 和 `%TEMP%\PolarisFlowFRC-install.log` 的最后几行。`0x80070005` 表示没有管理员权限；其它错误码按日志里的步骤定位（`register class` 或 `register filter`）。滤镜列表登记失败不影响按 CLSID 添加外部滤镜，脚本会把它作为警告显示。

每次建图还会在 `%TEMP%\PolarisFlowFRC-play.log` 写一行 `start: interpolation=… backend=… rate=… size=… stride=…`，直接回答「这轮播放开没开插帧、用的哪个后端、协商到的步长」。

## 8. 渲染器包装模式（PotPlayer 实播推荐）

PotPlayer 的「全局滤镜优先权」只会把解码器接到外部滤镜的输入，不会再把它的输出接到渲染器，所以纯变换滤镜在 PotPlayer 里无法插帧。渲染器包装模式绕开这一点：把 `PolarisFlowRenderer.ax` 顶替 Pure Codec 的 `MpcVideoRenderer64.ax`，PotPlayer 仍按「MPC 视频渲染器」加载，实际拿到的是我们的渲染器——它只有一个视频输入引脚（NV12，或透传用的 P010/P016），内部从备份出的 `MpcVideoRenderer64.stock.ax` 加载真 MPCVR 负责显示。

```powershell
.\tools\install_renderer.ps1              # 管理员；备份原版并替换，写入内部内核路径
.\tools\play_with_frc.ps1 -File "..."     # 带 POLARISFLOW_FRC=1 启动
.\tools\install_renderer.ps1 -Uninstall   # 还原原版 MPCVR
```

两个安装脚本都支持 `-DryRun`：只打印将执行的备份/替换/注册动作，不改文件或注册表（`install_frc.ps1 -DryRun` 默认就是只检查，也可搭配 `-Register`/`-Unregister` 演练）。渲染器安装会在替换前确认原版存在并保留 `MpcVideoRenderer64.stock.ax`，替换或写注册表失败时自动用备份回滚；`-Uninstall` 在找不到备份且文件已是原版时会直接提示，不会报错。

验证：`%TEMP%\PolarisFlowFRC-play.log` 出现

```
renderer: inner connect hr=0x00000000
progress: in=49 out=121 dropped=0 interpolation=on
```

`out/in ≈ 2.5` 即 24→60 已生效；不设置 `POLARISFLOW_FRC` 时是透传（`out=in`）。

注意：

- 替换的是 Pure Codec 的 MPCVR 文件，**所有**使用该文件的播放器都会经过包装器；`-Uninstall` 可完全还原。
- PotPlayer 的「视频渲染器」下拉仍显示 MPC 视频渲染器，属性页由内部 MPCVR 提供；插帧状态看日志或 `IFrcStatus`。
- 拖动进度条以首个样本 PTS 锚定时间戳；10-bit 源走透传（不插帧）。

## 9. 已知限制

- 接受逐行 8-bit NV12 与 10-bit P010/P016 系统内存帧：8-bit 走插帧，10-bit 原样透传（插帧仍限 8-bit）；HDR 元数据不处理。
- 源帧率按 `AvgTimePerFrame` 还原：23.976 与 29.97 分别输出 59.94，不会四舍五入成 24/30。
- 输出时间戳从 0 起算，暂未加上 segment 起点偏移；正常从头播放可用，拖动后时间戳可能偏移，属于 M2 后续工作。
- 滤镜不做缩放，4K 输出由 MPCVR 完成；原生 4K 插帧不在当前范围。
- 渲染器包装模式下已在 PotPlayer 实播验证（24→60、Vulkan、零丢帧）；把滤镜插到解码器与渲染器之间的做法在 PotPlayer 里不可用，仅保留给图级测试。

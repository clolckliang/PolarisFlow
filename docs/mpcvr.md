# MPC Video Renderer 接入预览

目标是先在 Windows x64 验证 DirectShow 生命周期和原始时间戳，再接入 RX 590 上的运动估计。**本预览不会向播放器插入 PolarisFlow 生成帧。** 原有渲染器的缩放、色彩、增强和插帧设置仍然有效。做基线测试时先关闭其他插帧。

插帧的接入点已经单独决策：后续走独立 DirectShow 变换滤镜，本适配器保持只读诊断定位。见 [v0.4 计划](plan-v0.4.md) 的 D1 决策。

## 独立的帧率转换滤镜

`PolarisFlowFRC.ax` 是真正插帧的位置，放在解码器和 MPC-VR 之间。构建方式：

```powershell
cmake -S . -B build-frc -G "Visual Studio 18 2026" -A x64 -DPF_FRC=ON
cmake --build build-frc --config Release --parallel
ctest --test-dir build-frc -C Release --output-on-failure
```

滤镜默认透传，安装后不会改变播放结果。设置 `POLARISFLOW_FRC=1` 再启动播放器才会插帧；首版只接受系统内存中的逐行 NV12，其它格式一律透传。注册与取消注册沿用 `.ax` 的方式，但使用独立 CLSID 和 `MERIT_DO_NOT_USE`，需要显式选择，不会顶替现有渲染器。真实播放器插入、DXVA2/D3D11 分配器和属性页仍待验证。

实播步骤、检查清单与故障排查见 [滤镜实播接入](frc-quickstart.md)。

## 已安装 x64 MPC Video Renderer 时

如果已拿到预览包，解压到固定目录，跳到第二段命令。自行编译需要 Git、CMake 3.21+、Visual Studio 2022 C++ 桌面开发工具及 Windows SDK。用 Python 3.10+ 运行额外的源码检查。

```powershell
git submodule update --init renderer/mpc-vr
cmake -S . -B build-player -G "Visual Studio 17 2022" -A x64 -DPF_MPCVR=ON
cmake --build build-player --config Release
ctest --test-dir build-player -C Release --output-on-failure
Set-Location .\build-player\renderer\Release
```

在包含两个二进制文件的目录运行。两项检查都无需注册 PolarisFlow，也不会修改注册表中的 COM 注册信息。

```powershell
.\pf-ax-check.exe .\PolarisFlow.ax
.\pf-ax-check.exe .\PolarisFlow.ax --backend
```

第一项检查导出、两个类工厂和属性页。第二项还会创建已注册的渲染器，枚举属性页和输入引脚。看到两次 PASS 后再考虑注册。第二项出现 0x80040154 时先检查系统是否注册了 x64 后端，播放器内置的渲染器可能无法从进程外单独创建。两项通过仍需实播验证。

如需测试属性页，关闭播放器，在该目录用管理员权限打开 64 位 PowerShell，手动注册。注册后保留文件位置。

```powershell
& "$env:WINDIR\System32\regsvr32.exe" (Resolve-Path .\PolarisFlow.ax).Path
```

在 x64 PotPlayer 的视频渲染器或自定义渲染器列表中查找 **PolarisFlow (MPC-VR)**。选中后打开视频，从运行中的滤镜列表查看属性，检查是否保留原有页面并新增 PolarisFlow 页。该页为只读快照，重新打开才会刷新。用原版后端时显示 `no Edition probe` 属于预期。若播放器只列出内置或指定 CLSID，先用 x64 GraphStudioNext 手动添加该滤镜做对照，保留原有 MPC-VR 注册。不要把它串在两个视频渲染器之间。

恢复时先在播放器中选回原来的视频渲染器并退出播放器，再在原目录执行下列命令。卸载前不要移动文件。

```powershell
& "$env:WINDIR\System32\regsvr32.exe" /u (Resolve-Path .\PolarisFlow.ax).Path
```

## 可选的 Edition 时间戳后端

仅在需要采集真实输入 PTS 时编译。返回仓库根目录，初始化上述子模块。需要 Python 3.10+、VS 2022 的 x64 MSVC、MFC/ATL、Windows SDK 和网络。上游仍编译包含 NVIDIA NGX 和 DirectML 的代码，脚本会调用上游的依赖下载与校验步骤。普通适配器不需要这些 SDK。脚本不下载深度模型，不打包 NVIDIA 运行库，也不注册任何组件。

```powershell
.\renderer\build-edition.ps1
```

脚本要求新的输出目录，重复构建可传 `-Destination build-edition-2`。它在独立副本里修改渲染器、三个原有属性页的 CLSID、配置键和输出名，保留原来的样本处理函数。构建成功后，可在管理员 64 位 PowerShell 中单独注册后端。命令使用默认输出目录。

```powershell
$backend = (Resolve-Path .\build-edition\_bin\Filter_x64\PolarisRenderer64.ax).Path
& "$env:WINDIR\System32\regsvr32.exe" $backend
```

在普通 PowerShell 中设置 `$env:POLARISFLOW_PTS = '1'`，从同一个终端启动检查程序和全新播放器进程。再次执行第二项检查，应出现 `Edition timestamp interface found`。在播放器中仍选择外层 PolarisFlow。关闭播放器并移除环境变量即可关闭观察。卸载可选后端时关闭播放器，在前述管理员终端执行 `& "$env:WINDIR\System32\regsvr32.exe" /u $backend`。

- 外层通过 COM 聚合委托引脚、时钟和视频处理。仅在专用后端未注册时回退到原 CLSID。适配器使用独立 CLSID 和 MERIT_DO_NOT_USE，需显式选择。播放器通过 GetClassID 可能仍看到内层标识。
- 观察器默认关闭。开启后在 Receive 入口读取样本时间及不连续标志，保留计数，不读像素。停止、切段、刷新、时间倒退、负值或超过 250 ms 的间隔都会清空历史。
- 属性页按假设的 60 Hz 统计展示机会。计数无法证明播放器实际显示帧数。实测还需对比暂停、拖动、切片、设备重建、音画同步、字幕及丢帧。
- 已在 Linux 检查源码改写、分数时序、x64 交叉编译及 PE 导出。完整 MSBuild 构建、COM 激活和 PotPlayer 实播仍待 Windows 验证。

## 依赖

[MPC-VR-Edition v0.3.1](https://github.com/kannagi0303/MPC-VR-Edition/tree/240ad482f538b2ccaf4917d70d17c11f99c58f89) 作为固定版本的可选子模块。适配器使用其 GPL-3.0-or-later 的 Source/Mfg/AutoCadence.h。上游许可文本见子模块的 .github/LICENSE.md。可选后端涉及的第三方依赖另有各自条款。默认离线构建不用初始化子模块。

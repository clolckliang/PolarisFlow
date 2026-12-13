# PolarisFlow v0.4 播放器实验

推荐先测 Windows x64、RX 590、1080p 逐行 8-bit SDR 片源和原版 x64 MPC Video Renderer。滤镜只处理视频。保留原有音频和渲染器，关闭其他补帧，先用普通缩放建立基线。硬字幕已在画面内，随画面一起处理。

**链路**　PotPlayer x64 → 软件解码或硬解回拷 → 系统内存 NV12 → PolarisFlowFRC.ax → MPC-VR → 4K 显示器。

当前需要显存与内存间传输。未实现 D3D11 原生解码表面直通、P010、HDR、隔行处理、动态分辨率切换或超时自动降档。没有 RX 590 的实时性能结论。旧版 PolarisFlow.ax 仅用于[观察渲染器](mpcvr.md)，本实验无需安装它。

## 1. 先免注册检查

使用预编译测试包时，完整解压后双击 `check-win64.cmd`，无需管理员权限。该包的滤镜需要驱动提供 64 位 vulkan-1.dll，选择 CPU 也需要能加载这个 DLL。检查程序仅为自身进程设置选项，不修改播放器和注册表。

| 检查 | 通过代表什么 |
| --- | --- |
| `pf-frc-check.exe` | 从同目录加载滤镜，用 Windows 分配器和模拟接收端检验 2 帧到 5 帧、像素、行跨度、暂停、冲刷、跳转、倍速、片尾和释放 |
| `pf-stream-tests.exe --vulkan` | 验证运动搜索与合成输出，检查控制台显示的 Vulkan 设备名 |
| `pf-frc-check.exe --vulkan` | 在滤镜内部启用 balanced 并核对同一组样本，后端失效退回两帧时检查会失败 |
| `pf-frc-check.exe --mpcvr` | 连接已注册的 x64 MPC-VR，检查媒体类型和缓冲区协商，不送帧、不显示画面 |

若前三步通过而最后一步报错，先检查原版 MPC-VR 是否已注册为 64 位 DirectShow 滤镜。记录失败步骤和 HRESULT，暂缓注册。全部通过仍需在播放器验证音画同步和实际呈现帧率。

## 2. 在 PotPlayer 试播

1. 关闭所有播放器进程。将解压目录放在固定位置，确认文件来源后，在该目录用管理员权限的 64 位 PowerShell 注册一次。

   ```powershell
   & "$env:WINDIR\System32\regsvr32.exe" "$PWD\PolarisFlowFRC.ax"
   ```

2. 在 PotPlayer x64 的外部滤镜管理中添加系统滤镜 **PolarisFlow FRC (NV12)**，设为优先使用。选择原版 MPC Video Renderer。让解码器输出 NV12，优先软件解码，或选择 DXVA/D3D11 Copy-Back。完全退出 PotPlayer。
3. 用普通 PowerShell 启动新播放器进程。按实际安装目录调整最后一行。先用 24 fps 的 1080p SDR 短片。

   ```powershell
   $env:POLARISFLOW_MODE = 'balanced'
   $env:POLARISFLOW_TARGET = '60'
   $env:POLARISFLOW_BACKEND = 'vulkan'
   & "$env:ProgramFiles\DAUM\PotPlayer\PotPlayerMini64.exe"
   ```

4. 打开播放中的滤镜列表，确认解码器和 MPC-VR 之间出现 PolarisFlow FRC。检查渲染器的实际输入和呈现统计。单看媒体类型标注的 60 fps 无法判断是否补帧。用同一场景对比开启和关闭，记录掉帧增量、音画偏差、暂停恢复、向前和向后跳转、字幕、切镜以及自然播放结束的表现。

每次创建滤镜时读取环境变量。未设置模式或值无效时按源时间透传。用 `blend` 做低成本链路检查，用 `balanced` 测半像素运动补偿，再用 `pyramid` 对比大位移。23.976 片源配 59.94 Hz 显示时可将目标设为 `59.94`，对应 60000/1001。其他值选 60。后端设为 `cpu` 可排查 Vulkan 问题，计算可能很慢。

## 3. 恢复原设置

从外部滤镜列表移除该项，退出播放器并关闭设置过变量的终端。在原目录用管理员权限的 64 位 PowerShell 执行以下命令，成功后再移动或删除文件。注册与卸载均检查当前 CLSID 的所属路径。

```powershell
& "$env:WINDIR\System32\regsvr32.exe" /u "$PWD\PolarisFlowFRC.ax"
```

## 从源码构建

使用 VS 2022、Windows SDK 和 CMake。以下示例还需要 Vulkan SDK。无需拉取 MPC-VR 子模块。Win64 默认开启 PF_DIRECTSHOW。只构建离线工具时可用 `-DPF_DIRECTSHOW=OFF`。

```powershell
cmake -S . -B build-player -A x64 -DPF_VULKAN=ON -DPF_GPU_TESTS=ON
cmake --build build-player --config Release --parallel
ctest --test-dir build-player -C Release --output-on-failure
.\build-player\player\Release\pf-frc-check.exe --mpcvr
```

无 Vulkan SDK 时去掉两个 Vulkan 相关开关，使用新的构建目录。CPU 构建无需 Vulkan 加载器。CTest 自动运行免注册的 DirectShow 测试。安装 MPC-VR 的连接检查单独执行。脚本仅在同目录有 pf-stream-tests.exe 时运行两项 Vulkan 检查，源码构建请使用上述 CTest 命令。

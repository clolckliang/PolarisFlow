# PolarisFlowFRC.ax 安装、卸载与自检。
#
#   .\tools\install_frc.ps1              # 只检查：文件、导出、注册状态、播放环境
#   .\tools\install_frc.ps1 -DryRun      # 只打印注册/卸载计划，不改注册表
#   .\tools\install_frc.ps1 -Register    # 注册（需要管理员 PowerShell）
#   .\tools\install_frc.ps1 -Unregister  # 卸载（需要管理员 PowerShell）
#
# 播放器侧的步骤见 docs/frc-quickstart.md。滤镜默认透传，只有 POLARISFLOW_FRC=1 才插帧。
param(
    [switch]$Register,
    [switch]$Unregister,
    [switch]$DryRun,
    [string]$Path = ''
)

$ErrorActionPreference = 'Stop'

$frcId = '{2F6C1B40-9D3A-4E77-8C21-5AB46D0F9318}'
$pageId = '{6C2A8F35-41D0-4B7E-8352-7A19C62D04BF}'
$stockMpc = '{71F080AA-8661-4093-B15E-4F6903E77D0A}'
$exports = 'DllGetClassObject', 'DllCanUnloadNow', 'DllRegisterServer', 'DllUnregisterServer'

if (-not ('PolarisNative' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PolarisNative {
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)]
    public static extern IntPtr LoadLibraryW(string path);
    [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Ansi)]
    public static extern IntPtr GetProcAddress(IntPtr module, string name);
    [DllImport("kernel32")]
    public static extern bool FreeLibrary(IntPtr module);
}
public delegate int HResultCall();
'@
}

function Test-Elevated {
    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    return $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
}

function Find-Filter {
    if ($Path) {
        if (-not (Test-Path -LiteralPath $Path)) { throw "找不到 $Path" }
        return (Resolve-Path -LiteralPath $Path).Path
    }
    $root = Split-Path $PSScriptRoot -Parent
    foreach ($candidate in @(
            (Join-Path $root 'build-frc\renderer\frc\Release\PolarisFlowFRC.ax'),
            (Join-Path $root 'build-frc\renderer\frc\Debug\PolarisFlowFRC.ax'))) {
        if (Test-Path -LiteralPath $candidate) { return (Resolve-Path -LiteralPath $candidate).Path }
    }
    throw '找不到已构建的 PolarisFlowFRC.ax，先运行 tools/run_tests.ps1 -Filter'
}

function Get-InprocServer([string]$clsid) {
    $key = "Registry::HKEY_CLASSES_ROOT\CLSID\$clsid\InprocServer32"
    if (-not (Test-Path -LiteralPath $key)) { return $null }
    return (Get-ItemProperty -LiteralPath $key).'(default)'
}

function Test-Exports([string]$file) {
    $module = [PolarisNative]::LoadLibraryW($file)
    if ($module -eq [IntPtr]::Zero) {
        return @{ ok = $false; missing = @($exports); error = "LoadLibrary 失败，Win32 错误 $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" }
    }
    $missing = @()
    foreach ($name in $exports) {
        if ([PolarisNative]::GetProcAddress($module, $name) -eq [IntPtr]::Zero) { $missing += $name }
    }
    [PolarisNative]::FreeLibrary($module) | Out-Null
    return @{ ok = $missing.Count -eq 0; missing = $missing; error = '' }
}

function Invoke-ComEntry([string]$file, [string]$name) {
    $module = [PolarisNative]::LoadLibraryW($file)
    if ($module -eq [IntPtr]::Zero) {
        throw "无法加载 $file，Win32 错误 $([Runtime.InteropServices.Marshal]::GetLastWin32Error())"
    }
    try {
        $proc = [PolarisNative]::GetProcAddress($module, $name)
        if ($proc -eq [IntPtr]::Zero) { throw "缺少导出 $name" }
        $fn = [Runtime.InteropServices.Marshal]::GetDelegateForFunctionPointer($proc, [HResultCall])
        return [int]$fn.Invoke()
    } finally {
        [PolarisNative]::FreeLibrary($module) | Out-Null
    }
}

function Get-InstallLog {
    $path = Join-Path ([IO.Path]::GetTempPath()) 'PolarisFlowFRC-install.log'
    if (Test-Path -LiteralPath $path) { return @{ path = $path; tail = (Get-Content -LiteralPath $path -Tail 4) } }
    return $null
}

function Show-Status([string]$file) {
    $item = Get-Item -LiteralPath $file
    Write-Host '=== PolarisFlowFRC.ax ==='
    Write-Host ("文件        : {0} ({1:N0} 字节)" -f $file, $item.Length)
    $probe = Test-Exports $file
    if ($probe.ok) {
        Write-Host '导出        : OK (4/4)' -ForegroundColor Green
    } else {
        Write-Host ("导出        : 缺失 {0} {1}" -f ($probe.missing -join ', '), $probe.error) -ForegroundColor Red
    }
    $registered = Get-InprocServer $frcId
    if ($registered) {
        $same = $registered -eq $file
        Write-Host ("CLSID 注册  : {0}{1}" -f $registered, $(if ($same) { '' } else { '  (与当前文件不同)' })) -ForegroundColor $(if ($same) { 'Green' } else { 'Yellow' })
    } else {
        Write-Host 'CLSID 注册  : 未注册' -ForegroundColor Yellow
    }
    if (Test-Path -LiteralPath "Registry::HKEY_CLASSES_ROOT\CLSID\$frcId\Instance") {
        Write-Host '滤镜注册    : 已登记到 DirectShow 滤镜列表'
    } else {
        Write-Host '滤镜注册    : 未登记（播放器需要手动添加为外部滤镜）' -ForegroundColor Yellow
    }
    if (Get-InprocServer $pageId) {
        Write-Host '属性页注册  : 已注册'
    } else {
        Write-Host '属性页注册  : 未注册' -ForegroundColor Yellow
    }

    Write-Host ''
    Write-Host '=== 播放环境 ==='
    $mpc = Get-InprocServer $stockMpc
    if ($mpc) {
        Write-Host ("MPCVR       : {0}" -f $mpc)
    } else {
        Write-Host 'MPCVR       : 未注册（滤镜没有下游渲染器）' -ForegroundColor Red
    }
    $players = @(
        'C:\Program Files\DAUM\PotPlayer\PotPlayerMini64.exe',
        'C:\Program Files (x86)\DAUM\PotPlayer\PotPlayerMini.exe')
    $found = $players | Where-Object { Test-Path -LiteralPath $_ }
    if ($found) {
        Write-Host ("PotPlayer   : {0}" -f ($found -join ', '))
    } else {
        Write-Host 'PotPlayer   : 未在常见路径找到' -ForegroundColor Yellow
    }
    if ($env:POLARISFLOW_FRC -eq '1') {
        Write-Host 'POLARISFLOW_FRC : 1（插帧开启）'
    } else {
        Write-Host 'POLARISFLOW_FRC : 未设置（透传）'
    }
    Write-Host ''
    Write-Host '播放器设置与硬件加速的要求见 docs/frc-quickstart.md。'
}

function Install-Filter([string]$file) {
    $existing = Get-InprocServer $frcId
    if ($existing -and $existing -ne $file) {
        throw "该 CLSID 已指向 $existing。先卸载旧副本（-Unregister），避免覆盖别的目录。"
    }
    $hr = Invoke-ComEntry $file 'DllRegisterServer'
    if ($hr -ne 0) {
        # 注册失败时尽量清掉可能写了一半的注册表项。
        try { Invoke-ComEntry $file 'DllUnregisterServer' | Out-Null } catch { }
        $log = Get-InstallLog
        $detail = if ($log) { "`n$($log.tail -join "`n")" } else { '' }
        throw ("DllRegisterServer 返回 0x{0:X8}{1}" -f ($hr -band 0xffffffff), $detail)
    }
    $now = Get-InprocServer $frcId
    if (-not $now) {
        try { Invoke-ComEntry $file 'DllUnregisterServer' | Out-Null } catch { }
        throw '注册后仍找不到 CLSID，检查是否用管理员 PowerShell 运行、以及文件是否完整。'
    }
    Write-Host ("已注册: {0}" -f $now) -ForegroundColor Green
    $log = Get-InstallLog
    if ($log) {
        Write-Host '安装日志（%TEMP%\PolarisFlowFRC-install.log）:'
        $log.tail | ForEach-Object { Write-Host "  $_" }
    }
    Write-Host '下一步：播放器添加外部滤镜，并把硬件加速改为「无」。'
}

function Remove-Filter([string]$file) {
    $existing = Get-InprocServer $frcId
    if (-not $existing) {
        Write-Host '未注册，无需卸载。'
        return
    }
    if ($existing -ne $file) {
        throw "注册的是 $existing，不是当前文件。请对该副本执行 -Unregister -Path。"
    }
    $hr = Invoke-ComEntry $file 'DllUnregisterServer'
    if ($hr -ne 0) {
        $log = Get-InstallLog
        $detail = if ($log) { "`n$($log.tail -join "`n")" } else { '' }
        throw ("DllUnregisterServer 返回 0x{0:X8}{1}" -f ($hr -band 0xffffffff), $detail)
    }
    if (Get-InprocServer $frcId) { throw '卸载后 CLSID 仍存在，请检查权限。' }
    Write-Host '已卸载。' -ForegroundColor Green
}

$file = Find-Filter
if ($Register -and $Unregister) { throw '不能同时注册和卸载。' }
if ($DryRun) {
    $existing = Get-InprocServer $frcId
    if ($Register) {
        Write-Host "试运行：将对 $file 调用 DllRegisterServer（当前 CLSID: $existing）"
    } elseif ($Unregister) {
        Write-Host "试运行：将对 $file 调用 DllUnregisterServer（当前 CLSID: $existing）"
    } else {
        Write-Host '试运行：仅检查，不修改注册表。'
    }
    Show-Status $file
    return
}
if ($Register -or $Unregister) {
    if (-not (Test-Elevated)) {
        throw '注册与卸载需要管理员权限：请用「以管理员身份运行」打开 PowerShell 再执行。'
    }
    if ($Register) { Install-Filter $file } else { Remove-Filter $file }
}
Show-Status $file

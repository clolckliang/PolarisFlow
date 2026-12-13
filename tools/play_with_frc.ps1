# 用插帧开关启动 PotPlayer。
#
#   .\tools\play_with_frc.ps1                       # 只启动播放器
#   .\tools\play_with_frc.ps1 -File "D:\movie.mkv"  # 启动并打开文件
#   .\tools\play_with_frc.ps1 -Off                  # 关闭插帧（透传）
#
# 环境变量必须由启动进程带上，从资源管理器双击启动不会读到它。
param(
    [string]$File = '',
    [switch]$Off
)

$ErrorActionPreference = 'Stop'

$candidates = @(
    'C:\Program Files\Pure Codec\x64\PotPlayerMini64.exe',
    'C:\Program Files\DAUM\PotPlayer\PotPlayerMini64.exe',
    'C:\Program Files (x86)\DAUM\PotPlayer\PotPlayerMini.exe'
)
$player = $candidates | Where-Object { Test-Path -LiteralPath $_ } | Select-Object -First 1
if (-not $player) { throw '找不到 PotPlayer，请先安装或用 -File 指定播放器路径。' }

if ($Off) {
    Remove-Item Env:POLARISFLOW_FRC -ErrorAction SilentlyContinue
    Write-Host '插帧开关：关闭（透传）'
} else {
    $env:POLARISFLOW_FRC = '1'
    Write-Host '插帧开关：开启'
}

$arguments = @()
if ($File) {
    if (-not (Test-Path -LiteralPath $File)) { throw "找不到文件 $File" }
    $arguments += (Resolve-Path -LiteralPath $File).Path
}

Write-Host "播放器：$player"
if ($arguments.Count -gt 0) {
    Start-Process -FilePath $player -ArgumentList $arguments
} else {
    Start-Process -FilePath $player
}
Start-Sleep -Seconds 2

$process = Get-Process PotPlayerMini64, PotPlayerMini -ErrorAction SilentlyContinue | Select-Object -First 1
if ($process) {
    $module = $process.Modules | Where-Object { $_.ModuleName -match 'PolarisFlowFRC' }
    if ($module) {
        Write-Host 'PolarisFlowFRC.ax 已加载' -ForegroundColor Green
    } else {
        Write-Host '滤镜未加载：确认它已在「滤镜优先权」中启用（播放文件后才会进图）' -ForegroundColor Yellow
    }
    $log = Join-Path ([IO.Path]::GetTempPath()) 'PolarisFlowFRC-play.log'
    if (Test-Path -LiteralPath $log) {
        Write-Host '最近的启动记录：'
        Get-Content -LiteralPath $log -Tail 3 | ForEach-Object { Write-Host "  $_" }
    }
}

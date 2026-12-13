# 安装/还原「渲染器包装模式」：用 PolarisFlowRenderer.ax 顶替 Pure Codec 的
# MpcVideoRenderer64.ax，内部再加载备份出的真 MPCVR 做实际渲染。
#
#   .\tools\install_renderer.ps1              # 安装（需要管理员，会弹 UAC）
#   .\tools\install_renderer.ps1 -Uninstall   # 还原原版 MPCVR
#
# 还原只恢复文件与内部路径，不删除构建产物。
param(
    [switch]$Uninstall,
    [string]$Build = ''
)

$ErrorActionPreference = 'Stop'

$targetDir = 'C:\Program Files\Pure Codec\x64\MPCVR'
$target = Join-Path $targetDir 'MpcVideoRenderer64.ax'
$backup = Join-Path $targetDir 'MpcVideoRenderer64.stock.ax'

if (-not (Test-Path -LiteralPath $targetDir)) {
    throw "找不到 MPCVR 目录：$targetDir（只支持 Pure Codec 版 PotPlayer）"
}

$identity = [Security.Principal.WindowsIdentity]::GetCurrent()
$admin = ([Security.Principal.WindowsPrincipal]$identity).IsInRole(
    [Security.Principal.WindowsBuiltInRole]::Administrator)

if (-not $admin) {
    Write-Host '需要管理员权限，正在重新以管理员启动…'
    $extra = @()
    if ($Uninstall) { $extra += '-Uninstall' }
    if ($Build) { $extra += @('-Build', $Build) }
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"") + $extra
    Start-Process -FilePath 'powershell.exe' -ArgumentList $arguments -Verb RunAs
    return
}

if ($Uninstall) {
    if (-not (Test-Path -LiteralPath $backup)) {
        throw "没有找到备份 $backup，无法还原"
    }
    Copy-Item -LiteralPath $backup -Destination $target -Force
    Remove-ItemProperty -Path 'HKCU:\Software\PolarisFlow' -Name 'InnerMpcvr' -ErrorAction SilentlyContinue
    Write-Host '已还原原版 MPCVR，并移除内部渲染器路径。' -ForegroundColor Green
    return
}

if (-not $Build) {
    $repo = Split-Path $PSScriptRoot -Parent
    $Build = Join-Path $repo 'build-frc\renderer\frc\Release\PolarisFlowRenderer.ax'
}
if (-not (Test-Path -LiteralPath $Build)) {
    throw "找不到 $Build，先运行 .\tools\run_tests.ps1 -Filter"
}

if (-not (Test-Path -LiteralPath $backup)) {
    Copy-Item -LiteralPath $target -Destination $backup -Force
    Write-Host "已备份原版 MPCVR -> $backup"
}

Copy-Item -LiteralPath $Build -Destination $target -Force
New-Item -Path 'HKCU:\Software\PolarisFlow' -Force | Out-Null
Set-ItemProperty -Path 'HKCU:\Software\PolarisFlow' -Name 'InnerMpcvr' -Value $backup

Write-Host '安装完成：' -ForegroundColor Green
Write-Host "  $target  <-  PolarisFlowRenderer.ax"
Write-Host "  内部 MPCVR 内核：$backup"
Write-Host ''
Write-Host '播放：.\tools\play_with_frc.ps1 -File "..."' -ForegroundColor Yellow
Write-Host '不设置 POLARISFLOW_FRC 时为透传；还原：.\tools\install_renderer.ps1 -Uninstall'

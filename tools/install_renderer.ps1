# 安装/还原「渲染器包装模式」：用 PolarisFlowRenderer.ax 顶替 Pure Codec 的
# MpcVideoRenderer64.ax，内部再加载备份出的真 MPCVR 做实际渲染。
#
#   .\tools\install_renderer.ps1              # 安装（需要管理员，会弹 UAC）
#   .\tools\install_renderer.ps1 -DryRun      # 只打印将要执行的动作，不改文件/注册表
#   .\tools\install_renderer.ps1 -Uninstall   # 还原原版 MPCVR
#
# 还原只恢复文件与内部路径，不删除构建产物；备份文件保留以便再次安装。
param(
    [switch]$Uninstall,
    [switch]$DryRun,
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

function Restart-Elevated {
    $extra = @()
    if ($Uninstall) { $extra += '-Uninstall' }
    if ($Build) { $extra += @('-Build', $Build) }
    $arguments = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$PSCommandPath`"") + $extra
    Write-Host '需要管理员权限，正在重新以管理员启动…'
    Start-Process -FilePath 'powershell.exe' -ArgumentList $arguments -Verb RunAs
}

if ($Uninstall) {
    if (-not (Test-Path -LiteralPath $backup)) {
        if (Test-Path -LiteralPath $target) {
            Write-Host '没有备份文件：可能已经还原过，未做修改。' -ForegroundColor Yellow
            return
        }
        throw "没有找到备份 $backup，也没有原版 $target，无法还原"
    }
    if ($DryRun) {
        Write-Host "试运行：将用 $backup 覆盖 $target，并移除 HKCU:\\Software\\PolarisFlow\\InnerMpcvr。"
        return
    }
    if (-not $admin) { Restart-Elevated; return }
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
if (-not (Test-Path -LiteralPath $target)) {
    throw "找不到原版 MPCVR：$target。目录存在但文件缺失，先确认 Pure Codec 安装完整。"
}

if ($DryRun) {
    $backupState = if (Test-Path -LiteralPath $backup) { '已存在，保留' } else { '将创建' }
    Write-Host "试运行：备份 $backup （$backupState）"
    Write-Host "试运行：复制 $Build -> $target"
    Write-Host "试运行：写入 HKCU:\\Software\\PolarisFlow\\InnerMpcvr = $backup"
    return
}

if (-not $admin) { Restart-Elevated; return }

try {
    if (-not (Test-Path -LiteralPath $backup)) {
        Copy-Item -LiteralPath $target -Destination $backup -Force
        Write-Host "已备份原版 MPCVR -> $backup"
    }
    Copy-Item -LiteralPath $Build -Destination $target -Force
    New-Item -Path 'HKCU:\Software\PolarisFlow' -Force | Out-Null
    Set-ItemProperty -Path 'HKCU:\Software\PolarisFlow' -Name 'InnerMpcvr' -Value $backup
} catch {
    # 复制目标前一定已经存在备份；失败时尽量把原版放回去。
    if (Test-Path -LiteralPath $backup) {
        Copy-Item -LiteralPath $backup -Destination $target -Force
        Write-Warning '安装失败，已尝试回滚原版 MPCVR。'
    }
    throw
}

Write-Host '安装完成：' -ForegroundColor Green
Write-Host "  $target  <-  PolarisFlowRenderer.ax"
Write-Host "  内部 MPCVR 内核：$backup"
Write-Host ''
Write-Host '播放：.\tools\play_with_frc.ps1 -File "..."' -ForegroundColor Yellow
Write-Host '不设置 POLARISFLOW_FRC 时为透传；还原：.\tools\install_renderer.ps1 -Uninstall'

# SPDX-License-Identifier: GPL-3.0-or-later
# Build the optional, instrumented renderer in a new tree. No COM registration.
param([string]$Destination = (Join-Path (Split-Path -Parent $PSScriptRoot) 'build-edition'))

$ErrorActionPreference = 'Stop'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw 'Visual Studio Installer is required.' }
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.ATLMFC -property installationPath
if (!$vs) { throw 'Install Visual Studio with MSVC x64 and MFC/ATL.' }
$msbuild = Join-Path $vs 'MSBuild\Current\Bin\amd64\MSBuild.exe'
if (!(Test-Path -LiteralPath $msbuild)) {
    $msbuild = Join-Path $vs 'MSBuild\Current\Bin\MSBuild.exe'
}
if (!(Test-Path -LiteralPath $msbuild)) { throw 'MSBuild not found.' }
& python (Join-Path $PSScriptRoot 'prepare.py') $Destination
if ($LASTEXITCODE -ne 0) { throw 'Edition preparation failed. Use a new destination.' }
$stage = (Resolve-Path -LiteralPath $Destination).Path
& (Join-Path $stage 'build-support\get-nvidia-build-deps.ps1')
& (Join-Path $stage 'build-support\prepare-directml.ps1')
& $msbuild (Join-Path $stage 'MpcVideoRenderer.sln') '/t:MpcVideoRenderer:Rebuild' /m:2 /nr:false /p:Configuration=Release /p:Platform=x64
if ($LASTEXITCODE -ne 0) { throw 'Renderer build failed.' }
$filter = Join-Path $stage '_bin\Filter_x64\PolarisRenderer64.ax'
if (!(Test-Path -LiteralPath $filter -PathType Leaf)) { throw "Missing $filter" }
Write-Host "Built $filter"

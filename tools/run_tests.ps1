# 一键构建 + 全套测试（Windows / MSVC）。只做增量构建，不删除任何已有目录。
#
#   .\tools\run_tests.ps1                 # CPU + Vulkan 构建，跑全部 CTest，再做一次 CPU/Vulkan 对照
#   .\tools\run_tests.ps1 -SkipBuild      # 只跑测试
#   .\tools\run_tests.ps1 -Nvidia         # 额外用第二块 GPU（NVIDIA ICD）跑 gpu-parity 和 bench
#   .\tools\run_tests.ps1 -Quality        # 额外跑 tools/compare_mvu.py（需要 numpy，可选 VapourSynth）
#   .\tools\run_tests.ps1 -Filter         # 额外构建并测试 DirectShow 插帧滤镜（无需 GPU）
#
# 说明：需要 Vulkan SDK 才能构建 build-vk；没有则只做 CPU。CTest 的临时目录会指到
# build-vk/.ctest-tmp，避免只读或受限的 %TEMP% 影响 cli / edition-overlay。
param(
    [switch]$SkipBuild,
    [switch]$Nvidia,
    [switch]$Quality,
    [switch]$Filter
)

$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
if (-not (Test-Path (Join-Path $repo 'CMakeLists.txt'))) { throw "找不到仓库根目录：$repo" }

# --- 找 Visual Studio、CMake 和对应生成器 ---------------------------------
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vsPath = $null
$generator = $null
if (Test-Path $vswhere) {
    $vsPath = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $vsVersion = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationVersion
    if ($vsVersion) {
        switch ([int]([version]$vsVersion).Major) {
            18 { $generator = 'Visual Studio 18 2026' }
            17 { $generator = 'Visual Studio 17 2022' }
            16 { $generator = 'Visual Studio 16 2019' }
            15 { $generator = 'Visual Studio 15 2017' }
        }
    }
}
if (-not $generator) { throw '未找到带 C++ 工具集的 Visual Studio（需要 2017 或更新版本）' }

$cmake = $null
if ($vsPath) {
    $candidate = Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (Test-Path $candidate) { $cmake = $candidate }
}
if (-not $cmake) {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if ($cmd) { $cmake = $cmd.Source }
}
if (-not $cmake) { throw '找不到 cmake.exe' }
$ctest = Join-Path (Split-Path $cmake) 'ctest.exe'
if (-not (Test-Path $ctest)) { $ctest = (Get-Command ctest -ErrorAction Stop).Source }

& $cmake --help | Out-Null
if (-not (& $cmake --help | Select-String -SimpleMatch $generator)) {
    Write-Warning "当前 CMake 不认识生成器 '$generator'，改用 PATH 中的 cmake 试试"
    $cmake = (Get-Command cmake -ErrorAction Stop).Source
    $ctest = (Get-Command ctest -ErrorAction Stop).Source
}

# --- Vulkan SDK ------------------------------------------------------------
$sdk = [Environment]::GetEnvironmentVariable('VULKAN_SDK', 'User')
if (-not $sdk) { $sdk = $env:VULKAN_SDK }
if ($sdk -and (Test-Path (Join-Path $sdk 'Bin\glslangValidator.exe'))) {
    $env:VULKAN_SDK = $sdk
    $env:VK_SDK_PATH = $sdk
    $env:PATH = (Join-Path $sdk 'Bin') + ';' + $env:PATH
    Write-Host "Vulkan SDK: $sdk"
} else {
    Write-Warning '未找到 Vulkan SDK（需要 glslangValidator），跳过 Vulkan 构建与 GPU 测试'
    $sdk = $null
}
Write-Host "CMake: $cmake"
Write-Host "Generator: $generator"

# Keep CTest on the interpreter that has the Python extras (numpy for metrics).
$pythonFlag = @()
$python = Get-Command python -ErrorAction SilentlyContinue
if ($python) {
    $pythonFlag = @("-DPython3_EXECUTABLE=$($python.Source)")
    Write-Host "Python: $($python.Source)"
}

# --- 临时目录 --------------------------------------------------------------
$tmp = Join-Path $repo 'build-vk\.ctest-tmp'
New-Item -ItemType Directory -Force $tmp | Out-Null
$savedTemp = $env:TEMP
$savedTmp = $env:TMP
$env:TEMP = $tmp
$env:TMP = $tmp

$failed = $false
Push-Location $repo
try {
    if (-not $SkipBuild) {
        Write-Host "`n== 构建 CPU =="
        & $cmake -S . -B build -G $generator -A x64 @pythonFlag
        & $cmake --build build --config Release --parallel
        if ($LASTEXITCODE -ne 0) { throw 'CPU 构建失败' }

        if ($sdk) {
            Write-Host "`n== 构建 Vulkan + MPC-VR =="
            & $cmake -S . -B build-vk -G $generator -A x64 `
                -DPF_VULKAN=ON -DPF_GPU_TESTS=ON -DPF_MPCVR=ON @pythonFlag
            & $cmake --build build-vk --config Release --parallel
            if ($LASTEXITCODE -ne 0) { throw 'Vulkan 构建失败' }
        }

        if ($Filter) {
            Write-Host "`n== 构建 DirectShow 插帧滤镜 =="
            $gpu = '-DPF_VULKAN=OFF'
            if ($sdk) { $gpu = '-DPF_VULKAN=ON' }
            & $cmake -S . -B build-frc -G $generator -A x64 -DPF_FRC=ON $gpu @pythonFlag
            & $cmake --build build-frc --config Release --parallel
            if ($LASTEXITCODE -ne 0) { throw '滤镜构建失败' }
        }
    }

    Write-Host "`n== CTest: CPU =="
    & $ctest --test-dir build -C Release --output-on-failure
    if ($LASTEXITCODE -ne 0) { $failed = $true }

    if (Test-Path (Join-Path $repo 'build-vk\CMakeCache.txt')) {
        Write-Host "`n== CTest: Vulkan + MPC-VR =="
        & $ctest --test-dir build-vk -C Release --output-on-failure
        if ($LASTEXITCODE -ne 0) { $failed = $true }
    }

    if ($Filter -and (Test-Path (Join-Path $repo 'build-frc\CMakeCache.txt'))) {
        Write-Host "`n== CTest: DirectShow 插帧滤镜 =="
        # The filter tests describe the default (passthrough) state; keep the
        # playback switch out of their environment.
        $savedFrc = $env:POLARISFLOW_FRC
        $savedGpu = $env:POLARISFLOW_FRC_GPU
        try {
            Remove-Item Env:POLARISFLOW_FRC -ErrorAction SilentlyContinue
            Remove-Item Env:POLARISFLOW_FRC_GPU -ErrorAction SilentlyContinue
            & $ctest --test-dir build-frc -C Release --output-on-failure
            if ($LASTEXITCODE -ne 0) { $failed = $true }
        } finally {
            if ($savedFrc) { $env:POLARISFLOW_FRC = $savedFrc }
            if ($savedGpu) { $env:POLARISFLOW_FRC_GPU = $savedGpu }
        }
    }

    # --- CPU / Vulkan 逐字节对照 ------------------------------------------
    $convert = 'build\Release\pf-convert.exe'
    $vkConvert = 'build-vk\Release\pf-convert.exe'
    if ((Test-Path $convert) -and (Test-Path $vkConvert)) {
        Write-Host "`n== CPU / Vulkan 对照（320x180 24 -> 60）=="
        $input = 'build\input.nv12'
        if (-not (Test-Path $input)) {
            ffmpeg -v error -y -f lavfi -i 'testsrc2=size=320x180:rate=24:duration=1' `
                -pix_fmt nv12 -f rawvideo $input
        }
        Remove-Item 'build\cpu.nv12', 'build\gpu.nv12' -ErrorAction SilentlyContinue
        & $convert 320 180 24 60 $input build/cpu.nv12 4
        & $vkConvert 320 180 24 60 $input build/gpu.nv12 4 --vulkan --stats
        $cpuHash = (Get-FileHash 'build\cpu.nv12' -Algorithm SHA256).Hash
        $gpuHash = (Get-FileHash 'build\gpu.nv12' -Algorithm SHA256).Hash
        if ($cpuHash -eq $gpuHash) {
            Write-Host "PASS  CPU = Vulkan  $cpuHash"
        } else {
            Write-Warning "FAIL  CPU $cpuHash != Vulkan $gpuHash"
            $failed = $true
        }
    }

    if (Test-Path 'build-vk\renderer\Release\pf-ax-check.exe') {
        Write-Host "`n== pf-ax-check =="
        Push-Location 'build-vk\renderer\Release'
        try {
            & .\pf-ax-check.exe .\PolarisFlow.ax
            & .\pf-ax-check.exe .\PolarisFlow.ax --backend
        } finally { Pop-Location }
    }

    # --- 可选：第二块 GPU --------------------------------------------------
    if ($Nvidia -and (Test-Path 'build-vk\Release\pf-tests.exe')) {
        $icd = Get-ChildItem "$env:WINDIR\System32\DriverStore\FileRepository" `
            -Filter 'nv-vk64.json' -Recurse -ErrorAction SilentlyContinue |
            Select-Object -First 1 -ExpandProperty FullName
        if ($icd) {
            Write-Host "`n== 第二块 GPU（VK_DRIVER_FILES）=="
            $env:VK_DRIVER_FILES = $icd
            & .\build-vk\Release\pf-tests.exe --vulkan
            & .\build-vk\Release\pf-bench.exe --quick --vulkan
            Remove-Item Env:VK_DRIVER_FILES -ErrorAction SilentlyContinue
        } else {
            Write-Warning '未找到 NVIDIA 的 ICD 清单，跳过'
        }
    }

    # --- 可选：画质对照 ----------------------------------------------------
    if ($Quality -and (Test-Path 'build-vk\Release\pf-convert.exe')) {
        Write-Host "`n== 画质对照（tools/compare_mvu.py）=="
        python tools/compare_mvu.py build-vk/Release/pf-convert.exe --vulkan
        if ($LASTEXITCODE -ne 0) { $failed = $true }
    }
} finally {
    Pop-Location
    $env:TEMP = $savedTemp
    $env:TMP = $savedTmp
}

if ($failed) {
    Write-Host "`n有检查未通过" -ForegroundColor Red
    exit 1
}
Write-Host "`n全部检查通过" -ForegroundColor Green

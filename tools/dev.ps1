<#
.SYNOPSIS
Fast inner-loop build & test runner for daily development and experiments.
Uses Ninja incremental builds (skips CMake reconfigure when build.ninja exists
and skips evidence manifest hashing). For formal qualification evidence, use
tools/build.ps1 or tools/prototype/run_native.ps1.
#>
param(
    [ValidateSet('msvc-prototype-dev','msvc-cpu','msvc-prototype')][string]$Preset = 'msvc-prototype-dev',
    [string]$Target,
    [string]$Filter,
    [switch]$Gpu,
    [switch]$Reconfigure,
    [switch]$SkipTests
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent $PSScriptRoot
$work = if ($env:OKUREAD_WORK_DIR) { [IO.Path]::GetFullPath($env:OKUREAD_WORK_DIR) } else { Join-Path $repo '.work' }
$build = Join-Path $work ("build\" + $Preset)

$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -version '[17.0,)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio 2022/2026 C++ tools not found.' }
$cmakeBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
$cuda = $env:CUDA_PATH
if ($Preset -ne 'msvc-cpu' -and -not $cuda) {
    $latest = Get-ChildItem 'C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA' -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
    if ($latest) { $cuda = $latest.FullName }
}
$cudaBins = if ($cuda -and (Test-Path -LiteralPath (Join-Path $cuda 'bin\x64'))) { "$cuda\bin\x64;$cuda\bin" } elseif ($cuda) { "$cuda\bin" } else { '' }
$trt = if ($env:TENSORRT_ROOT) { $env:TENSORRT_ROOT } else { [Environment]::GetEnvironmentVariable('TENSORRT_ROOT', 'User') }
$qt  = if ($env:QT6_DIR) { $env:QT6_DIR } else { [Environment]::GetEnvironmentVariable('QT6_DIR', 'User') }

$sw = [Diagnostics.Stopwatch]::StartNew()
$needConfigure = $Reconfigure -or -not (Test-Path -LiteralPath (Join-Path $build 'build.ninja'))
$workCmake = $work -replace '\\','/'
$targetArg = if ($Target) { " --target $Target" } else { '' }
$configureLine = if ($needConfigure) {
    $extra = if ($Preset -ne 'msvc-cpu') { " `"-DCUDAToolkit_ROOT=$cuda`" `"-DCMAKE_CUDA_COMPILER=$cuda\bin\nvcc.exe`"" } else { '' }
    "cmake --preset $Preset -B `"$build`" `"-DOKUREAD_WORK_DIR=$workCmake`"$extra || exit /b 1"
} else { '' }

$cmd = @"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PATH=$cmakeBin;$ninjaBin;$cudaBins;%PATH%"
$(if ($cuda) { "set `"CUDA_PATH=$cuda`"" })
$(if ($trt)  { "set `"TENSORRT_ROOT=$trt`"" })
$(if ($qt)   { "set `"QT6_DIR=$qt`"" })
cd /d "$repo"
$configureLine
cmake --build "$build"$targetArg || exit /b 1
"@
$tmpCmd = Join-Path $env:TEMP ("okuread-dev-" + [guid]::NewGuid().ToString('N') + '.cmd')
try {
    $cmd | Set-Content -LiteralPath $tmpCmd -Encoding ascii
    & $env:ComSpec /d /c $tmpCmd
    if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)" }
} finally {
    Remove-Item -LiteralPath $tmpCmd -Force -ErrorAction SilentlyContinue
}
$buildSec = $sw.Elapsed.TotalSeconds
Write-Host ("Built [$Preset] in {0:N2}s" -f $buildSec)

if (-not $SkipTests) {
    $toolsVer = (Get-Content -LiteralPath (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -Raw).Trim()
    $compilerBin = Join-Path $vs ("VC\Tools\MSVC\$toolsVer\bin\Hostx64\x64")
    $env:PATH = "$compilerBin;$cudaBins;$env:PATH"
    $ctest = Join-Path $cmakeBin 'ctest.exe'
    $jobs = [Math]::Min(8, [Math]::Max(2, [Environment]::ProcessorCount))
    $args = @('--test-dir', $build, '-L', '^window-free$', '--parallel', $jobs, '--no-tests=error', '--output-on-failure')
    if ($Filter) { $args += @('-R', $Filter) }
    $tsw = [Diagnostics.Stopwatch]::StartNew()
    & $ctest @args
    if ($LASTEXITCODE -ne 0) { throw "CTest failed ($LASTEXITCODE)" }
    if ($Gpu -and $Preset -ne 'msvc-cpu') {
        $env:TENSORRT_ROOT = $trt
        & (Join-Path $build 'oku_read_gpu_tests.exe')
        if ($LASTEXITCODE -ne 0) { throw "oku_read_gpu_tests failed ($LASTEXITCODE)" }
        & (Join-Path $build 'oku_read_line_appearance_tests.exe')
        if ($LASTEXITCODE -ne 0) { throw "oku_read_line_appearance_tests failed ($LASTEXITCODE)" }
        & (Join-Path $build 'oku_read_worker.exe') --offscreen-self-test
        if ($LASTEXITCODE -ne 0) { throw "oku_read_worker --offscreen-self-test failed ($LASTEXITCODE)" }
    }
    Write-Host ("Tests passed in {0:N2}s (total {1:N2}s)" -f $tsw.Elapsed.TotalSeconds, $sw.Elapsed.TotalSeconds)
}

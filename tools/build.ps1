param(
    [ValidateSet('msvc-cpu','msvc-directml','msvc-vulkan','msvc-hybrid','msvc-cuda-debug','msvc-cuda-release','msvc-prototype','msvc-prototype-dev')][string]$Preset = 'msvc-cpu',
    [string]$CudaToolkit = $env:CUDA_PATH,
    [string]$WorkDirectory = $env:OKUREAD_WORK_DIR,
    [switch]$SkipTests,
    [switch]$DesktopReserved,
    [string]$BuildDirectory,
    [string]$TestFilter,
    [ValidateSet('oku_read_bench','oku_read_ocr_accuracy','oku_read_rerender_accuracy','oku_read_vulkan_inference','oku_read_tensorrt_inference','oku_read_directml_ocr_cli')][string]$BenchmarkTarget
)
$ErrorActionPreference = 'Stop'
if ($BenchmarkTarget -and (-not $SkipTests -or $DesktopReserved -or $TestFilter)) {
    throw 'Build a standalone benchmark with -SkipTests and no desktop or test options.'
}
$buildTarget = if ($BenchmarkTarget) { ' --target ' + $BenchmarkTarget } else { '' }
if($DesktopReserved -and -not $SkipTests -and $Preset -notin 'msvc-prototype','msvc-prototype-dev') { throw 'Native method qualification requires the prototype private-desktop host. Other presets run only window-free tests.' }
$repo = Split-Path -Parent $PSScriptRoot
$workRoot = if($WorkDirectory) { [IO.Path]::GetFullPath($WorkDirectory) } else { Join-Path $repo '.work' }
$binaryDir = if($BuildDirectory) { [IO.Path]::GetFullPath($BuildDirectory) } else { Join-Path $workRoot ("build\" + $Preset) }
$buildRoot = Join-Path $workRoot 'build\'
if(-not $binaryDir.StartsWith($buildRoot,[StringComparison]::OrdinalIgnoreCase)) { throw "BuildDirectory must be under $buildRoot (or set -WorkDirectory / OKUREAD_WORK_DIR)." }
if(Get-Process -Name oku_read -ErrorAction SilentlyContinue | Where-Object { $_.Path -and (Split-Path -Parent $_.Path) -eq $binaryDir }) { throw 'OkuRead is using this build directory. Close it or select a different BuildDirectory.' }
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vsRange = '[17.0,)'
$vs = & $vswhere -version $vsRange -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath | Select-Object -First 1
if (-not $vs) { throw "Required Visual Studio C++ tools ($vsRange) not found." }
$cmakeBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
$evidenceRoot = Join-Path $workRoot 'evidence'
$run = Join-Path $evidenceRoot ('build-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run -Force | Out-Null
$arguments = @('--preset', $Preset,'-B',$binaryDir)
$arguments += '-DOKUREAD_WORK_DIR=' + ($workRoot -replace '\\','/')
$arguments += '-DOKUREAD_ENABLE_WINDOW_TESTS=' + $(if($DesktopReserved) { 'ON' } else { 'OFF' })
$arguments += '-DOKUREAD_ENABLE_ISOLATED_UI_TESTS=OFF'
if ($Preset -in 'msvc-vulkan','msvc-directml','msvc-hybrid' -and -not $env:ncnn_DIR) {
    $localNcnn = Join-Path $workRoot 'deps\ncnn-20261020-windows-vs2022\x64\lib\cmake\ncnn'
    if (Test-Path -LiteralPath (Join-Path $localNcnn 'ncnnConfig.cmake')) {
        $arguments += '-Dncnn_DIR=' + ($localNcnn -replace '\\','/')
    }
}
$cudaSetup = ''
if ($Preset -notin 'msvc-cpu','msvc-directml','msvc-vulkan') {
    if (-not $CudaToolkit) {
        $latestCuda = Get-ChildItem 'C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA' -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
        if ($latestCuda) { $CudaToolkit = $latestCuda.FullName }
    }
    if (-not $CudaToolkit -or -not (Test-Path -LiteralPath (Join-Path $CudaToolkit 'bin\nvcc.exe'))) { throw "CUDA toolkit missing (set CUDA_PATH or pass -CudaToolkit): $CudaToolkit" }
    $cudaBinPath = if (Test-Path -LiteralPath (Join-Path $CudaToolkit 'bin\x64')) { "$CudaToolkit\bin\x64;$CudaToolkit\bin" } else { "$CudaToolkit\bin" }
    $cudaSetup = "set `"CUDA_PATH=$CudaToolkit`"`r`nset `"PATH=$cudaBinPath;%PATH%`""
    $arguments += "-DCUDAToolkit_ROOT=$CudaToolkit"
    $arguments += "-DCMAKE_CUDA_COMPILER=$CudaToolkit\bin\nvcc.exe"
}
# Paths are quoted as cmd arguments; reject command metacharacters in overrides.
foreach ($path in @($repo, $vs, $workRoot, $run, $binaryDir) + $(if ($Preset -notin 'msvc-cpu','msvc-directml','msvc-vulkan') { @($CudaToolkit) } else { @() })) {
    if ($path -match '["%&|<>^\r\n]') { throw 'Unsupported shell metacharacter in build path.' }
}
$configure = ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
if($TestFilter -match '["%&|<>^\r\n]') { throw 'Unsupported shell metacharacter in test filter.' }
$filter = if($TestFilter) { ' -R "' + $TestFilter + '"' } else { '' }
$testLabels = if($DesktopReserved) { '^(headless|offscreen)$' } else { '^window-free$' }
$catalogFlag=if($DesktopReserved) { ' -AllowWindowTests' } else { '' }
$ctestJobs = [Math]::Min(8, [Math]::Max(2, [Environment]::ProcessorCount))
$executeTests=if($DesktopReserved) { '"'+(Join-Path $binaryDir 'oku_read_desktop_host.exe')+'" "'+$run+'" 300000 methods'+$(if($TestFilter) { ' "'+$TestFilter+'"' } else { '' }) } else { 'ctest --test-dir "'+$binaryDir+'" -L "'+$testLabels+'"'+$filter+' --parallel '+$ctestJobs+' --no-tests=error --output-on-failure' }
$testCommand = if ($SkipTests) { '' } else { @"
ctest --test-dir "$binaryDir" --show-only=json-v1 > "$run\test-catalog.json"
if errorlevel 1 exit /b 1
powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File "$repo\tools\test_catalog.ps1" -Catalog "$run\test-catalog.json"$catalogFlag
if errorlevel 1 exit /b 1
$executeTests
if errorlevel 1 exit /b 1
"@ }
$script = Join-Path $run 'build.cmd'
@"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "PATH=$cmakeBin;$ninjaBin;%PATH%"
$cudaSetup
cd /d "$repo"
cmake $configure
if errorlevel 1 exit /b 1
cmake --build "$binaryDir"$buildTarget
if errorlevel 1 exit /b 1
$testCommand
exit /b 0
"@ | Set-Content -LiteralPath $script -Encoding ascii
$exitCode = 1
$startedUtc = [DateTime]::UtcNow
try {
    $ErrorActionPreference = 'Continue'
    & $env:ComSpec /d /c $script 2>&1 | Tee-Object -FilePath (Join-Path $run 'output.log')
    $exitCode = $LASTEXITCODE
} finally {
    $ErrorActionPreference = 'Stop'
    $testLogs = Join-Path $binaryDir 'Testing\Temporary'
    if (Test-Path -LiteralPath $testLogs) { Copy-Item -LiteralPath $testLogs -Destination (Join-Path $run 'ctest') -Recurse }
    $hashCachePath = Join-Path $evidenceRoot 'hash-cache.json'
    $hashCache = @{}
    if (Test-Path -LiteralPath $hashCachePath) {
        try {
            $loaded = Get-Content -LiteralPath $hashCachePath -Raw | ConvertFrom-Json
            foreach ($prop in $loaded.PSObject.Properties) { $hashCache[$prop.Name] = $prop.Value }
        } catch { $hashCache = @{} }
    }
    $hashCacheDirty = $false
    $cachedSha256 = {
        param([IO.FileInfo]$item)
        $key = $item.FullName
        $ticks = $item.LastWriteTimeUtc.Ticks
        $len = $item.Length
        $entry = $hashCache[$key]
        if ($entry -and $entry.len -eq $len -and $entry.ticks -eq $ticks) { return $entry.sha256 }
        $digest = (Get-FileHash -LiteralPath $key -Algorithm SHA256).Hash.ToLowerInvariant()
        $hashCache[$key] = [pscustomobject]@{ len = $len; ticks = $ticks; sha256 = $digest }
        $script:hashCacheDirty = $true
        return $digest
    }
    $binaries = @(Get-ChildItem -LiteralPath $binaryDir -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in '.exe','.dll','.lib' } | ForEach-Object {
        @{ name = $_.Name; sha256 = (& $cachedSha256 $_) }
    })
    $cmakeCache = Join-Path $binaryDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cmakeCache) { Copy-Item -LiteralPath $cmakeCache -Destination (Join-Path $run 'CMakeCache.txt') }
    $tracked = @(& git -C $repo ls-files --cached --others --exclude-standard)
    $hashes = @($tracked | ForEach-Object {
        $full = Join-Path $repo $_
        if (Test-Path -LiteralPath $full -PathType Leaf) {
            @{ path = $_; sha256 = (& $cachedSha256 (Get-Item -LiteralPath $full)) }
        }
    })
    if ($hashCacheDirty) {
        try { $hashCache | ConvertTo-Json -Compress -Depth 3 | Set-Content -LiteralPath $hashCachePath -Encoding utf8 } catch {}
    }
    $gpuInfo = @('not available')
    $gpuTool = Get-Command nvidia-smi -ErrorAction SilentlyContinue
    if ($gpuTool) { $gpuInfo = @(& $gpuTool.Source --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null) }
    $lastTestLog = Join-Path $testLogs 'LastTest.log'
    $testsRan = (Test-Path -LiteralPath $lastTestLog) -and (Get-Item -LiteralPath $lastTestLog).LastWriteTimeUtc -ge $startedUtc
    $methodIsolation=$false
    $hostLog=Join-Path $run 'host.jsonl'
    if($DesktopReserved -and -not $SkipTests -and (Test-Path -LiteralPath $hostLog)) {
        $events=@(Get-Content -LiteralPath $hostLog | ForEach-Object { $_ | ConvertFrom-Json })
        $created=$events | Where-Object event -eq 'desktop_created' | Select-Object -Last 1
        $ended=$events | Where-Object event -eq 'host_result' | Select-Object -Last 1
        $methodIsolation=$created.isolated -and $created.private_receives_input -eq $false -and $ended.passed -and $ended.method_tests -and $ended.host_desktop_leaks -eq 0 -and $ended.residual_processes -eq 0 -and $ended.private_windows_after_exit -eq 0 -and $ended.desktop_destroyed
        if(-not $methodIsolation) { $exitCode=1 }
    } elseif($DesktopReserved -and -not $SkipTests) { $exitCode=1 }
    if($testsRan) {
        Get-ChildItem -LiteralPath $binaryDir -File -Filter 'generated-*.png' | Where-Object LastWriteTimeUtc -ge $startedUtc | ForEach-Object {
            Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $run $_.Name)
        }
    }
    [ordered]@{
        schema = 1; utc = [DateTime]::UtcNow.ToString('o'); preset = $Preset; build_directory=$binaryDir; exit_code = $exitCode
        commit = (& git -C $repo rev-parse HEAD); source = $hashes; os = [Environment]::OSVersion.VersionString
        binaries = $binaries
        gpu = $gpuInfo; cpu=@(Get-CimInstance Win32_Processor -ErrorAction SilentlyContinue | ForEach-Object { @{name=$_.Name;cores=$_.NumberOfCores;logical_processors=$_.NumberOfLogicalProcessors} }); tests_executed_in_this_run = $testsRan; test_filter=$TestFilter
        test_scope = if($SkipTests) { 'none' } elseif($DesktopReserved) { 'window-methods' } else { 'window-free' }
        benchmark_target = $BenchmarkTarget
        window_tests_authorized = [bool]$DesktopReserved
        window_methods_isolated = [bool]$methodIsolation
        cuda_toolkit = if ($Preset -notin 'msvc-cpu','msvc-directml','msvc-vulkan') { $CudaToolkit } else { $null }
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained build evidence: $run"
}
if ($exitCode -ne 0) { throw "Build/validation failed ($exitCode); retained at $run" }

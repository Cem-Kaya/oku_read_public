param(
    [ValidateSet('msvc-cpu','msvc-cuda-debug','msvc-cuda-release','msvc-prototype')][string]$Preset = 'msvc-cpu',
    [string]$CudaToolkit = 'Z:\Projects\OkuRead\local-work-data\sdks\cuda-12.9',
    [switch]$SkipTests,
    [switch]$DesktopReserved,
    [string]$BuildDirectory,
    [string]$TestFilter
)
$ErrorActionPreference = 'Stop'
if($DesktopReserved -and -not $SkipTests -and $Preset -ne 'msvc-prototype') { throw 'Native method qualification requires the prototype private-desktop host. Other presets run only window-free tests.' }
$repo = Split-Path -Parent $PSScriptRoot
$binaryDir = if($BuildDirectory) { [IO.Path]::GetFullPath($BuildDirectory) } else { Join-Path 'Z:\Projects\OkuRead\local-work-data\build' $Preset }
if(-not $binaryDir.StartsWith('Z:\Projects\OkuRead\local-work-data\build\',[StringComparison]::OrdinalIgnoreCase)) { throw 'BuildDirectory must be a private build directory under Z:\Projects\OkuRead\local-work-data\build\.' }
if(Get-Process -Name oku_read -ErrorAction SilentlyContinue | Where-Object { $_.Path -and (Split-Path -Parent $_.Path) -eq $binaryDir }) { throw 'OkuRead is using this build directory. Close it or select a different BuildDirectory.' }
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio 2022 C++ tools are required.' }
$cmakeBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaBin = Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
$run = Join-Path 'Z:\Projects\OkuRead\local-work-data\evidence' ('build-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$arguments = @('--preset', $Preset,'-B',$binaryDir)
$arguments += '-DOKUREAD_ENABLE_WINDOW_TESTS=' + $(if($DesktopReserved) { 'ON' } else { 'OFF' })
$cudaSetup = ''
if ($Preset -ne 'msvc-cpu') {
    if (-not (Test-Path -LiteralPath (Join-Path $CudaToolkit 'bin\nvcc.exe'))) { throw "Pinned CUDA 12.9 toolkit missing: $CudaToolkit" }
    $cudaSetup = "set `"CUDA_PATH=$CudaToolkit`"`r`nset `"PATH=$CudaToolkit\bin;%PATH%`""
    $arguments += "-DCUDAToolkit_ROOT=$CudaToolkit"
    $arguments += "-DCMAKE_CUDA_COMPILER=$CudaToolkit\bin\nvcc.exe"
}
# Paths are quoted as cmd arguments; reject command metacharacters in overrides.
foreach ($path in @($repo, $vs, $CudaToolkit, $run,$binaryDir)) {
    if ($path -match '["%&|<>^\r\n]') { throw 'Unsupported shell metacharacter in build path.' }
}
$configure = ($arguments | ForEach-Object { '"' + $_ + '"' }) -join ' '
if($TestFilter -match '["%&|<>^\r\n]') { throw 'Unsupported shell metacharacter in test filter.' }
$filter = if($TestFilter) { ' -R "' + $TestFilter + '"' } else { '' }
$testLabels = if($DesktopReserved) { '^(headless|offscreen)$' } else { '^window-free$' }
$catalogFlag=if($DesktopReserved) { ' -AllowWindowTests' } else { '' }
$executeTests=if($DesktopReserved) { '"'+(Join-Path $binaryDir 'oku_read_desktop_host.exe')+'" "'+$run+'" 300000 methods'+$(if($TestFilter) { ' "'+$TestFilter+'"' } else { '' }) } else { 'ctest --test-dir "'+$binaryDir+'" -L "'+$testLabels+'"'+$filter+' --no-tests=error --output-on-failure' }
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
cmake --build "$binaryDir"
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
    $binaries = @(Get-ChildItem -LiteralPath $binaryDir -File -ErrorAction SilentlyContinue | Where-Object { $_.Extension -in '.exe','.dll','.lib' } | ForEach-Object {
        @{ name = $_.Name; sha256 = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
    })
    $cmakeCache = Join-Path $binaryDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cmakeCache) { Copy-Item -LiteralPath $cmakeCache -Destination (Join-Path $run 'CMakeCache.txt') }
    $tracked = @(& git -C $repo ls-files --cached --others --exclude-standard)
    $hashes = @($tracked | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object {
        @{ path = $_; sha256 = (Get-FileHash -LiteralPath (Join-Path $repo $_) -Algorithm SHA256).Hash.ToLowerInvariant() }
    })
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
        window_tests_authorized = [bool]$DesktopReserved
        window_methods_isolated = [bool]$methodIsolation
        cuda_toolkit = if ($Preset -ne 'msvc-cpu') { $CudaToolkit } else { $null }
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained build evidence: $run"
}
if ($exitCode -ne 0) { throw "Build/validation failed ($exitCode); retained at $run" }

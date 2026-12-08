param(
    [switch]$DesktopReserved,
    [switch]$Transparent,
    [string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-single-reading',
    [string]$WorkerDirectory,
    [string]$TestFilter,
    [string]$QualifiedEvidence
)
$ErrorActionPreference='Stop'
$root='Z:\Projects\OkuRead\local-work-data'
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'The diagnostic must build under the private OkuRead Z: build directory.' }
if(Get-Process -Name oku_read_reading_overlay,oku_read_source_line_label,oku_read_source_lines -ErrorAction SilentlyContinue | Where-Object { $_.Path -and (Split-Path -Parent $_.Path) -eq $build }) { throw 'This one-window build is already running; it was left unchanged.' }
$run=Join-Path (Join-Path $root 'evidence') ('single-reading-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$vswhere='C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs=& $vswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if(-not $vs) { throw 'The existing Visual Studio 2022 C++ toolchain is required.' }
$cmakeBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
$ninjaBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
foreach($path in @($build,$run,$PSScriptRoot,$vs,$WorkerDirectory)) { if($path -match '["%&|<>^\r\n]') { throw 'Unsupported build-path shell metacharacter.' } }
if($TestFilter -match '["%\r\n]') { throw 'Unsupported test filter metacharacter.' }
$script=Join-Path $run 'build.cmd'
@"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "PATH=$cmakeBin;$ninjaBin;%PATH%"
cmake -S "$PSScriptRoot" -B "$build" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DOKUREAD_OCR_WORKER_DIRECTORY=$WorkerDirectory"
if errorlevel 1 exit /b 1
cmake --build "$build"
if errorlevel 1 exit /b 1
exit /b 0
"@ | Set-Content -LiteralPath $script -Encoding ascii
$started=[DateTime]::UtcNow;$code=1;$qualified=$false;$app=$null;$manualPassed=$false
try {
    if($QualifiedEvidence) {
        $qualification=Get-Content -LiteralPath (Join-Path $QualifiedEvidence 'manifest.json') -Raw | ConvertFrom-Json
        if($qualification.exit_code -ne 0 -or -not $qualification.private_qualified -or $qualification.test_filter -or $qualification.build_directory -ne $build) { throw 'The prior one-window qualification is partial, not successful, or belongs to another build.' }
        foreach($file in $qualification.binaries) { if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified one-window binary changed.' } }
        foreach($file in $qualification.worker_binaries) { if((Get-FileHash -LiteralPath $file.path -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified OCR support binary changed.' } }
        foreach($file in $qualification.sources | Where-Object { [IO.Path]::GetFileName($_.path) -ne 'run.ps1' }) { if((Get-FileHash -LiteralPath $file.path -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A compiled one-window source changed after qualification.' } }
        $binary=Join-Path $build 'oku_read_reading_overlay.exe';$qualified=$true
    }else {
    $ErrorActionPreference='Continue'
    & $env:ComSpec /d /c $script 2>&1 | Tee-Object -FilePath (Join-Path $run 'build.log')
    $buildCode=$LASTEXITCODE;$ErrorActionPreference='Stop'
    if($buildCode -ne 0) { throw 'One-window diagnostic compilation failed.' }
    $binary=Join-Path $build 'oku_read_reading_overlay.exe'
    # Both private modes must refuse on the owner's desktop, before OLE/HWNDs.
    foreach($refusalBinary in @('oku_read_reading_overlay.exe','oku_read_source_line_label.exe','oku_read_source_lines.exe')) {
    foreach($mode in @('--private-check','--private-fixture')) {
        $start=New-Object Diagnostics.ProcessStartInfo
        $start.FileName=Join-Path $build $refusalBinary;$start.Arguments="$mode --overlay";$start.UseShellExecute=$false;$start.CreateNoWindow=$true
        $refusal=[Diagnostics.Process]::Start($start)
        try { if(-not $refusal.WaitForExit(3000)) { $refusal.Kill();$refusal.WaitForExit();throw 'Private-mode refusal timed out.' };if($refusal.ExitCode -ne 77) { throw 'Private mode failed to refuse the input desktop.' } }finally { $refusal.Dispose() }
    }
    }
    $hostStart=New-Object Diagnostics.ProcessStartInfo
    $hostStart.FileName=Join-Path $build 'oku_read_desktop_host.exe';$hostStart.Arguments=('"{0}" 900000 methods' -f $run)+$(if($TestFilter){' "'+$TestFilter+'"'}else{''});$hostStart.UseShellExecute=$false;$hostStart.CreateNoWindow=$true
    $hostStart.RedirectStandardOutput=$true;$hostStart.RedirectStandardError=$true
    $test=[Diagnostics.Process]::Start($hostStart);$stdout=$test.StandardOutput.ReadToEndAsync();$stderr=$test.StandardError.ReadToEndAsync()
    try {
        if(-not $test.WaitForExit(915000)) { $test.Kill();$test.WaitForExit();throw 'Independent private test host timed out.' }
        if(-not $stdout.Wait(3000) -or -not $stderr.Wait(3000)) { throw 'Private test output did not close.' }
        $stdout.Result | Set-Content -LiteralPath (Join-Path $run 'private.log') -Encoding utf8
        $stderr.Result | Set-Content -LiteralPath (Join-Path $run 'private-errors.log') -Encoding utf8
        $stdout.Result.TrimEnd() | Write-Host
        if($stderr.Result) { $stderr.Result.TrimEnd() | Write-Host }
        if($test.ExitCode -ne 0) { throw 'Private one-window reading qualification failed.' }
    }finally { $test.Dispose() }
    $events=@(Get-Content -LiteralPath (Join-Path $run 'host.jsonl') | ForEach-Object { $_ | ConvertFrom-Json })
    $created=$events | Where-Object event -eq desktop_created | Select-Object -Last 1
    $ended=$events | Where-Object event -eq host_result | Select-Object -Last 1
    $qualified=$created.isolated -and $created.private_receives_input -eq $false -and $ended.passed -and $ended.method_tests -and $ended.host_desktop_leaks -eq 0 -and $ended.residual_processes -eq 0 -and $ended.private_windows_after_exit -eq 0 -and $ended.desktop_destroyed
    if(-not $qualified) { throw 'Private desktop isolation/cleanup was not proved.' }
    }
    if($DesktopReserved) {
        if(Get-Process -Name oku_read -ErrorAction SilentlyContinue) { throw 'The full OkuRead app is still running. The isolated window was not launched.' }
        $launch=New-Object Diagnostics.ProcessStartInfo
        $launch.FileName=$binary;$launch.Arguments='--desktop-reserved --overlay --points 32'+$(if($Transparent){' --transparent'}else{''});$launch.WorkingDirectory=$run;$launch.UseShellExecute=$false;$launch.CreateNoWindow=$true
        $app=[Diagnostics.Process]::Start($launch)
        for($attempt=0;$attempt -lt 60;$attempt++) { $app.Refresh();if($app.HasExited) { throw 'Single reading window exited during startup.' };if($app.MainWindowHandle) { break };[Threading.Thread]::Sleep(50) }
        $inspect=New-Object Diagnostics.ProcessStartInfo
        $inspect.FileName=$binary;$inspect.Arguments=('--inspect-pid {0} --overlay' -f $app.Id)+$(if($Transparent){' --transparent'}else{''});$inspect.UseShellExecute=$false;$inspect.CreateNoWindow=$true;$inspect.RedirectStandardOutput=$true;$inspect.RedirectStandardError=$true
        $probe=[Diagnostics.Process]::Start($inspect);$observed=$probe.StandardOutput.ReadToEndAsync();$errors=$probe.StandardError.ReadToEndAsync()
        try {
            if(-not $probe.WaitForExit(8000)) { $probe.Kill();$probe.WaitForExit();throw 'Read-only manual-startup verification timed out.' }
            if(-not $observed.Wait(1000) -or -not $errors.Wait(1000)) { throw 'Manual-startup probe output did not close.' }
            $observed.Result | Set-Content -LiteralPath (Join-Path $run 'manual-startup.jsonl') -Encoding utf8
            $errors.Result | Set-Content -LiteralPath (Join-Path $run 'manual-startup-errors.log') -Encoding utf8
            if($probe.ExitCode -ne 0) { throw 'Manual-startup one-window verification failed.' }
        }finally { $probe.Dispose() }
        $manualPassed=$true
        Write-Host "One small native overlay is open (transparent background: $([bool]$Transparent)): Please try to read this. It stays until Close test, Escape or Alt+F4. No OCR, capture, tray, controls panel, or separate reading document."
    }
    $code=0
}finally {
    if($app -and -not $manualPassed -and -not $app.HasExited) { $app.Kill();$app.WaitForExit() }
    $sources=@('main.cpp','source_label_main.cpp','source_label_common.hpp','source_lines_main.cpp','source_lines.hpp','native_surfaces.hpp','native_diagnostics.hpp','native_blocks.hpp','block_visual.hpp','drawing_blocks.hpp','reading_blocks.hpp','source_export.hpp','control_placement.hpp','private_window_checks.hpp','fixture_content.hpp','source_line.hpp','source_projection.hpp','refresh_stream.hpp','refresh_broker.py','refresh_test.py','ocr_test.py','numeric_diagnostics_tests.py','decoder_test.py','CMakeLists.txt','run.ps1','run_ocr.ps1','..\desktop_host_main.cpp','..\runtime.manifest','..\snapshot_check_main.cpp','..\worker_main.cpp','..\image_diagnostic_main.cpp','..\run_image_diagnostic.py','..\..\..\src\prototype\pipeline.cpp','..\..\..\src\prototype\pipeline.hpp','..\..\..\include\okuread\prototype\gpu.hpp','..\..\..\cuda\prototype_ocr.cu','..\..\..\tests\prototype_gpu_tests.cpp','..\..\..\src\prototype\isolated_desktop.hpp','..\..\..\src\prototype\snapshot.hpp','..\..\..\src\prototype\protocol.hpp','..\..\..\src\prototype\text_policy.hpp','..\..\..\src\prototype\native_workflow.hpp','..\..\..\src\native\overlay_view.hpp','..\..\..\include\okuread\app\session.hpp','..\..\..\src\app\session.cpp','..\..\..\tests\native_workflow_tests.cpp','..\..\..\tests\native_control_placement_tests.cpp','..\..\..\tests\native_reading_blocks_tests.cpp','..\..\..\tests\native_block_visual_tests.cpp','..\..\..\tests\native_warp_visual_tests.cpp') | ForEach-Object { $path=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot $_));@{path=$path;sha256=(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()} }
    $binaries=@(Get-ChildItem -LiteralPath $build -Filter '*.exe' -File -ErrorAction SilentlyContinue | ForEach-Object { @{name=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} })
    $workerBinaries=@();if($WorkerDirectory) { $workerBinaries=@(Get-ChildItem -LiteralPath $WorkerDirectory -File | Where-Object Extension -in '.exe','.dll' | ForEach-Object { @{path=$_.FullName;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} }) }
    $testLog=Join-Path $build 'Testing\Temporary\LastTest.log'
    if(-not $QualifiedEvidence -and (Test-Path -LiteralPath $testLog)) { Copy-Item -LiteralPath $testLog -Destination (Join-Path $run 'LastTest.log') }
    [ordered]@{schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code;build_directory=$build;test_filter=$TestFilter;worker_directory=$WorkerDirectory;private_qualified=[bool]$qualified;native_source_geometry=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_source_lines=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_source_blocks=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_text_only=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_target_trace=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_independent_reading=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_projected_geometry=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);native_refresh_session=[bool]($qualified -and -not $TestFilter -and $WorkerDirectory);qualified_evidence=$QualifiedEvidence;sources=$sources;binaries=$binaries;worker_binaries=$workerBinaries;manual_launched=$manualPassed;manual_pid=if($app){$app.Id}else{$null};transparent_background=[bool]$Transparent;desktop_reserved=[bool]$DesktopReserved;generated_only=$true;native_richedit=$true;qt_loaded=$false;ocr=$false;capture=$false;images_saved=$false;recognized_text_saved=$false;windows_settings_changed=$false;physical_input_sent=$false;automatic_manual_close=$false;actual_speech_accepted=$false;os=[Environment]::OSVersion.VersionString;cpu=@(Get-CimInstance Win32_Processor | Select-Object Name,NumberOfCores,NumberOfLogicalProcessors);gpu=@(& nvidia-smi --query-gpu=name,driver_version --format=csv,noheader)} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    if($app) { $app.Dispose() }
    Write-Host "Retained one-window evidence: $run"
}



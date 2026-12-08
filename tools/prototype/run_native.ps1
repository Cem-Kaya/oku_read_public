param(
    [ValidateSet('Qualify','Launch')][string]$Mode='Qualify',
    [string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-native-app',
    [string]$TestFilter,
    [string]$PythonExecutable,
    [string]$QualifiedEvidence,
    [switch]$DesktopReserved,
    [switch]$AllowScreenshots,
    [switch]$Diagnostics
)
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$storage='Z:\Projects\OkuRead\local-work-data'
$build=[IO.Path]::GetFullPath($BuildDirectory).TrimEnd('\')
if(-not $build.StartsWith((Join-Path $storage 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'Use a private OkuRead build directory on Z:.' }
foreach($path in @($repo,$build,$PSScriptRoot)) { if($path -match '["%&|<>^\r\n]') { throw 'Unsupported shell metacharacter in a build path.' } }
if($TestFilter -match '["\r\n]') { throw 'Unsupported test filter.' }
$running=@(Get-Process -Name oku_read,oku_read_document,oku_read_worker,oku_read_native_app_probe,oku_read_desktop_host -ErrorAction SilentlyContinue | Where-Object { $_.Path -and (Split-Path -Parent $_.Path) -eq $build })
if($running.Count) { throw 'This build is in use. Its processes and binaries were left unchanged.' }

function Source-Identity {
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    if($LASTEXITCODE) { throw 'Cannot enumerate source identity.' }
    @($files | Where-Object { $_ -match '^(src/|include/|cuda/|tests/|cmake/|tools/|third_party/|installer/|CMakeLists.txt$|CMakePresets.json$|AGENTS.md$)' } | Sort-Object -Unique | ForEach-Object {
        $file=Join-Path $repo $_
        if(Test-Path -LiteralPath $file -PathType Leaf) { [pscustomobject]@{path=$_;sha256=(Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()} }
    })
}
function Binary-Identity {
    @(Get-ChildItem -LiteralPath $build -File | Where-Object Extension -in '.exe','.dll' | Sort-Object Name | ForEach-Object {
        [pscustomobject]@{path=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()}
    })
}
function Assert-Identity($Expected,$Actual) {
    $a=@($Expected | ForEach-Object { $_.path+' '+$_.sha256 });$b=@($Actual | ForEach-Object { $_.path+' '+$_.sha256 })
    if($a.Count -ne $b.Count -or (Compare-Object $a $b)) { throw 'Source or binaries changed since qualification began.' }
}
if($Mode -eq 'Launch') {
    if(-not $DesktopReserved) { throw 'Launching visible OkuRead requires current explicit desktop availability.' }
    if(-not $QualifiedEvidence) { throw 'Provide the complete current qualification evidence.' }
    $proof=Get-Content -LiteralPath (Join-Path $QualifiedEvidence 'manifest.json') -Raw | ConvertFrom-Json
    if($proof.schema -ne 1 -or $proof.exit_code -ne 0 -or -not $proof.private_qualified -or -not $proof.complete -or $proof.build_directory -ne $build) { throw 'Qualification is incomplete, failed, or belongs to another build.' }
    Assert-Identity $proof.sources (Source-Identity)
    Assert-Identity $proof.binaries (Binary-Identity)
    $start=New-Object Diagnostics.ProcessStartInfo
    $start.FileName=Join-Path $build 'oku_read.exe';$start.WorkingDirectory=$build;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $start.Arguments=@($(if($AllowScreenshots){'--allow-screenshots'}),$(if($Diagnostics){'--diagnostics'})) -join ' '
    $app=[Diagnostics.Process]::Start($start)
    Write-Host "OkuRead started (PID $($app.Id)). Ctrl+Alt+G turns the overlay on/off; Refresh takes a new snapshot. Close keeps the tray, Quit exits."
    $app.Dispose();exit 0
}
if($QualifiedEvidence -or $DesktopReserved -or $AllowScreenshots -or $Diagnostics) { throw 'Visible-launch options apply only to -Mode Launch.' }
if(-not $PythonExecutable){$PythonExecutable=(Get-Command python -ErrorAction Stop).Source}
$testPython=[IO.Path]::GetFullPath($PythonExecutable)
$cmakePython=$testPython.Replace('\','/')
if(-not (Test-Path -LiteralPath $testPython -PathType Leaf) -or $testPython -match '["%&|<>^\r\n]'){throw 'Provide a valid test Python executable.'}
& $testPython -c 'import sys; assert sys.version_info >= (3,11), "Python 3.11 or newer is required"; from PIL import Image, ImageDraw, ImageFont'
if($LASTEXITCODE){throw 'Test Python must be 3.11 or newer with Pillow available.'}
$run=Join-Path (Join-Path $storage 'evidence') ('native-app-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow;$code=1;$qualified=$false;$process=$null;$sources=Source-Identity;$binaries=@();$testCount=0
$fullFilter='^(core|model_residency(_process)?|installed_paths_(development|installed)|msi_offline_core|prototype_native_workflow|native_toolbar_policy|native_startup_policy|native_icon_resources|prototype_ocr_codegen|native_snapshot_wire|native_capture_exposure|native_process_transport|native_block_visual|native_warp_visual|native_drawing_plan|native_retained_overlay|native_reading_blocks|native_horizontal_reading|independence_guard|independence_negative_fixtures|test_catalog_negative_fixtures|prototype_recognition_words|prototype_file_image_decode|prototype_native_snapshot_decode|prototype_native_snapshot_decoder_self_test|native_snapshot_decoder_.*|verified_asset_files|prototype_gpu_algorithms|prototype_runtime_offscreen|prototype_binary_independence|native_runtime_.*)$'
$selection=if($TestFilter){$TestFilter}else{$fullFilter}
try {
    $vswhere='C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    $vs=& $vswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if(-not $vs) { throw 'Visual Studio 2022 C++ tools are required.' }
    $cmakeBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    $ninjaBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
    $cuda=Join-Path $storage 'sdks\cuda-12.9'
    $script=Join-Path $run 'build.cmd'
    @"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "PATH=$cmakeBin;$ninjaBin;$cuda\bin;%PATH%"
set "CUDA_PATH=$cuda"
cmake --preset msvc-prototype -S "$repo" -B "$build" -DOKUREAD_ENABLE_WINDOW_TESTS=ON "-DPython3_EXECUTABLE=$cmakePython" "-DCUDAToolkit_ROOT=$cuda" "-DCMAKE_CUDA_COMPILER=$cuda\bin\nvcc.exe"
if errorlevel 1 exit /b 1
cmake --build "$build" --target oku_read_recognition_word_tests oku_read oku_read_document oku_read_worker oku_read_snapshot_check oku_read_snapshot_decoder oku_read_native_snapshot_decoder_tests oku_read_verified_file_tests oku_read_verified_cache_tests oku_read_verified_source_hash_tests oku_read_verified_spatial_source_tests oku_read_verified_regional_proof_tests oku_read_accessibility_probe oku_read_owned_copy_slot_tests oku_read_image_diagnostic oku_read_source_ink_recovery_tests oku_read_peripheral_ink_tests oku_read_detached_mark_tests oku_read_fitted_edge_refinement_tests oku_read_upright_refit_tests oku_read_line_appearance_tests oku_read_gpu_tests oku_read_desktop_host oku_read_tests oku_read_bench oku_read_model_residency_tests oku_read_model_residency_process_tests oku_read_installed_paths_development_tests oku_read_installed_paths_installed_tests oku_read_setup_core_tests oku_read_native_workflow_tests oku_read_native_toolbar_tests oku_read_startup_tests oku_read_native_app_probe oku_read_native_snapshot_wire_tests oku_read_native_capture_exposure_tests oku_read_native_process_tests oku_read_native_reading_blocks_tests oku_read_native_horizontal_reading_tests oku_read_native_block_visual_tests oku_read_native_warp_visual_tests oku_read_native_drawing_plan_tests oku_read_native_retained_overlay_tests oku_read_native_raster_pool_normal_tests oku_read_native_raster_pool_asan_tests oku_read_native_publication_overlap_tests oku_read_graph_replay_tests oku_read_deferred_engine_tests oku_read_optional_accelerator_tests
if errorlevel 1 exit /b 1
cmake --build "$build" --target oku_read_native_virtual_desktop_tests
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $script -Encoding ascii
    & $script *> (Join-Path $run 'build.log')
    if($LASTEXITCODE) { throw 'Native application build failed; see retained build.log.' }
    $binaries=Binary-Identity
    Assert-Identity $sources (Source-Identity)
    $catalogText=& (Join-Path $cmakeBin 'ctest.exe') --test-dir $build --show-only=json-v1
    if($LASTEXITCODE) { throw 'Cannot read test catalogue.' }
    $nativeCatalog=$catalogText | ConvertFrom-Json
    . (Join-Path $repo 'tools\test_catalog.ps1')
    Assert-WindowFreeCatalog -Value $nativeCatalog -AllowWindowTests | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'catalog-audit.json')
    $selected=@($nativeCatalog.tests | Where-Object { $_.name -match $selection })
    if(-not $selected.Count -or @($selected | Where-Object { ($_.properties | Where-Object name -eq 'DISABLED').value }).Count) { throw 'The selection is empty or contains disabled tests.' }
    if(@($selected | Where-Object { $_.name -notmatch $fullFilter }).Count) { throw 'The selection includes an unaudited or owner-desktop fixture.' }
    $testCount=$selected.Count
    $selected.name | Set-Content -LiteralPath (Join-Path $run 'selected-tests.txt')
    # Negative control: private mode must refuse before creating any caller-desktop HWND.
    $guard=New-Object Diagnostics.ProcessStartInfo
    $guard.FileName=Join-Path $build 'oku_read.exe';$guard.Arguments='--private-app';$guard.UseShellExecute=$false;$guard.CreateNoWindow=$true
    $refusal=[Diagnostics.Process]::Start($guard)
    try { if(-not $refusal.WaitForExit(3000)) { $refusal.Kill();$refusal.WaitForExit();throw 'Private-mode refusal exceeded its bound.' };if($refusal.ExitCode -ne 77) { throw 'Private mode accepted the caller desktop.' } } finally { $refusal.Dispose() }
    $start=New-Object Diagnostics.ProcessStartInfo
    # Whole-selection hang guard; measured/projected runtime is recorded in
    # docs/reviews/2026-11-12-release-phase4.md. Per-case CTest bounds are unchanged.
    $wholeRunTimeoutMs=3600000
    $start.FileName=Join-Path $build 'oku_read_desktop_host.exe';$start.Arguments=('"{0}" {1} methods "{2}"' -f $run,$wholeRunTimeoutMs,$selection)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $toolsVersion=(Get-Content -LiteralPath (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -Raw).Trim()
    $compilerBin=Join-Path $vs ('VC\Tools\MSVC\'+$toolsVersion+'\bin\Hostx64\x64')
    if(-not (Test-Path -LiteralPath (Join-Path $compilerBin 'dumpbin.exe'))) { throw 'The binary-import auditor is unavailable.' }
    $start.EnvironmentVariables['PATH']=$compilerBin+';'+$cmakeBin+';'+(Join-Path $cuda 'bin')+';'+$env:PATH
    $process=[Diagnostics.Process]::Start($start);$output=$process.StandardOutput.ReadToEndAsync();$errors=$process.StandardError.ReadToEndAsync()
    if(-not $process.WaitForExit($wholeRunTimeoutMs+15000)) { $process.Kill();$process.WaitForExit();throw 'Private host exceeded its independent bound.' }
    if(-not $output.Wait(3000) -or -not $errors.Wait(3000)) { throw 'Test output outlived the host.' }
    $output.Result | Set-Content -LiteralPath (Join-Path $run 'private.log') -Encoding utf8
    $errors.Result | Set-Content -LiteralPath (Join-Path $run 'errors.log') -Encoding utf8
    if(Test-Path -LiteralPath (Join-Path $build 'Testing\Temporary\LastTest.log')){Copy-Item -LiteralPath (Join-Path $build 'Testing\Temporary\LastTest.log') -Destination (Join-Path $run 'test-details.log')}
    $output.Result.TrimEnd() | Write-Host
    $events=@(Get-Content -LiteralPath (Join-Path $run 'host.jsonl') | ForEach-Object { $_ | ConvertFrom-Json })
    $created=$events | Where-Object event -eq 'desktop_created' | Select-Object -First 1
    $ended=$events | Where-Object event -eq 'host_result' | Select-Object -Last 1
    $qualified=$process.ExitCode -eq 0 -and $created.isolated -and -not $created.private_receives_input -and $ended.passed -and -not $ended.host_desktop_leaks -and -not $ended.residual_processes -and -not $ended.private_windows_after_exit -and $ended.desktop_destroyed
    if(-not $qualified) { throw 'Native qualification or private-desktop cleanup failed.' }
    Assert-Identity $sources (Source-Identity);Assert-Identity $binaries (Binary-Identity)
    $code=0
} finally {
    if($process) { if(-not $process.HasExited) { $process.Kill();$process.WaitForExit() };$process.Dispose() }
    [ordered]@{schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code;private_qualified=[bool]($qualified -and $code -eq 0);complete=[bool](-not $TestFilter -and $qualified -and $code -eq 0);build_directory=$build;test_filter=$selection;test_count=$testCount;sources=$sources;binaries=$binaries;generated_only=$true;capture_used=$false;input_desktop_switch_requested=$false;windows_settings_changed=$false;physical_input_sent=$false;images_saved=$false;recognized_text_saved=$false;product_logs_enabled=$false;actual_speech_accepted=$false;visible_scanout_accepted=$false;os=[Environment]::OSVersion.VersionString;gpu=@(& nvidia-smi --query-gpu=name,driver_version --format=csv,noheader)} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Native app evidence: $run"
}

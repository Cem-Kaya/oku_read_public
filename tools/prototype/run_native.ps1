param(
    [ValidateSet('Qualify','Launch','Isolated')][string]$Mode='Qualify',
    [ValidateSet('msvc-prototype','msvc-prototype-dev')][string]$Preset='msvc-prototype-dev',
    [string]$BuildDirectory='',
    [string]$WorkDirectory=$env:OKUREAD_WORK_DIR,
    [string]$CudaToolkit=$env:CUDA_PATH,
    [string]$TestFilter,
    [string]$PythonExecutable,
    [string]$QualifiedEvidence,
    [ValidateRange(1,8)][int]$Desktops=4,
    [switch]$DesktopReserved,
    [switch]$AllowScreenshots,
    [switch]$Diagnostics
)
$ErrorActionPreference='Stop'
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$storage=if($WorkDirectory){[IO.Path]::GetFullPath($WorkDirectory)}else{Join-Path $repo '.work'}
$isolated=$Mode -eq 'Isolated'
$allCreatedIsolated=$false
$ended=$null
if($isolated -and -not $PSBoundParameters.ContainsKey('Desktops')){$Desktops=1}
if(-not $BuildDirectory){$BuildDirectory=Join-Path $storage $(if($isolated){'build\msvc-isolated-ui'}else{'build\msvc-native-app'})}
$build=[IO.Path]::GetFullPath($BuildDirectory).TrimEnd('\')
if(-not $build.StartsWith((Join-Path $storage 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw "Use a private OkuRead build directory under $storage\build\." }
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
    if($proof.schema -ne 1 -or $proof.exit_code -ne 0 -or -not $proof.private_qualified -or -not $proof.complete -or $proof.failed -ne 0 -or $proof.skipped -ne 0 -or $proof.build_directory -ne $build) { throw 'Qualification is incomplete, failed, skipped tests, or belongs to another build.' }
    Assert-Identity $proof.sources (Source-Identity)
    Assert-Identity $proof.binaries (Binary-Identity)
    $start=New-Object Diagnostics.ProcessStartInfo
    $start.FileName=Join-Path $build 'oku_read.exe';$start.WorkingDirectory=$build;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $start.Arguments=@($(if($AllowScreenshots){'--allow-screenshots'}),$(if($Diagnostics){'--diagnostics'})) -join ' '
    $app=[Diagnostics.Process]::Start($start)
    Write-Host "OkuRead started (PID $($app.Id)). Settings > Keyboard shortcuts shows your keys. Ctrl+Alt+G is the default overlay toggle. Refresh takes a new snapshot. Close keeps the tray, Quit exits."
    $app.Dispose();exit 0
}
if($QualifiedEvidence -or $DesktopReserved -or $AllowScreenshots -or $Diagnostics) { throw 'Visible-launch options apply only to -Mode Launch.' }
if(-not $PythonExecutable){$PythonExecutable=(Get-Command python -ErrorAction Stop).Source}
$testPython=[IO.Path]::GetFullPath($PythonExecutable)
$cmakePython=$testPython.Replace('\','/')
if(-not (Test-Path -LiteralPath $testPython -PathType Leaf) -or $testPython -match '["%&|<>^\r\n]'){throw 'Provide a valid test Python executable.'}
$prerequisites='import sys; sys.exit(sys.version_info < (3,11) or not __debug__)'
if(-not $isolated){$prerequisites='from PIL import Image, ImageDraw, ImageFont; '+$prerequisites}
& $testPython -B -c $prerequisites
if($LASTEXITCODE){throw 'Use Python 3.11 or newer with assertions enabled. Full qualification also needs Pillow.'}
$run=Join-Path (Join-Path $storage 'evidence') ('native-app-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow;$code=1;$qualified=$false;$process=$null;$sources=Source-Identity;$binaries=@();$testCount=0;$passedCount=0;$failedCount=0;$skippedCount=0;$executedTests=@();$qtOracleIncluded=$false
$fullFilter='^(core|model_residency_process|prototype_native_workflow|worker_metrics_adapter|native_snapshot_wire|native_capture_exposure|native_report_issue|native_report_image|native_process_transport|native_drawing_plan|native_reading_blocks|native_control_placement|independence_guard|independence_negative_fixtures|prototype_ocr_codegen|shipping_cuda_targets|prototype_recognition_words|prototype_file_image_decode|prototype_native_snapshot_decode|prototype_native_snapshot_decoder_self_test|native_snapshot_decoder_.*|verified_asset_files|setup_models|ocr_policy|test_catalog_consistency|prototype_gpu_algorithms|prototype_runtime_offscreen|prototype_binary_independence|native_runtime_.*)$'
$selection=if($TestFilter){$TestFilter}else{$fullFilter}
$windowTests=if($isolated){'OFF'}else{'ON'}
$isolatedTests=if($isolated){'ON'}else{'OFF'}
$buildTarget=if($isolated){' --target oku_read_isolated_ui'}else{''}
try {
    $vswhere='C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
    $vs=& $vswhere -version '[17.0,)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -latest -property installationPath | Select-Object -First 1
    if(-not $vs) { throw 'Visual Studio 2022/2026 (17.0+) C++ tools are required.' }
    $cmakeBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin'
    $ninjaBin=Join-Path $vs 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja'
    $cuda=$CudaToolkit
    if(-not $cuda){
        $latestCuda=Get-ChildItem 'C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA' -Directory -ErrorAction SilentlyContinue | Sort-Object Name -Descending | Select-Object -First 1
        if($latestCuda){$cuda=$latestCuda.FullName}
    }
    if(-not $cuda -or -not (Test-Path -LiteralPath (Join-Path $cuda 'bin\nvcc.exe'))){throw "CUDA toolkit not found (set CUDA_PATH or pass -CudaToolkit): $cuda"}
    $cudaBinPath=if(Test-Path -LiteralPath (Join-Path $cuda 'bin\x64')){"$cuda\bin\x64;$cuda\bin"}else{"$cuda\bin"}
    $workCmake=$storage.Replace('\','/')
    $script=Join-Path $run 'build.cmd'
    @"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
set "PATH=$cmakeBin;$ninjaBin;$cudaBinPath;%PATH%"
set "CUDA_PATH=$cuda"
cmake --preset $Preset -S "$repo" -B "$build" "-DOKUREAD_WORK_DIR=$workCmake" -DOKUREAD_ENABLE_WINDOW_TESTS=$windowTests -DOKUREAD_ENABLE_ISOLATED_UI_TESTS=$isolatedTests "-DPython3_EXECUTABLE=$cmakePython" "-DCUDAToolkit_ROOT=$cuda" "-DCMAKE_CUDA_COMPILER=$cuda\bin\nvcc.exe"
if errorlevel 1 exit /b 1
cmake --build "$build"$buildTarget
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
    $audit=Assert-WindowFreeCatalog -Value $nativeCatalog -AllowWindowTests:(-not $isolated) -AllowIsolatedUiTests:$isolated
    $audit | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'catalog-audit.json')
    if($isolated){
        # A caller's filter can narrow the audited set only. Give the host an
        # anchored list of exact test names, never the caller's expression.
        $selected=@($nativeCatalog.tests | Where-Object {
            $_.name -cin $audit.isolated_ui_tests -and (!$TestFilter -or $_.name -match $TestFilter)
        })
        $fixture=Join-Path $repo 'tools\prototype\native_runtime_test.py'
        foreach($test in $selected){
            $cmd=$test.command
            $groups=@(($test.properties | Where-Object name -eq 'RESOURCE_GROUPS').value)
            $unexpected=@($test.properties | Where-Object name -NotIn 'LABELS','RESOURCE_GROUPS','SKIP_RETURN_CODE','TIMEOUT','WORKING_DIRECTORY')
            if($test.name -cnotmatch '^native_runtime_[a-z0-9_]+$' -or $cmd.Count -ne 7 -or
               $unexpected.Count -or $groups.Count -ne 1 -or $groups[0].requirements.Count -ne 1 -or
               $groups[0].requirements[0].'.type' -cne 'desktops' -or $groups[0].requirements[0].slots -ne 1 -or
               [IO.Path]::GetFullPath($cmd[0]) -ne $testPython -or $cmd[1] -cne '-B' -or
               [IO.Path]::GetFullPath($cmd[2]) -ne $fixture -or $cmd[3] -cne '--directory' -or
               [IO.Path]::GetFullPath($cmd[4]) -ne $build -or $cmd[5] -cne '--case' -or
               'native_runtime_'+$cmd[6] -cne $test.name){throw 'Unexpected isolated UI test command.'}
        }
        $selection='^('+($selected.name -join '|')+')$'
    }else{
        $selected=@($nativeCatalog.tests | Where-Object { $_.name -match $selection })
    }
    if(-not $selected.Count -or @($selected | Where-Object { ($_.properties | Where-Object name -eq 'DISABLED').value }).Count) { throw 'The selection is empty or contains disabled tests.' }
    if(@($selected | Where-Object { $_.name -notmatch $fullFilter }).Count) { throw 'The selection includes an unaudited or owner-desktop fixture.' }
    $testCount=$selected.Count
    $selected.name | Set-Content -LiteralPath (Join-Path $run 'selected-tests.txt')
    if(-not $isolated){
        # Negative control for qualification only. Isolated runs start the app exclusively inside the job.
        $guard=New-Object Diagnostics.ProcessStartInfo
        $guard.FileName=Join-Path $build 'oku_read.exe';$guard.Arguments='--private-app';$guard.UseShellExecute=$false;$guard.CreateNoWindow=$true
        $refusal=[Diagnostics.Process]::Start($guard)
        try { if(-not $refusal.WaitForExit(3000)) { $refusal.Kill();$refusal.WaitForExit();throw 'Private-mode refusal exceeded its bound.' };if($refusal.ExitCode -ne 77) { throw 'Private mode accepted the caller desktop.' } } finally { $refusal.Dispose() }
    }
    $start=New-Object Diagnostics.ProcessStartInfo
    # Whole-selection hang guard; measured/projected runtime is recorded in
    # docs/reviews/2026-11-12-release-phase4.md. Per-case CTest bounds are unchanged.
    $wholeRunTimeoutMs=3600000
    $start.FileName=Join-Path $build 'oku_read_desktop_host.exe';$start.Arguments=('"{0}" {1} methods "{2}" {3}' -f $run,$wholeRunTimeoutMs,$selection,$Desktops)
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $toolsVersion=(Get-Content -LiteralPath (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt') -Raw).Trim()
    $compilerBin=Join-Path $vs ('VC\Tools\MSVC\'+$toolsVersion+'\bin\Hostx64\x64')
    if(-not (Test-Path -LiteralPath (Join-Path $compilerBin 'dumpbin.exe'))) { throw 'The binary-import auditor is unavailable.' }
    $start.EnvironmentVariables['PATH']=$compilerBin+';'+$cmakeBin+';'+$cudaBinPath+';'+$env:PATH
    $start.EnvironmentVariables['OKUREAD_WORK_DIR']=$storage
    if($isolated){
        foreach($name in @($start.EnvironmentVariables.Keys)){
            if($name -like 'OKUREAD_TEST_*' -or $name -in 'OKUREAD_UI_IMAGES','OKUREAD_DESKTOP_RELAUNCHED','OKUREAD_OWNER_LATENCY_RUN'){
                $start.EnvironmentVariables.Remove($name)
            }
        }
        # For generated UI checks only, the fixture's own known text can
        # check native output on a machine without the optional Qt oracle.
        if($nativeCatalog.tests.name -notcontains 'native_snapshot_decoder_differential'){
            $start.EnvironmentVariables['OKUREAD_ISOLATED_NATIVE_ORACLE']='1'
        }else{$start.EnvironmentVariables.Remove('OKUREAD_ISOLATED_NATIVE_ORACLE')}
    }else{$start.EnvironmentVariables.Remove('OKUREAD_ISOLATED_NATIVE_ORACLE')}
    $trtRoot=if($env:TENSORRT_ROOT){$env:TENSORRT_ROOT}else{[Environment]::GetEnvironmentVariable('TENSORRT_ROOT','User')}
    if(-not $trtRoot){$trtRoot=[Environment]::GetEnvironmentVariable('TENSORRT_ROOT','Machine')}
    if($trtRoot){$start.EnvironmentVariables['TENSORRT_ROOT']=$trtRoot}
    $process=[Diagnostics.Process]::Start($start);$output=$process.StandardOutput.ReadToEndAsync();$errors=$process.StandardError.ReadToEndAsync()
    if(-not $process.WaitForExit($wholeRunTimeoutMs+15000)) { $process.Kill();$process.WaitForExit();throw 'Private host exceeded its independent bound.' }
    if(-not $output.Wait(3000) -or -not $errors.Wait(3000)) { throw 'Test output outlived the host.' }
    $output.Result | Set-Content -LiteralPath (Join-Path $run 'private.log') -Encoding utf8
    $errors.Result | Set-Content -LiteralPath (Join-Path $run 'errors.log') -Encoding utf8
    if(Test-Path -LiteralPath (Join-Path $build 'Testing\Temporary\LastTest.log')){Copy-Item -LiteralPath (Join-Path $build 'Testing\Temporary\LastTest.log') -Destination (Join-Path $run 'test-details.log')}
    $output.Result.TrimEnd() | Write-Host
    $events=@(Get-Content -LiteralPath (Join-Path $run 'host.jsonl') | ForEach-Object { $_ | ConvertFrom-Json })
    $created=@($events | Where-Object event -eq 'desktop_created')
    $allCreatedIsolated=($created.Count -eq $Desktops) -and (@($created | Where-Object {
        $_.isolated -ne $true -or $_.private_receives_input -ne $false -or $_.switch_access_requested -ne $false
    }).Count -eq 0)
    $ended=$events | Where-Object event -eq 'host_result' | Select-Object -Last 1
    $junitPath=Join-Path $run 'ctest-results.xml'
    if(-not (Test-Path -LiteralPath $junitPath -PathType Leaf)) { throw 'Structured CTest JUnit report is missing.' }
    [xml]$junit=Get-Content -LiteralPath $junitPath -Raw
    $suite=$junit.testsuite
    if(-not $suite) { throw 'Structured CTest JUnit report has no testsuite node.' }
    $cases=@($suite.testcase | Where-Object { $_ -ne $null })
    $executedTests=@($cases | ForEach-Object { $_.name } | Sort-Object)
    $skippedCount=@($cases | Where-Object { $_.status -eq 'notrun' -or $_.skipped -ne $null }).Count
    $failedCount=@($cases | Where-Object { $_.status -eq 'fail' -or $_.failure -ne $null -or $_.error -ne $null }).Count
    $passedCount=$cases.Count - $failedCount - $skippedCount
    $expectedNames=@($selected.name | Sort-Object)
    $inventoryMatches=($executedTests.Count -eq $expectedNames.Count) -and (@(Compare-Object $expectedNames $executedTests).Count -eq 0)
    $qtOracleIncluded=$executedTests -contains 'native_snapshot_decoder_differential'
    $releaseOracleOk=$isolated -or (-not ($Preset -eq 'msvc-prototype' -and -not $TestFilter)) -or $qtOracleIncluded
    $clean=$ended.passed -and $ended.host_desktop_leaks -eq 0 -and $ended.residual_processes -eq 0 -and
        $ended.private_windows_after_exit -eq 0 -and $ended.desktop_closed -and $ended.desktop_destroyed
    $qualified=$process.ExitCode -eq 0 -and $allCreatedIsolated -and $clean -and $failedCount -eq 0 -and $skippedCount -eq 0 -and $inventoryMatches -and $releaseOracleOk
    if(-not $qualified) { throw "Native qualification failed: exit=$($process.ExitCode) passed=$passedCount failed=$failedCount skipped=$skippedCount inventory_match=$inventoryMatches qt_oracle=$qtOracleIncluded" }
    Assert-Identity $sources (Source-Identity);Assert-Identity $binaries (Binary-Identity)
    $code=0
} finally {
    if($process) { if(-not $process.HasExited) { $process.Kill();$process.WaitForExit() };$process.Dispose() }
    $complete=[bool](-not $isolated -and -not $TestFilter -and $qualified -and $code -eq 0 -and $failedCount -eq 0 -and $skippedCount -eq 0)
    [ordered]@{
        schema=1;mode=$Mode;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o')
        exit_code=$code;private_qualified=[bool]($qualified -and $code -eq 0);complete=$complete
        build_directory=$build;preset=$Preset;test_filter=$selection;test_count=$testCount
        passed=$passedCount;failed=$failedCount;skipped=$skippedCount;qt_oracle_included=$qtOracleIncluded
        executed_tests=$executedTests;sources=$sources;binaries=$binaries
        isolation_verified=[bool]($allCreatedIsolated -and $clean);host_result=$ended
        generated_only=$true;capture_used=$false;input_desktop_switch_requested=$false
        windows_settings_changed=$false;physical_input_sent=$false;images_saved=$false
        recognized_text_saved=$false;product_logs_enabled=$false
        actual_speech_accepted=$false;visible_scanout_accepted=$false
        os=[Environment]::OSVersion.VersionString
        gpu=@(& nvidia-smi --query-gpu=name,driver_version --format=csv,noheader)
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Native app evidence: $run"
}

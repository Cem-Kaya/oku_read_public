param(
    [switch]$DesktopReserved,
    [string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-prototype-background-tools',
    [Parameter(Mandatory=$true)][string]$HeadlessEvidence
)
$ErrorActionPreference='Stop'
if(-not $DesktopReserved) { throw 'AGENTS.md requires current explicit desktop availability before opening the actual application.' }
$root='Z:\Projects\OkuRead\local-work-data'
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'Use an OkuRead private build directory.' }
. (Join-Path $PSScriptRoot 'qualification.ps1')
$qualification=Get-Content -LiteralPath (Join-Path $HeadlessEvidence 'manifest.json') -Raw | ConvertFrom-Json
Assert-NativeMethodEvidence -Qualification $qualification -BuildDirectory $build
foreach($file in $qualification.binaries) {
    if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified binary changed. Repeat isolated native qualification before a manual launch.' }
}
$binary=Join-Path $build 'oku_read.exe';$observerBinary=Join-Path $build 'oku_read_lifecycle.exe'
foreach($file in @($binary,$observerBinary)) { if(-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw 'The qualified application and lifecycle observer must be present.' } }
if(Get-Process -Name 'oku_read','oku_read_gui_probe','oku_read_review_tests','oku_read_source_test' -ErrorAction SilentlyContinue) { throw 'An OkuRead application or test is already running. It was not replaced.' }
$run=Join-Path (Join-Path $root 'evidence') ('manual-app-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$app=$null;$observer=$null;$started=[DateTime]::UtcNow;$idle=$false;$success=$false;$controlsObserved=$false
try {
    $start=New-Object Diagnostics.ProcessStartInfo
    $start.FileName=$binary;$start.Arguments='--allow-screenshots --diagnostics';$start.WorkingDirectory=$run;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $app=[Diagnostics.Process]::Start($start)
    $watch=New-Object Diagnostics.ProcessStartInfo
    $watch.FileName=$observerBinary;$watch.Arguments=('{0} 120000 "{1}"' -f $app.Id,(Join-Path $run 'own-window-lifecycle.jsonl'))
    $watch.WorkingDirectory=$run;$watch.UseShellExecute=$false;$watch.CreateNoWindow=$true
    $observer=[Diagnostics.Process]::Start($watch)
    $idle=$app.WaitForInputIdle(5000);$app.Refresh()
    if($app.HasExited -or -not $idle -or -not $app.MainWindowHandle -or -not $app.Responding) { throw 'The actual application did not reach responsive startup. Its new process was stopped and numeric evidence retained.' }
    # A responsive error dialog is not the application's controls. Require
    # the observer's own tagged controls HWND before reporting a manual launch.
    for($attempt=0;$attempt -lt 20 -and -not $controlsObserved;$attempt++) {
        $records=@();$log=Join-Path $run 'own-window-lifecycle.jsonl'
        if(Test-Path -LiteralPath $log) {
            foreach($line in Get-Content -LiteralPath $log) { try { $records+=($line | ConvertFrom-Json -ErrorAction Stop) }catch { } }
        }
        $controlsObserved=Test-ManualStartupEvidence -Records $records -WindowHandle $app.MainWindowHandle.ToInt64()
        if(-not $controlsObserved) { [Threading.Thread]::Sleep(50) }
    }
    if(-not $controlsObserved) { throw 'Responsive OkuRead controls were not independently observed. The new process was stopped; numeric evidence is retained.' }
    $success=$true
    Write-Host 'The actual application is open. Capture waits for Refresh. Screenshots are enabled. There is no automatic Close; Quit OkuRead exits the tray application.'
} finally {
    if(-not $success -and $null -ne $app -and -not $app.HasExited) { $app.Kill();$app.WaitForExit() }
    [ordered]@{schema=1;started_utc=$started.ToString('o');launched=$success;build_directory=$build;headless_evidence=$HeadlessEvidence;binaries=$qualification.binaries;app_pid=if($app){$app.Id}else{$null};observer_pid=if($observer){$observer.Id}else{$null};startup_message_loop_idle=$idle;tagged_controls_observed=$controlsObserved;normal_executable=$true;capture_automatically_requested=$false;automatic_app_timeout=$false;observer_duration_ms=120000;observer_row_limit=8192;desktop_reserved=$true;screenshots_enabled=$true;diagnostics_visibly_indicated=$true;images_saved=$false;recognized_text_saved=$false;input_sent=$false;windows_settings_changed=$false;actual_speech_accepted=$false} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    if($app){$app.Dispose()};if($observer){$observer.Dispose()}
    Write-Host "Retained manual-launch numeric evidence: $run"
}

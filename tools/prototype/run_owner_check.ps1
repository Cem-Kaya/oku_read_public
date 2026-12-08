param([switch]$DesktopReserved,[string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-prototype-reviewed',[string]$HeadlessEvidence)
$ErrorActionPreference='Stop'
if(-not $DesktopReserved) { throw 'AGENTS.md requires current explicit desktop availability before this visible normal-application reading check.' }
$root='Z:\Projects\OkuRead\local-work-data'
$repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'Use a tested build under the private OkuRead build root.' }
$binary=Join-Path $build 'oku_read.exe';$observerBinary=Join-Path $build 'oku_read_lifecycle.exe'
foreach($file in @($binary,$observerBinary)) { if(-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw 'Build and pass the headless candidate first.' } }
if(-not $HeadlessEvidence) { throw 'Provide the passing complete headless/offscreen evidence for this exact build.' }
$qualification=Get-Content -LiteralPath (Join-Path $HeadlessEvidence 'manifest.json') -Raw | ConvertFrom-Json
. (Join-Path $PSScriptRoot 'qualification.ps1')
Assert-NativeMethodEvidence -Qualification $qualification -BuildDirectory $build
foreach($file in $qualification.binaries) { if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified binary changed; repeat headless validation before a visible run.' } }
if(Get-Process -Name 'oku_read','oku_read_gui_probe','oku_read_source_test' -ErrorAction SilentlyContinue) { throw 'An OkuRead instance or prepared test is already running. This check did not replace it.' }
$run=Join-Path (Join-Path $root 'evidence') ('owner-reading-check-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow;$app=$null;$observer=$null;$code=1;$observerCode=1
try {
    $start=New-Object System.Diagnostics.ProcessStartInfo
    $start.FileName=$binary;$start.Arguments='--desktop-reserved --reading-check --allow-screenshots';$start.WorkingDirectory=$run;$start.UseShellExecute=$false;$start.CreateNoWindow=$true
    $app=[Diagnostics.Process]::Start($start)
    $watch=New-Object System.Diagnostics.ProcessStartInfo
    $watch.FileName=$observerBinary;$watch.Arguments=('{0} 100000' -f $app.Id);$watch.WorkingDirectory=$run;$watch.UseShellExecute=$false;$watch.CreateNoWindow=$true;$watch.RedirectStandardOutput=$true;$watch.RedirectStandardError=$true
    $observer=[Diagnostics.Process]::Start($watch);$output=$observer.StandardOutput.ReadToEndAsync();$errors=$observer.StandardError.ReadToEndAsync()
    if(-not $app.WaitForExit(95000)) { $app.Kill();$app.WaitForExit();$code=124 }else { $code=$app.ExitCode }
    if(-not $observer.WaitForExit(2000)) { $observer.Kill();$observer.WaitForExit() };$observerCode=$observer.ExitCode
    $output.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $run 'own-window-lifecycle.jsonl') -Encoding utf8
    $errors.GetAwaiter().GetResult() | Set-Content -LiteralPath (Join-Path $run 'observer-errors.log') -Encoding utf8
} finally {
    foreach($process in @($observer,$app)) { if($null -ne $process) { if(-not $process.HasExited) { $process.Kill();$process.WaitForExit() };$process.Dispose() } }
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    $source=@($files | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object { @{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $repo $_) -Algorithm SHA256).Hash.ToLowerInvariant()} })
    $binaries=@(Get-ChildItem -LiteralPath $build -File | Where-Object Extension -in '.exe','.dll' | ForEach-Object { @{path=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} })
    [ordered]@{schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code;observer_exit_code=$observerCode;source=$source;binaries=$binaries;source_commit=(& git -C $repo rev-parse HEAD);build_directory=$build;headless_evidence=$HeadlessEvidence;os=[Environment]::OSVersion.VersionString;gpu=@(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null);desktop_reserved=$true;normal_executable=$true;reading_hold_ms=60000;startup_cleanup_watchdog_ms=95000;owner_may_close_earlier=$true;whole_screen_capture=$true;screenshots_enabled=$true;images_saved=$false;recognized_text_saved=$false;input_sent=$false;settings_changed=$false;actual_speech_accepted=$false} | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained normal-app check evidence: $run"
}
if($code -ne 0 -or $observerCode -ne 0) { throw "The normal-app check failed ($code, observer $observerCode). Its failure evidence is retained." }
Write-Host 'The bounded normal-app run ended. Actual reading and keyboard behavior require owner feedback.'

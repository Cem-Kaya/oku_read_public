param(
    [switch]$DesktopReserved,
    [switch]$PrivateDesktopOnly,
    [string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-prototype-background-tools',
    [ValidateSet('smoke','matrix','matrix-at','watchdog','polish','options')][string]$Scenario='smoke',
    [ValidateRange(1000,240000)][int]$TimeoutMs=120000
)
$ErrorActionPreference='Stop'
if(-not $DesktopReserved -and -not $PrivateDesktopOnly) {
    Write-Host 'Skip: select -PrivateDesktopOnly for generated tests on the verified non-input desktop. Owner-visible tests still require current desktop availability.'
    exit 77
}
function File-Sha256([string]$Path) {
    $stream=[IO.File]::OpenRead($Path);$hash=[Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($hash.ComputeHash($stream)).Replace('-','').ToLowerInvariant() }
    finally { $hash.Dispose();$stream.Dispose() }
}
$root='Z:\Projects\OkuRead\local-work-data'
$repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'Use an OkuRead private build directory.' }
$hostBinary=Join-Path $build 'oku_read_desktop_host.exe'
$appBinary=Join-Path $build 'oku_read.exe'
foreach($file in @($hostBinary,$appBinary,(Join-Path $build 'oku_read_desktop_driver.exe'))) { if(-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw 'Build the background test tools first.' } }
$run=Join-Path (Join-Path $root 'evidence') ('isolated-gui-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$process=$null;$code=1;$started=[DateTime]::UtcNow
try {
    # This argument must refuse before QApplication or any HWND is created on
    # the caller's desktop. The private host is the only valid positive path.
    $negative=New-Object Diagnostics.ProcessStartInfo
    $negative.FileName=$appBinary;$negative.Arguments='--isolated-desktop-test';$negative.UseShellExecute=$false;$negative.CreateNoWindow=$true
    $refusal=[Diagnostics.Process]::Start($negative)
    try {
        if(-not $refusal.WaitForExit(3000)) { $refusal.Kill();$refusal.WaitForExit();throw 'Default-desktop refusal did not complete.' }
        if($refusal.ExitCode -ne 77) { throw 'The application did not refuse isolated test mode on the caller desktop.' }
    } finally { $refusal.Dispose() }
    $start=New-Object Diagnostics.ProcessStartInfo
    $start.FileName=$hostBinary;$start.Arguments=('"{0}" {1} {2}' -f $run,$TimeoutMs,$Scenario);$start.WorkingDirectory=$run
    $start.UseShellExecute=$false;$start.CreateNoWindow=$true;$start.RedirectStandardOutput=$true;$start.RedirectStandardError=$true
    $process=[Diagnostics.Process]::Start($start);$output=$process.StandardOutput.ReadToEndAsync();$errors=$process.StandardError.ReadToEndAsync()
    if(-not $process.WaitForExit($TimeoutMs+15000)) { $process.Kill();$process.WaitForExit();$code=124 }else { $code=$process.ExitCode }
    if(-not $output.Wait(3000) -or -not $errors.Wait(3000)) { throw 'Test-owned output handles outlived the independent host deadline.' }
    $output.Result | Set-Content -LiteralPath (Join-Path $run 'output.log') -Encoding utf8
    $errors.Result | Set-Content -LiteralPath (Join-Path $run 'errors.log') -Encoding utf8
    if($Scenario -eq 'watchdog') {
        $hostEvents=@(Get-Content -LiteralPath (Join-Path $run 'host.jsonl') | ForEach-Object { $_ | ConvertFrom-Json })
        $last=$hostEvents | Where-Object event -eq 'host_result' | Select-Object -Last 1
        $stalled=Select-String -LiteralPath (Join-Path $run 'driver.jsonl') -SimpleMatch 'intentional_driver_stall' -Quiet
        if($code -eq 1 -and $stalled -and $last.timed_out -and $last.driver_exit -eq 124 -and $last.host_desktop_leaks -eq 0 -and $last.residual_processes -eq 0 -and $last.private_windows_after_exit -eq 0 -and $last.desktop_destroyed) {
            $code=0
            '{"event":"watchdog_negative_control","passed":true}' | Set-Content -LiteralPath (Join-Path $run 'negative-control.json') -Encoding utf8
        }
    }
    $output.Result.TrimEnd() | Write-Host
    if($errors.Result) { $errors.Result.TrimEnd() | Write-Host }
} finally {
    if($null -ne $process) { if(-not $process.HasExited) { $process.Kill();$process.WaitForExit() };$process.Dispose() }
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    $source=@($files | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object { @{path=$_;sha256=(File-Sha256 (Join-Path $repo $_))} })
    $binaries=@(Get-ChildItem -LiteralPath $build -File | Where-Object Extension -in '.exe','.dll' | ForEach-Object { @{name=$_.Name;sha256=(File-Sha256 $_.FullName)} })
    [ordered]@{schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code;scenario=$Scenario;timeout_ms=$TimeoutMs;build_directory=$build;source=$source;binaries=$binaries;os=[Environment]::OSVersion.VersionString;gpu=@(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null);generated_data_only=$true;private_desktop_only=$true;private_desktop_explicit=[bool]$PrivateDesktopOnly;input_desktop_switch_requested=$false;physical_input_sent=$false;own_window_messages_sent=$true;settings_changed=$false;captured_images_saved=$false;recognized_text_saved=$false;actual_speech_accepted=$false} | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained isolated GUI evidence: $run"
}
if($code -ne 0) { throw "Background GUI validation failed ($code); evidence is retained." }

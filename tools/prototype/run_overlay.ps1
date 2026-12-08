param(
    [switch]$DesktopReserved,
    [string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-prototype-native-reading',
    [Parameter(Mandatory=$true)][string]$HeadlessEvidence
)
$ErrorActionPreference='Stop'
if(-not $DesktopReserved) { throw 'AGENTS.md requires current explicit desktop availability for this generated visible check.' }
$repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$root='Z:\Projects\OkuRead\local-work-data'
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'The prepared build must be under the private OkuRead build root.' }
$qualification=Get-Content -LiteralPath (Join-Path $HeadlessEvidence 'manifest.json') -Raw | ConvertFrom-Json
. (Join-Path $PSScriptRoot 'qualification.ps1')
Assert-NativeMethodEvidence -Qualification $qualification -BuildDirectory $build
foreach($file in $qualification.binaries) {
    if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified binary changed; repeat headless validation.' }
}
if(Get-Process -Name 'oku_read','oku_read_gui_probe','oku_read_source_test','oku_read_overlay_point_probe' -ErrorAction SilentlyContinue) { throw 'An OkuRead app or visible test is already running.' }
$run=Join-Path (Join-Path $root 'evidence') ('overlay-discovery-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$cases=@(
    @{name='spatial-pass-through';reading=$false;cross=$false;revoke=$false},
    @{name='spatial-reading-target';reading=$true;cross=$false;revoke=$false},
    @{name='cross-process-pass-through';reading=$false;cross=$true;revoke=$false},
    @{name='cross-process-reading-target';reading=$true;cross=$true;revoke=$false},
    @{name='cached-range-revocation';reading=$true;cross=$false;revoke=$true}
)
$started=[DateTime]::UtcNow;$results=@()
try {
    foreach($case in $cases) {
        $arguments=@('--desktop-reserved','--spatial')
        if($case.reading) { $arguments+='--reading-target' }
        if($case.cross) { $arguments+='--cross-process-source' }
        if($case.revoke) { $arguments+='--revoke-check' }
        $info=New-Object System.Diagnostics.ProcessStartInfo
        $info.FileName=Join-Path $build 'oku_read_overlay_point_probe.exe';$info.Arguments=$arguments -join ' ';$info.WorkingDirectory=$run
        $info.UseShellExecute=$false;$info.CreateNoWindow=$true;$info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
        $process=[System.Diagnostics.Process]::Start($info)
        $stdout=$process.StandardOutput.ReadToEndAsync();$stderr=$process.StandardError.ReadToEndAsync()
        if(-not $process.WaitForExit(12000)) { $process.Kill();$process.WaitForExit();$code=124 } else { $code=$process.ExitCode }
        $output=$stdout.GetAwaiter().GetResult();$errors=$stderr.GetAwaiter().GetResult();$process.Dispose()
        $output | Set-Content -LiteralPath (Join-Path $run ($case.name+'.log')) -Encoding utf8
        $errors | Set-Content -LiteralPath (Join-Path $run ($case.name+'-errors.log')) -Encoding utf8
        $events=@($output -split '\r?\n' | Where-Object { $_.StartsWith('{') } | ForEach-Object { $_ | ConvertFrom-Json })
        $point=$events | Where-Object event -eq 'overlay_point_discovery' | Select-Object -Last 1
        $expectedCode=if($case.reading){0}else{1}
        $passed=$code -eq $expectedCode -and $point -and $point.methods_passed -and $point.point_inside -and $point.windows -gt 0 -and $point.visible -eq $point.windows
        $passed=$passed -and $point.global_discovery_passed -eq $case.reading -and $point.discovered_overlays -eq $(if($case.reading){$point.windows}else{0}) -and $point.pass_through_points -eq $(if($case.reading){0}else{$point.windows})
        if($case.revoke) { $revocation=$events | Where-Object event -eq 'overlay_cached_ranges_revoked' | Select-Object -Last 1;$passed=$passed -and $revocation.passed -and $revocation.ranges -eq $revocation.revoked }
        $result=[ordered]@{case=$case.name;passed=[bool]$passed;probe_exit_code=$code;reading_target=$case.reading;cross_process_source=$case.cross;cached_range_revocation=$case.revoke;point=$point}
        $results+=$result;$result | ConvertTo-Json -Depth 4 -Compress | Write-Host
    }
} finally {
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    $hashes=@($files | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object { @{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $repo $_) -Algorithm SHA256).Hash.ToLowerInvariant()} })
    [ordered]@{
        schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');build_directory=$build;headless_evidence=$HeadlessEvidence
        source_commit=(& git -C $repo rev-parse HEAD);source=$hashes;binaries=$qualification.binaries;results=$results
        os=[Environment]::OSVersion.VersionString;gpu=@(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null)
        cpu=@(Get-CimInstance Win32_Processor | ForEach-Object { $_.Name });desktop_reserved=$true;generated_source_only=$true
        input_sent=$false;windows_settings_changed=$false;captured_images_persisted=$false;recognized_text_persisted=$false;runner_case_watchdog_ms=12000
    } | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained generated discovery evidence: $run"
}
if($results.Count -ne $cases.Count -or @($results | Where-Object { -not $_.passed }).Count) { throw 'Generated overlay discovery checks failed; failed evidence is retained.' }

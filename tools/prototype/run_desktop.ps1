param([switch]$DesktopReserved,[ValidateSet('existing','generated')][string]$Source='existing',[ValidateSet('reading','integration')][string]$Mode='reading',[string]$BuildDirectory='Z:\Projects\OkuRead\local-work-data\build\msvc-prototype',[string]$HeadlessEvidence)
$ErrorActionPreference='Stop'
if(-not $DesktopReserved) { throw 'AGENTS.md requires current explicit desktop availability for this prepared visible test.' }
if($Source -eq 'generated' -and $Mode -ne 'integration') { throw 'Generated full-monitor pages require -Mode integration. The default reading check uses the existing desktop.' }
$repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$root='Z:\Projects\OkuRead\local-work-data'
$build=[IO.Path]::GetFullPath($BuildDirectory)
if(-not $build.StartsWith((Join-Path $root 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'The prepared build must be under the private OkuRead build root.' }
if(-not $HeadlessEvidence) { throw 'Provide complete passing isolated native method evidence for this exact build before a desktop capture trial.' }
. (Join-Path $PSScriptRoot 'qualification.ps1')
$qualification=Get-Content -LiteralPath (Join-Path $HeadlessEvidence 'manifest.json') -Raw | ConvertFrom-Json
Assert-NativeMethodEvidence -Qualification $qualification -BuildDirectory $build
foreach($file in $qualification.binaries) {
    if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A qualified binary changed. Repeat isolated native qualification.' }
}
$binary=Join-Path $build 'oku_read_gui_probe.exe'
if(-not (Test-Path -LiteralPath $binary -PathType Leaf)) { throw 'Build the prototype and pass its headless checks first.' }
if(Get-Process -Name 'oku_read','oku_read_gui_probe','oku_read_source_test' -ErrorAction SilentlyContinue) { throw 'An OkuRead app or source test is already running; no new test was launched.' }
$run=Join-Path (Join-Path $root 'evidence') ('prototype-desktop-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow;$code=1
try {
    $info=New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName=$binary;$info.Arguments=if($Mode -eq 'reading'){'--desktop-reserved --reading-trial'}elseif($Source -eq 'existing'){'--desktop-reserved --existing-source'}else{'--desktop-reserved'};$info.WorkingDirectory=$run;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true
    $process=[System.Diagnostics.Process]::Start($info)
    $stdout=$process.StandardOutput.ReadToEndAsync();$stderr=$process.StandardError.ReadToEndAsync()
    $watchdogMs=if($Mode -eq 'reading'){90000}else{35000}
    if(-not $process.WaitForExit($watchdogMs)) { $process.Kill();$process.WaitForExit();$code=124 } else { $code=$process.ExitCode }
    $output=$stdout.GetAwaiter().GetResult();$errors=$stderr.GetAwaiter().GetResult()
    $output | Set-Content -LiteralPath (Join-Path $run 'output.log') -Encoding utf8
    $errors | Set-Content -LiteralPath (Join-Path $run 'errors.log') -Encoding utf8
    Write-Host $output.TrimEnd();if($errors){Write-Host $errors.TrimEnd()};$process.Dispose()
} finally {
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    $hashes=@($files | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object { @{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $repo $_) -Algorithm SHA256).Hash.ToLowerInvariant()} })
    $binaries=@(Get-ChildItem -LiteralPath (Split-Path $binary) -File | Where-Object Extension -in '.exe','.dll' | ForEach-Object { @{name=$_.Name;sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} })
    [ordered]@{
        schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code
        source_commit=(& git -C $repo rev-parse HEAD);source=$hashes;binaries=$binaries;build_directory=$build;headless_evidence=$HeadlessEvidence
        os=[Environment]::OSVersion.VersionString;gpu=@(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null)
        desktop_reserved=$true;generated_source_windows=($Source -eq 'generated');os_capture_used=$true;mode=$Mode;reading_hold_ms=$(if($Mode -eq 'reading'){60000}else{0});runner_watchdog_ms=$watchdogMs;runtime='one-shot BGRA8/FP16 selected from unchanged current display color metadata'
        cpu_image_bytes=0;captured_images_persisted=$false;recognized_text_persisted=$false;input_sent=$false;windows_settings_changed=$false;owner_screenshots_enabled=($Mode -eq 'reading')
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained numeric desktop-test evidence: $run"
}
if($code -ne 0) { throw "Prototype desktop validation failed ($code). Failed evidence is retained at $run" }

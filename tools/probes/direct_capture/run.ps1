param(
    [ValidateSet('offscreen','offscreen-copy-bench','offscreen-copy-pool','wgc','wgc-markers','wgc-copy','wgc-copy-markers','wgc-lifetime')][string]$Mode = 'offscreen',
    [switch]$DesktopReserved,
    [switch]$Fp16,
    [string]$BuildPreset = 'msvc-cuda-debug',
    [string]$OwnerDisplayCondition = 'not supplied'
)
$ErrorActionPreference = 'Stop'
$needsDesktop = $Mode -in 'wgc','wgc-markers','wgc-copy','wgc-copy-markers','wgc-lifetime'
if ($needsDesktop -and -not $DesktopReserved) { throw 'AGENTS.md requires a current, explicit owner desktop reservation.' }
if ($Fp16 -and $Mode -notin 'wgc','wgc-copy') { throw 'FP16 is selected separately only for wgc or wgc-copy; offscreen modes already cover both formats.' }
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..\..')).Path
$workRoot = if ($env:OKUREAD_WORK_DIR) { [IO.Path]::GetFullPath($env:OKUREAD_WORK_DIR) } else { Join-Path $repo '.work' }
$buildRoot = Join-Path $workRoot 'build'
$binary = (Resolve-Path -LiteralPath (Join-Path $buildRoot "$BuildPreset\oku_read_direct_probe.exe")).Path
if (-not $binary.StartsWith($buildRoot + '\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Probe binary must be in the private build root.' }
$run = Join-Path (Join-Path $workRoot 'evidence') ('direct-' + $Mode + '-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$arguments = @(('--' + $Mode))
if ($needsDesktop) { $arguments += '--desktop-reserved' }
if ($Fp16) { $arguments += '--fp16' }
$exitCode = 1
$start = [DateTime]::UtcNow.ToString('o')
try {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $binary
    $info.Arguments = $arguments -join ' '
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.WorkingDirectory = $run
    $process = [System.Diagnostics.Process]::Start($info)
    $stdout = $process.StandardOutput.ReadToEndAsync()
    $stderr = $process.StandardError.ReadToEndAsync()
    if (-not $process.WaitForExit(30000)) {
        # This is our isolated probe, never an owner app. Unknown GPU completion
        # retires the process; it cannot deliberately return/reuse held frames.
        $process.Kill()
        $process.WaitForExit()
        $exitCode = 124
    } else { $exitCode = $process.ExitCode }
    $output = $stdout.GetAwaiter().GetResult()
    $errors = $stderr.GetAwaiter().GetResult()
    $output | Set-Content -LiteralPath (Join-Path $run 'output.jsonl') -Encoding utf8
    $errors | Set-Content -LiteralPath (Join-Path $run 'errors.jsonl') -Encoding utf8
    Write-Host $output.TrimEnd()
    if ($errors) { Write-Host $errors.TrimEnd() }
    $process.Dispose()
} finally {
    $ErrorActionPreference = 'Stop'
    [ordered]@{
        schema = 1; started_utc = $start; ended_utc = [DateTime]::UtcNow.ToString('o')
        mode = $Mode; format = if ($Fp16) { 'FP16' } elseif ($Mode.StartsWith('offscreen')) { 'BGRA8+FP16' } else { 'BGRA8' }
        exit_code = $exitCode; binary = $binary
        executable_sha256 = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
        source_commit = (& git -C $repo rev-parse HEAD)
        source_hashes = @(Get-ChildItem -LiteralPath $PSScriptRoot -File | ForEach-Object { @{name=$_.Name; sha256=(Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()} })
        canonical_sampler_sha256 = (Get-FileHash -LiteralPath (Join-Path $repo 'include\okuread\analysis\color.hpp') -Algorithm SHA256).Hash.ToLowerInvariant()
        os = [Environment]::OSVersion.VersionString
        gpu = @(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null)
        display = @(Get-CimInstance Win32_VideoController | Select-Object CurrentHorizontalResolution,CurrentVerticalResolution,CurrentRefreshRate)
        owner_labelled_display_condition = $OwnerDisplayCondition
        hdr_state = 'not independently recorded; requested texture format is recorded separately'
        images_persisted = $false; text_persisted = $false
        qualification = 'API-path probe only; S1 source, S11 full lifetime/backpressure, and command trace gates remain separate'
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained probe evidence: $run"
}
if ($exitCode -ne 0) { throw "Probe failed ($exitCode); retained at $run" }

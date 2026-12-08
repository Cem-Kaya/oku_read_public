param(
    [ValidateSet('prepare','prepare-fp32-diagnostic','models','gpu','ocr','reading')][string]$Mode='gpu',
    [string]$Preset='msvc-prototype'
)
$ErrorActionPreference='Stop'
if($Mode -in 'reading','ocr') { throw 'These generated fixtures can create native windows. Run the isolated native method qualification with tools/build.ps1 -Preset msvc-prototype -DesktopReserved only after current desktop availability.' }
$repo=(Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\..')).Path
$root='Z:\Projects\OkuRead\local-work-data'
$name=switch($Mode) { 'prepare' {'oku_read_prepare.exe'} 'prepare-fp32-diagnostic' {'oku_read_prepare.exe'} 'models' {'oku_read_prepare.exe'} 'gpu' {'oku_read_gpu_tests.exe'} 'ocr' {'oku_read_ocr_tests.exe'} 'reading' {'oku_read_shell_tests.exe'} }
$arguments=switch($Mode) { 'prepare' {'--prepare'} 'prepare-fp32-diagnostic' {'--prepare-fp32-diagnostic'} 'models' {'--inspect'} 'reading' {'--hidden-uia'} default {''} }
$buildRoot=Join-Path $root 'build'
$binary=(Resolve-Path -LiteralPath (Join-Path $buildRoot "$Preset\$name")).Path
if(-not $binary.StartsWith($buildRoot+'\',[StringComparison]::OrdinalIgnoreCase)) { throw 'Prototype binaries must stay inside the private build root.' }
$run=Join-Path (Join-Path $root 'evidence') ('prototype-'+$Mode+'-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow
$exitCode=1
try {
    $info=New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName=$binary;$info.Arguments=$arguments;$info.UseShellExecute=$false;$info.CreateNoWindow=$true
    $info.RedirectStandardOutput=$true;$info.RedirectStandardError=$true;$info.WorkingDirectory=$run
    $process=[System.Diagnostics.Process]::Start($info)
    $stdout=$process.StandardOutput.ReadToEndAsync();$stderr=$process.StandardError.ReadToEndAsync()
    $timeout=if($Mode.StartsWith('prepare')){600000}else{90000}
    if(-not $process.WaitForExit($timeout)) { $process.Kill();$process.WaitForExit();$exitCode=124 } else { $exitCode=$process.ExitCode }
    $output=$stdout.GetAwaiter().GetResult();$errors=$stderr.GetAwaiter().GetResult()
    $output | Set-Content -LiteralPath (Join-Path $run 'output.log') -Encoding utf8
    $errors | Set-Content -LiteralPath (Join-Path $run 'errors.log') -Encoding utf8
    Write-Host $output.TrimEnd();if($errors){Write-Host $errors.TrimEnd()}
    $process.Dispose()
} finally {
    $files=@(& git -C $repo ls-files --cached --others --exclude-standard)
    $hashes=@($files | Where-Object { Test-Path -LiteralPath (Join-Path $repo $_) -PathType Leaf } | ForEach-Object {
        @{path=$_;sha256=(Get-FileHash -LiteralPath (Join-Path $repo $_) -Algorithm SHA256).Hash.ToLowerInvariant()}
    })
    [ordered]@{
        schema=1;mode=$Mode;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$exitCode
        binary=$binary;binary_sha256=(Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash.ToLowerInvariant()
        source_commit=(& git -C $repo rev-parse HEAD);source=$hashes
        gpu=@(& nvidia-smi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null)
        os=[Environment]::OSVersion.VersionString;desktop_used=$false;os_capture_used=$false
        inputs=if($Mode.StartsWith('prepare') -or $Mode -eq 'models'){'pinned local models only'}else{'generated synthetic fixtures only'}
        captured_images_persisted=$false;recognized_desktop_text_persisted=$false
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "Retained prototype evidence: $run"
}
if($exitCode -ne 0){throw "Headless prototype check failed ($exitCode); retained at $run"}

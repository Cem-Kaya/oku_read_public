param(
    [Parameter(Mandatory=$true)][string]$QualifiedEvidence,
    [switch]$DesktopReserved,
    [switch]$SourceLine=$true,
    [switch]$SourceLines,
    [switch]$ReadingBlocks,
    [switch]$TextOnly,
    [switch]$TracePlay,
    [switch]$Refreshable,
    [string]$ReplaceSentenceEvidence
)
$ErrorActionPreference='Stop'
if($TextOnly) { $ReadingBlocks=$true }
if($ReadingBlocks) { $SourceLines=$true;$Refreshable=$true }
if($TracePlay -and -not $SourceLines) { throw 'The numeric target trace requires the native source-lines path.' }
if(-not $DesktopReserved) { throw 'This visible, whole-screen OCR trial requires current desktop availability under AGENTS.md. No test was launched.' }
$singleLine=$SourceLine -and -not $SourceLines
$private='Z:\Projects\OkuRead\local-work-data'
$qualified=Get-Content -LiteralPath (Join-Path $QualifiedEvidence 'manifest.json') -Raw | ConvertFrom-Json
if($qualified.exit_code -ne 0 -or -not $qualified.private_qualified -or $qualified.test_filter -or -not $qualified.worker_binaries) { throw 'A complete passing private OCR qualification is required.' }
if($singleLine -and -not $qualified.native_source_geometry) { throw 'The source-positioned line needs a complete source-geometry qualification.' }
if($SourceLines -and -not $qualified.native_source_lines) { throw 'Multiple native lines need a complete multi-line qualification.' }
if($ReadingBlocks -and -not $qualified.native_source_blocks) { throw 'Native paragraphs need a complete paragraph qualification.' }
if($ReadingBlocks -and -not $qualified.native_independent_reading) { throw 'Independent reading targets need complete qualification.' }
if($ReadingBlocks -and -not $qualified.native_projected_geometry) { throw 'Source-projected drawing needs complete qualification.' }
if($TextOnly -and -not $qualified.native_text_only) { throw 'Text-only appearance needs complete qualification.' }
if($TracePlay -and -not $qualified.native_target_trace) { throw 'Target tracing needs complete qualification.' }
if($Refreshable -and -not $qualified.native_refresh_session) { throw 'Refresh needs complete native lifecycle qualification.' }
$build=[IO.Path]::GetFullPath($qualified.build_directory)
$support=[IO.Path]::GetFullPath($qualified.worker_directory)
foreach($path in @($build,$support)) { if(-not $path.StartsWith((Join-Path $private 'build\'),[StringComparison]::OrdinalIgnoreCase)) { throw 'Only private OkuRead builds are allowed.' } }
foreach($file in $qualified.sources) { if((Get-FileHash -LiteralPath $file.path -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A source changed after the private OCR qualification.' } }
foreach($file in $qualified.binaries) { if((Get-FileHash -LiteralPath (Join-Path $build $file.name) -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A native reading-test binary changed after qualification.' } }
foreach($file in $qualified.worker_binaries) { if((Get-FileHash -LiteralPath $file.path -Algorithm SHA256).Hash -ne $file.sha256) { throw 'A GPU worker/decoder dependency changed after qualification.' } }
if(Get-Process -Name oku_read -ErrorAction SilentlyContinue) { throw 'The full application is still running. The single-window trial was not launched.' }
$run=Join-Path (Join-Path $private 'evidence') ('one-window-ocr-manual-'+[guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
$started=[DateTime]::UtcNow;$code=1;$replaced=$false
try {
    if($ReplaceSentenceEvidence) {
        $sentence=Get-Content -LiteralPath (Join-Path $ReplaceSentenceEvidence 'manifest.json') -Raw | ConvertFrom-Json
        $sentenceBinary=Join-Path $sentence.build_directory 'oku_read_reading_overlay.exe'
        $expected=$sentence.binaries | Where-Object name -eq 'oku_read_reading_overlay.exe'
        if(-not $expected -or (Get-FileHash -LiteralPath $sentenceBinary -Algorithm SHA256).Hash -ne $expected.sha256) { throw 'The sentence-test identity changed; it was left untouched.' }
        $process=Get-Process -Id $sentence.manual_pid -ErrorAction SilentlyContinue
        if($process) {
            $created=$process.StartTime.ToUniversalTime()
            if($process.Path -ne $sentenceBinary -or $created -lt [DateTime]::Parse($sentence.started_utc).ToUniversalTime() -or $created -gt [DateTime]::Parse($sentence.ended_utc).ToUniversalTime().AddSeconds(1)) { throw 'The old sentence-test PID was reused; it was left untouched.' }
            try { $null=$process.CloseMainWindow();if(-not $process.WaitForExit(3000)) { $process.Kill();$process.WaitForExit() };$replaced=$true }finally { $process.Dispose() }
        }
    }
    # No OkuRead test text may be left on the source screen. Refuse another
    # live native fixture rather than recognizing our own accepted sentence.
    if(Get-Process -Name oku_read_reading_overlay,oku_read_source_line_label,oku_read_source_lines -ErrorAction SilentlyContinue) { throw 'A reading fixture is still open. Close it before this one-shot OCR trial.' }
    $binary=Join-Path $build $(if($SourceLines){'oku_read_source_lines.exe'}elseif($singleLine){'oku_read_source_line_label.exe'}else{'oku_read_reading_overlay.exe'})
    $extra=@();if($SourceLines) { $extra+='--source-lines' }elseif($singleLine) { $extra+='--source-line' }
    if($ReadingBlocks) { $extra+='--reading-blocks' }
    if($TextOnly) { $extra+='--text-only' }
    if($TracePlay) { $extra+='--trace-play' }
    if($Refreshable) { $extra+='--refreshable' }
    & python -B (Join-Path $PSScriptRoot 'ocr_test.py') --desktop-reserved --fixture screen --worker-dir $support --window $binary --timeout-ms 120000 @extra 2>&1 | Tee-Object -FilePath (Join-Path $run 'test-numeric.jsonl')
    $code=$LASTEXITCODE
}finally {
    [ordered]@{schema=1;started_utc=$started.ToString('o');ended_utc=[DateTime]::UtcNow.ToString('o');exit_code=$code;qualified_evidence=$QualifiedEvidence;build_directory=$build;worker_directory=$support;sentence_test_replaced=$replaced;desktop_reserved=$true;whole_screen_one_shot=$true;source_positioned=[bool]($singleLine -or $SourceLines);display_scope=if($SourceLines){$(if($ReadingBlocks){'bounded_native_paragraphs'}else{'bounded_flat_lines'})}elseif($singleLine){'one_flat_line'}else{'complete_transcript'};source_line_limit=if($SourceLines){512}else{1};transparent_native_richedit=[bool](-not ($singleLine -or $SourceLines));native_text_provider=if($SourceLines){'win32_text_labels'}elseif($singleLine){'win32_text_label'}else{'win32_richedit_document'};qt_shell=$false;text_only=[bool]$TextOnly;filled_word_background=[bool]($ReadingBlocks -and -not $TextOnly);target_trace_id=if($TracePlay){1}else{0};capture_and_worker_stop_before_document=$true;automatic_document_close=$false;refresh_button=[bool]$Refreshable;refresh_explicit_only=$true;test_logging=$true;images_saved=$false;recognized_text_saved=$false;windows_settings_changed=$false;input_sent=$false;speech_accepted=$false} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $run 'manifest.json') -Encoding utf8
    Write-Host "One-window OCR trial evidence: $run"
}
if($code -ne 0) { throw 'The single-window OCR trial failed; numeric diagnostics were retained.' }

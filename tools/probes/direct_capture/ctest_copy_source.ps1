$ErrorActionPreference = 'Stop'
if ($env:OKUREAD_SOURCE_MARKERS_RESERVED -ne '1') {
    Write-Host 'Skipped: explicit source-window desktop reservation required.'
    exit 77
}
& (Join-Path $env:OKUREAD_PROBE_BINARY_DIR 'oku_read_direct_probe.exe') --wgc-copy-markers --desktop-reserved
exit $LASTEXITCODE

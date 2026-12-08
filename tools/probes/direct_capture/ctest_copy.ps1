$ErrorActionPreference = 'Stop'
if ($env:OKUREAD_DESKTOP_RESERVED -ne '1') {
    Write-Host 'Skipped: explicit current desktop reservation required.'
    exit 77
}
& (Join-Path $env:OKUREAD_PROBE_BINARY_DIR 'oku_read_direct_probe.exe') --wgc-copy --desktop-reserved
exit $LASTEXITCODE

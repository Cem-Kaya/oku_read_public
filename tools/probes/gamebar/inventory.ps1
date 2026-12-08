# Run: pwsh -NoProfile -File inventory.ps1 (read-only; writes evidence only under Z:).
param([string]$OutputDir = 'Z:\Projects\OkuRead\local-work-data\probes\gamebar')
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$pkg = Get-AppxPackage Microsoft.XboxGamingOverlay
$hags = Get-ItemProperty 'HKLM:\SYSTEM\CurrentControlSet\Control\GraphicsDrivers'
$facts = [ordered]@{
    Timestamp = (Get-Date -Format o)
    OS = Get-CimInstance Win32_OperatingSystem | Select-Object Caption, Version, BuildNumber
    Build = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion' | Select-Object DisplayVersion, CurrentBuild, UBR
    GPU = @(Get-CimInstance Win32_VideoController | Select-Object Name, DriverVersion, DriverDate, CurrentHorizontalResolution, CurrentVerticalResolution, CurrentRefreshRate)
    HwSchMode = $hags.HwSchMode
    HwSchModePresent = $null -ne $hags.PSObject.Properties['HwSchMode']
    Processes = @(Get-Process -ErrorAction SilentlyContinue | Where-Object ProcessName -Match '^(GameBar|GameBarFTServer|GameBarPresenceWriter|Taskmgr|Narrator|osk|XboxGameBarWidgets)$' | Select-Object ProcessName, Id)
    Package = $pkg | Select-Object Name, Version, PackageFullName, InstallLocation, SignatureKind, Status
}
$facts | ConvertTo-Json -Depth 8 | Tee-Object -FilePath (Join-Path $OutputDir 'inventory.json')
if ($pkg) {
    $manifest = Get-AppxPackageManifest $pkg
    $manifest.OuterXml | Set-Content (Join-Path $OutputDir 'AppxManifest.xml') -Encoding utf8
    $manifest.SelectNodes('//*[local-name()="Capabilities" or local-name()="Extension" or local-name()="Application"]') | ForEach-Object OuterXml | Set-Content (Join-Path $OutputDir 'manifest-extract.txt') -Encoding utf8
}

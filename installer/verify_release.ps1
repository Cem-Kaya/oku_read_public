# Verify a locally GPU-qualified package before publishing its draft release.
# This script reads source, JSON, checksums and the MSI database only.
param(
    [Parameter(Mandatory)][string]$Directory,
    [Parameter(Mandatory)][string]$Tag,
    [Parameter(Mandatory)][string]$Commit
)
$ErrorActionPreference='Stop'
if($Tag -notmatch '^v\d+\.\d+\.\d+$' -or $Commit -notmatch '^[a-f0-9]{40}$') { throw 'Invalid release identity.' }
$folder=[IO.Path]::GetFullPath($Directory)
$version=$Tag.Substring(1)
$msiName='OkuRead-'+$version+'-x64.msi'
$armName="OkuRead-$version-arm64.msi"
$expected=@($msiName,$armName,'package-arm64-manifest.json','package-manifest.json','release-manifest.json'
    foreach($arch in 'x64','arm64') {
        "OkuRead-$version-$arch-portable.zip"
        "portable-$arch-manifest.json"
    }
) | Sort-Object
$seen=@()
foreach($line in Get-Content -LiteralPath (Join-Path $folder 'SHA256SUMS')) {
    if($line -notmatch '^([a-f0-9]{64})  ([A-Za-z0-9._-]+)$') { throw 'Invalid checksum record.' }
    $hash=$Matches[1];$name=$Matches[2]
    if($name -notin $expected -or $name -in $seen) { throw 'Unexpected or duplicate checksum entry.' }
    if((Get-FileHash -LiteralPath (Join-Path $folder $name) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $hash) { throw ('Checksum mismatch: '+$name) }
    $seen+=,$name
}
if(@(Compare-Object $expected @($seen | Sort-Object)).Count) { throw 'Release checksum list is incomplete.' }
$receipt=Get-Content -LiteralPath (Join-Path $folder 'release-manifest.json') -Raw | ConvertFrom-Json
$package=Get-Content -LiteralPath (Join-Path $folder 'package-manifest.json') -Raw | ConvertFrom-Json
if($receipt.schema -ne 1 -or $receipt.version -ne $version -or $receipt.source_commit -ne $Commit) { throw 'Qualification is bound to different source or version.' }
$q=$receipt.qualification
if(-not $q.passed -or -not $q.complete -or $q.test_count -lt 1 -or $q.failed -ne 0 -or $q.skipped -ne 0 -or -not $q.private_desktop_cleanup) { throw 'Complete local application qualification is required.' }
if(-not $receipt.installed_layout.passed -or $receipt.installed_layout.test_count -lt 1) { throw 'Installed-layout checks are required.' }
if(-not $package.installed_layout -or -not $package.runtime_offline -or $package.bundled_device_plans -or $package.version -ne $version) { throw 'Unexpected package layout or runtime policy.' }
. (Join-Path $PSScriptRoot 'directml_payload.ps1')
Assert-DirectMLPayload $package
$arm=Get-Content -LiteralPath (Join-Path $folder 'package-arm64-manifest.json') -Raw | ConvertFrom-Json
Assert-DirectMLPayload $arm
if ($arm.arch -cne 'arm64' -or !$arm.tensorrt_rtx -or !$arm.installed_layout -or !$arm.runtime_offline -or
    $arm.bundled_device_plans -or $arm.version -ne $version -or $arm.msi -cne $armName -or $arm.wix_exit -ne 0) {
    throw 'Unexpected ARM64 installer or runtime policy.'
}
$armMsi=Get-Item -LiteralPath (Join-Path $folder $armName)
$armHash=(Get-FileHash -LiteralPath $armMsi.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
if ($arm.msi_sha256 -ne $armHash -or $arm.msi_bytes -ne $armMsi.Length -or
    $receipt.arm64_msi.filename -cne $armName -or $receipt.arm64_msi.sha256 -ne $armHash -or
    $receipt.arm64_msi.bytes -ne $armMsi.Length -or !$receipt.arm64_msi.payload_verified) {
    throw 'ARM64 MSI differs from the verified package.'
}
& (Join-Path $PSScriptRoot 'verify_msi.ps1') -Msi $armMsi.FullName -Version $version -Arch arm64 -Report (Join-Path $folder 'arm64-msi-structure-result.json') -ExpectedDirectML $true
if ($package.directml -ne $true -or $package.cpu -ne $true -or $package.vulkan -ne $true) {
    throw 'Publication requires the hybrid MSI with all four workers.'
}
& python -B (Join-Path $PSScriptRoot 'verify_portable.py') --directory $folder --version $version
if ($LASTEXITCODE) { throw 'Portable release verification failed.' }
$msi=Get-Item -LiteralPath (Join-Path $folder $msiName)
$actual=(Get-FileHash -LiteralPath $msi.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
if($package.msi_sha256 -ne $actual -or $package.msi_bytes -ne $msi.Length -or $receipt.msi.sha256 -ne $actual -or $receipt.msi.bytes -ne $msi.Length -or $receipt.msi.filename -ne $msiName) { throw 'MSI differs from the tested package.' }
$repo=[IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$source=@(& git -C $repo ls-files | Where-Object { $_ -match '^(src/|include/|cuda/|tests/|cmake/|tools/|third_party/|installer/|CMakeLists.txt$|CMakePresets.json$|AGENTS.md$)' } | Sort-Object -Unique)
if($LASTEXITCODE -or @($receipt.source_files).Count -ne $source.Count -or @(Compare-Object $source @($receipt.source_files.path | Sort-Object)).Count) { throw 'Qualified source inventory differs from the tagged checkout.' }
foreach($entry in $receipt.source_files) {
    if($entry.path -notmatch '^[A-Za-z0-9_./-]+$' -or $entry.path -match '(^|/)\.\.(/|$)' -or $entry.path.StartsWith('/')) { throw 'Invalid source path in qualification.' }
    # Git normalizes line endings. Compare canonical text bytes so CRLF on a
    # Windows checkout cannot invalidate an otherwise identical source tree.
    $bytes=[IO.File]::ReadAllBytes((Join-Path $repo $entry.path))
    if($entry.path -match '\.(ico|png)$') { $canonical=$bytes }
    else {
        $text=[Text.Encoding]::UTF8.GetString($bytes).Replace("`r`n","`n")
        $canonical=[Text.Encoding]::UTF8.GetBytes($text)
    }
    $hash=[Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($canonical)).ToLowerInvariant()
    if($hash -ne $entry.normalized_sha256) { throw ('Tagged source differs from qualification: '+$entry.path) }
}
& (Join-Path $PSScriptRoot 'verify_msi.ps1') -Msi $msi.FullName -Version $version -Report (Join-Path $folder 'msi-structure-result.json') -ExpectedDirectML $true
if($LASTEXITCODE) { throw 'MSI structure validation failed.' }
[ordered]@{event='release_verified';passed=$true;tag=$Tag;source_commit=$Commit;local_application_tests=$q.test_count;installed_layout_tests=$receipt.installed_layout.test_count;source_files=$source.Count;msi_sha256=$actual;arm64_msi_sha256=$armHash;gpu_tests_ran_on_github=$false;msi_installed=$false} | ConvertTo-Json -Compress

param([Parameter(Mandatory=$true)][string]$Binary)
$ErrorActionPreference='Stop'
$fixture=Join-Path 'Z:\Projects\OkuRead\local-work-data\evidence' ('msi-core-'+[guid]::NewGuid().ToString('N'))
& $Binary $fixture
exit $LASTEXITCODE

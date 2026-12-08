param(
    [switch]$DesktopReserved,
    [switch]$PrivateGeneratedCheck,
    [ValidateRange(2,20)][int]$N = 10,
    [string]$BuildDirectory,
    [string]$EvidenceDirectory,
    [string]$PythonExecutable = 'python'
)
$ErrorActionPreference = 'Stop'
if(-not $DesktopReserved) { throw 'Requires -DesktopReserved after the owner frees the desktop.' }
if([string]::IsNullOrWhiteSpace($BuildDirectory) -or [string]::IsNullOrWhiteSpace($EvidenceDirectory)) { throw 'BuildDirectory and EvidenceDirectory are required.' }
if($N % 2) { throw 'N must be even: warm reads per arm per gap, with first reads stored separately.' }
$latencyArgs = @('-B',(Join-Path $PSScriptRoot 'owner_latency.py'),'--desktop-reserved','--build-directory',$BuildDirectory,'--evidence-directory',$EvidenceDirectory,'--warm-reads',[string]$N)
if($PrivateGeneratedCheck) { $latencyArgs += '--private-generated-check' }
& $PythonExecutable @latencyArgs
exit $LASTEXITCODE

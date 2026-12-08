# Build: pwsh -NoProfile -File build.ps1. Uses installed VS2022 C++ tools; outputs stay on Z:.
param([string]$OutputDir = 'Z:\Projects\OkuRead\local-work-data\probes\band_magnify')
$ErrorActionPreference = 'Stop'
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio 2022 C++ tools not found.' }
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$bat = Join-Path $OutputDir 'build-probe.cmd'
@"
@echo off
call "$vs\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cd /d "$OutputDir"
cl /nologo /std:c++20 /EHsc /W4 /WX /utf-8 /DUNICODE /D_UNICODE "$PSScriptRoot\band_magnify_test.cpp" /Fe:band_magnify_test.exe /Fo:band_magnify_test.obj /link user32.lib gdi32.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $bat -Encoding ascii
$log = Join-Path $OutputDir ('build-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '.log')
& $env:ComSpec /d /c $bat 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "Probe build failed: $LASTEXITCODE" }

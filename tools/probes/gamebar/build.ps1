# Build: pwsh -NoProfile -File build.ps1. Uses installed VS2022/SDK; outputs stay on Z:.
param([string]$OutputDir = 'Z:\Projects\OkuRead\local-work-data\probes\gamebar')
$ErrorActionPreference = 'Stop'
$vswhere = 'C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -version '[17.0,18.0)' -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
if (-not $vs) { throw 'Visual Studio 2022 C++ tools not found.' }
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null
$bat = Join-Path $OutputDir 'build-probe.cmd'
@"
@echo off
set "PATH=C:\Program Files (x86)\Microsoft Visual Studio\Installer;%PATH%"
call "$vs\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
cd /d "$OutputDir"
cl /nologo /std:c++20 /EHsc /W4 /utf-8 /DUNICODE /D_UNICODE "$PSScriptRoot\gamebar_probe.cpp" /Fe:gamebar_probe.exe /Fo:gamebar_probe.obj /link user32.lib gdi32.lib advapi32.lib dwmapi.lib d3d11.lib dxgi.lib windowsapp.lib
exit /b %errorlevel%
"@ | Set-Content -LiteralPath $bat -Encoding ascii
$log = Join-Path $OutputDir ('build-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff') + '.log')
& $env:ComSpec /d /c $bat 2>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "Probe build failed: $LASTEXITCODE" }

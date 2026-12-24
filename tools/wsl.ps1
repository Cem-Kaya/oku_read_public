<#
.SYNOPSIS
Builds OkuRead for Linux and runs its window-free tests in the Arch Linux WSL distribution.

.DESCRIPTION
Omarchy (Arch Linux + Hyprland) is OkuRead's primary Linux target. The arch
WSL distribution is Arch's official WSL image with the same packages and
compilers. It is the owner's own distribution, not a project-only one.

-Setup installs the distribution when it is missing and upgrades it with the
build packages (tools/linux/setup_arch.sh, a full pacman -Syu). With -User it
also creates that Linux account in the wheel group, lets wheel use sudo and
makes the account the default user (tools/linux/configure_wsl.sh). Only a
distribution this run installed is restarted to apply that; an existing one
keeps running and picks it up at its next start. Then, like every run, it
calls tools/linux/build.sh for -Preset: as -User when given, otherwise as the
default user. Build trees stay on the distribution's Linux file system; run
records go to <repo>\.work\evidence.

Tests run without DISPLAY or WAYLAND_DISPLAY, so they cannot open WSLg
windows on the Windows desktop.

.EXAMPLE
.\tools\wsl.ps1 -Setup -Cuda -User yourname -Location D:\WSL\arch

.EXAMPLE
.\tools\wsl.ps1 -Preset linux-clang-cpu -TestFilter verified
#>
param(
    [ValidateSet('linux-cpu','linux-clang-cpu','linux-cuda','linux-dgx-spark','linux-vulkan')][string]$Preset = 'linux-cpu',
    [switch]$Setup,
    [switch]$Cuda,
    [switch]$Vulkan,
    [switch]$SkipTests,
    [string]$TestFilter,
    [string]$Distro = 'arch',
    [string]$Location,
    [string]$User
)
$ErrorActionPreference = 'Stop'
$env:WSL_UTF8 = '1'
if ($Distro -notmatch '^[A-Za-z0-9._-]+$') { throw 'Unsupported WSL distribution name.' }
if (($User -or $Cuda -or $Vulkan -or $Location) -and -not $Setup) { throw '-User, -Cuda, -Vulkan and -Location apply with -Setup only.' }
if ($User -and $User -cnotmatch '^[a-z_][a-z0-9_-]{0,31}$') { throw 'Use a lowercase Linux user name.' }

function Invoke-Wsl {
    param([Parameter(Mandatory = $true)][string[]]$Arguments, [string]$Failure)
    & wsl.exe @Arguments
    if ($LASTEXITCODE) { throw "$Failure (exit $LASTEXITCODE)" }
}

$repo = Split-Path -Parent $PSScriptRoot
$installed = @(& wsl.exe --list --quiet) | ForEach-Object { $_.Trim() } | Where-Object { $_ }
$created = $false
if ($Distro -notin $installed) {
    if (-not $Setup) { throw "WSL distribution '$Distro' is missing. Run tools\wsl.ps1 -Setup first." }
    $install = @('--install', 'archlinux', '--name', $Distro, '--no-launch')
    if ($Location) {
        New-Item -ItemType Directory -Force -Path $Location | Out-Null
        $install += @('--location', $Location)
    }
    Invoke-Wsl $install "Installing $Distro failed"
    $created = $true
}

$translated = @(& wsl.exe -d $Distro -e wslpath -a -u ($repo -replace '\\', '/'))
$linuxRepo = if ($translated.Count) { "$($translated[0])".Trim() } else { '' }
if ($LASTEXITCODE -or -not $linuxRepo.StartsWith('/')) { throw "Cannot translate $repo into a WSL path." }

if ($Setup) {
    $packages = @('-d', $Distro, '-u', 'root', '--cd', $linuxRepo, '-e', 'bash', 'tools/linux/setup_arch.sh')
    if ($Cuda) { $packages += '--cuda' }
    if ($Vulkan) { $packages += '--vulkan' }
    Invoke-Wsl $packages 'Installing build packages failed'
    if ($User) {
        Invoke-Wsl @('-d', $Distro, '-u', 'root', '--cd', $linuxRepo, '-e', 'bash', 'tools/linux/configure_wsl.sh', $User) 'Configuring the Linux user failed'
        # The default user in wsl.conf applies at the next start. Never stop a
        # distribution that was already there: the owner may be using it.
        if ($created) { Invoke-Wsl @('--terminate', $Distro) "Restarting $Distro failed" }
        else { Write-Host "$User becomes the default user the next time $Distro starts." }
    }
}

$build = @('-d', $Distro)
if ($User) { $build += @('-u', $User) }
$build += @('--cd', $linuxRepo, '-e', 'bash', 'tools/linux/build.sh', '--preset', $Preset)
if ($SkipTests) { $build += '--skip-tests' }
if ($TestFilter) { $build += @('--test-filter', $TestFilter) }
& wsl.exe @build
exit $LASTEXITCODE

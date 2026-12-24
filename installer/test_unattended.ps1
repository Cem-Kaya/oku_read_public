# Release-gate install/uninstall test on disposable GitHub runners, never the
# owner's installation. Setup may enumerate CUDA devices, but does no capture,
# input, engine preparation, inference or application launch during setup. Validate generated text after setup.
param(
    [Parameter(Mandatory)][string]$Msi,
    [Parameter(Mandatory)][string]$PackageManifest,
    [Parameter(Mandatory)][string]$ReportDirectory,
    [ValidateSet('all','quiet','skip')][string]$Mode='all'
)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows'){throw 'Run only on a disposable GitHub Windows runner.'}
$application=Join-Path $env:LOCALAPPDATA 'Programs\OkuRead'
$assets=Join-Path $env:LOCALAPPDATA 'OkuRead\assets'
if((Test-Path -LiteralPath (Join-Path $application 'oku_read.exe')) -or (Test-Path -LiteralPath (Join-Path $assets 'active.txt'))){throw 'An existing installation was left untouched.'}
$desktop=[Environment]::GetFolderPath([Environment+SpecialFolder]::DesktopDirectory,[Environment+SpecialFolderOption]::DoNotVerify)
$programs=[Environment]::GetFolderPath([Environment+SpecialFolder]::Programs,[Environment+SpecialFolderOption]::DoNotVerify)
if(-not [IO.Path]::IsPathFullyQualified($desktop) -or -not [IO.Path]::IsPathFullyQualified($programs)){throw 'Cannot resolve the current-user shortcut folders.'}
$shortcuts=@((Join-Path $desktop 'OkuRead.lnk'),(Join-Path $programs 'OkuRead\OkuRead.lnk'))
foreach($shortcut in $shortcuts){if(Test-Path -LiteralPath $shortcut){throw 'An existing shortcut was left untouched.'}}
$shell=New-Object -ComObject WScript.Shell
$expectedIcon=(Get-FileHash -LiteralPath (Join-Path $PSScriptRoot '..\src\native\resources\okuread.ico') -Algorithm SHA256).Hash
New-Item -ItemType Directory -Path $ReportDirectory -Force | Out-Null
$package=Get-Content -LiteralPath $PackageManifest -Raw | ConvertFrom-Json
. (Join-Path $PSScriptRoot 'directml_payload.ps1')
Assert-DirectMLPayload $package
if ([Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() -ine $package.arch) { throw 'Requires a runner of matching native architecture.' }
$source=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'setup_manifest.hpp') -Raw
$modelEntries=[regex]::Matches($source,'Asset(?: dictionary)?\{L"([^"]+)",L"[^"]*","([0-9a-f]{64})",(\d+)\}')
if($modelEntries.Count -ne 11){throw 'Unexpected pinned model manifest.'}
$rows=@()
function Run-Msi([string[]]$Arguments,[string]$Log){
 $start=[Diagnostics.ProcessStartInfo]::new();$start.FileName=Join-Path $env:WINDIR 'System32\msiexec.exe';$start.UseShellExecute=$false
 foreach($argument in $Arguments){$start.ArgumentList.Add($argument)}
 foreach($argument in @('/norestart','/L*v',$Log)){$start.ArgumentList.Add($argument)}
 $process=[Diagnostics.Process]::Start($start)
 try {if(-not $process.WaitForExit(1320000)){$process.Kill();throw 'Unattended MSI exceeded its independent deadline.'};return $process.ExitCode}
 finally{$process.Dispose()}
}
# Smoke-test the same no-argument entry point a package validator uses. Run
# only on a disposable native Windows runner, never on a developer desktop.
Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class OkuReadLaunchCheck {
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr FindWindow(string className, IntPtr title);
    [DllImport("user32.dll")]
    public static extern uint GetWindowThreadProcessId(IntPtr h, out uint process);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern IntPtr GetProp(IntPtr h, string name);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)]
    public static extern uint RegisterWindowMessage(string name);
    [DllImport("user32.dll")]
    public static extern bool PostMessage(IntPtr h, uint m, IntPtr w, IntPtr l);
}
"@
function Test-InstalledLaunch {
 $exe=Join-Path $application 'oku_read.exe'
 $stderr=Join-Path $ReportDirectory ($mode+'-startup.log')
 $app=Start-Process -FilePath $exe -WorkingDirectory $application -PassThru -RedirectStandardError $stderr
 try {
  $null=$app.Handle
  $deadline=[DateTime]::UtcNow.AddSeconds(30)
  do {
   Start-Sleep -Milliseconds 150
   $app.Refresh()
   if($app.HasExited){throw "Installed OkuRead exited during startup with code $($app.ExitCode)."}
   # A string parameter would convert PowerShell $null into an empty
   # title, which cannot match the application's nonempty title.
   $window=[OkuReadLaunchCheck]::FindWindow('OkuReadSourceLinesControl-v1',[IntPtr]::Zero)
   [uint32]$ownerId=0
   $null=[OkuReadLaunchCheck]::GetWindowThreadProcessId($window,[ref]$ownerId)
   $ready=$ownerId -eq $app.Id -and [OkuReadLaunchCheck]::GetProp($window,'OkuReadLines.Ready') -ne [IntPtr]::Zero
  } while(!$ready -and [DateTime]::UtcNow -lt $deadline)
  if(!$ready){throw "Installed OkuRead did not show ready controls. Found class=$($window -ne [IntPtr]::Zero), matching process=$($ownerId -eq $app.Id)."}
  $row.capture_blocked=[OkuReadLaunchCheck]::GetProp($window,'OkuRead.App.CaptureBlocked') -ne [IntPtr]::Zero
  $row.exclusion_error=[OkuReadLaunchCheck]::GetProp($window,'OkuRead.App.ExclusionError').ToInt64()
  Write-Host "Installed startup capture_blocked=$($row.capture_blocked) exclusion_error=$($row.exclusion_error)"
  if($app.WaitForExit(11000)){throw "OkuRead stopped during idle startup with code $($app.ExitCode)."}
  if([OkuReadLaunchCheck]::GetProp($window,'OkuRead.App.ReadStarts') -ne [IntPtr]::Zero){throw 'Startup began a read.'}
  $null=[OkuReadLaunchCheck]::GetWindowThreadProcessId($window,[ref]$ownerId)
  if($ownerId -ne $app.Id){throw 'Installed controls disappeared.'}
  $quit=[OkuReadLaunchCheck]::RegisterWindowMessage('OkuRead.RequestExit.v1')
  if(!$quit -or ![OkuReadLaunchCheck]::PostMessage($window,$quit,[IntPtr]::Zero,[IntPtr]::Zero) -or
     !$app.WaitForExit(15000) -or $app.ExitCode -ne 0){throw 'Installed OkuRead did not exit cleanly.'}
 } finally {
  if(!$app.HasExited){$app.Kill()}
  $app.WaitForExit()
  $app.Dispose()
  if(Test-Path -LiteralPath $stderr){Get-Content -LiteralPath $stderr -Tail 10 | Write-Host}
 }
}

$modes = if($Mode -eq 'all'){@('quiet','skip')}else{@($Mode)}
try {
 foreach($mode in $modes){
  $switch=if($mode -eq 'basic'){'/qb!'}else{'/qn'}
  $row=[ordered]@{mode=$mode;passed=$false;gpu_preparation_expected=$false;app_launched=$false}
  $rows+=,$row
  $installArguments=@('/i',$Msi,$switch)
  if($mode -ne 'quiet'){$installArguments+=('OKUREAD_EXTRA_MODELS='+$(if($mode -eq 'skip'){'0'}else{'1'}))}
  $installLog=Join-Path $ReportDirectory ($mode+'-install.log')
  $row.install_exit=Run-Msi $installArguments $installLog
  if($row.install_exit -ne 0){throw 'Unattended installation failed.'}
  foreach($entry in $package.payload){if((Get-FileHash -LiteralPath (Join-Path $application $entry.path) -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry.sha256){throw 'Installed payload differs.'}}
  # Validate that a non-NVIDIA machine can load the native worker and CRT.
  & (Join-Path $application 'oku_read_snapshot_decoder.exe') --self-test
  if ($LASTEXITCODE -ne 0) { throw 'Installed snapshot decoder self-test failed.' }
  if ($package.cpu) {
    & (Join-Path $application 'oku_read_cpu_worker.exe') --offscreen-self-test
    if ($LASTEXITCODE -ne 0) { throw 'Installed CPU worker generated-text test failed.' }
    $row.cpu_verified=$true
  }
  $row.payload_files=@($package.payload).Count
  foreach($shortcutPath in $shortcuts){
   if(-not (Test-Path -LiteralPath $shortcutPath -PathType Leaf)){throw 'An installed shortcut is missing.'}
   $shortcut=$shell.CreateShortcut($shortcutPath)
   if(-not [string]::Equals($shortcut.TargetPath,(Join-Path $application 'oku_read.exe'),[StringComparison]::OrdinalIgnoreCase) -or -not [string]::Equals([IO.Path]::TrimEndingDirectorySeparator($shortcut.WorkingDirectory),[IO.Path]::TrimEndingDirectorySeparator($application),[StringComparison]::OrdinalIgnoreCase) -or -not [string]::IsNullOrEmpty($shortcut.Arguments)){throw 'Installed shortcut target, working directory or arguments differ.'}
   if($shortcut.IconLocation -notmatch '^(.*),\s*0$'){throw 'Installed shortcut uses the wrong icon index.'}
   $iconPath=$Matches[1].Trim('"')
   if((Get-FileHash -LiteralPath $iconPath -Algorithm SHA256).Hash -ne $expectedIcon){throw 'Installed shortcut icon differs from the selected icon.'}
  }
  $row.start_menu_shortcut_verified=$true
  $row.desktop_shortcut_verified=$true
  $driver=Test-Path -LiteralPath (Join-Path ([Environment]::SystemDirectory) 'nvcuda.dll')
  $declined=Select-String -LiteralPath $installLog -SimpleMatch 'OkuRead setup: CUDA preflight declined before download.' -Quiet
  if($declined -and (!$package.directml -or !$driver)){throw 'Unexpected CUDA preflight decline.'}
  $row.cuda_preflight_declined=[bool]$declined
  if($package.directml -and (!$driver -or $declined)){
    if(Test-Path -LiteralPath (Join-Path $assets 'active.txt')){throw 'Unexpected CUDA asset generation.'}
    $row.model_assets=0
  } else {
    $id=(Get-Content -LiteralPath (Join-Path $assets 'active.txt') -Raw).Trim()
    if($id -notmatch '^[0-9a-f]{32}$'){throw 'Invalid active model generation.'}
    $data=Join-Path (Join-Path $assets 'generations') $id
    foreach($entry in $modelEntries){
     if($mode -eq 'skip' -and $entry.Groups[1].Value -match '/(tiny|small)/'){if(Test-Path -LiteralPath (Join-Path $data $entry.Groups[1].Value)){throw 'Skipped optional asset was installed.'};continue}
     $file=Get-Item -LiteralPath (Join-Path $data $entry.Groups[1].Value);if($file.Length -ne [long]$entry.Groups[3].Value -or (Get-FileHash -LiteralPath $file.FullName -Algorithm SHA256).Hash.ToLowerInvariant() -ne $entry.Groups[2].Value){throw 'Installed model asset differs.'}}
    $row.model_assets=if($mode -eq 'skip'){7}else{11}
    $expectedOptional=if($mode -eq 'skip'){"tiny=0`nsmall=0`n"}else{"tiny=1`nsmall=1`n"}
    if((Get-Content -LiteralPath (Join-Path $data 'optional-models.txt') -Raw) -cne $expectedOptional){throw 'Optional availability differs.'}
    if(@(Get-ChildItem -LiteralPath (Join-Path $data 'engines') -Filter '*.plan' -ErrorAction SilentlyContinue).Count){throw 'Default installation prepared GPU engines.'}
  }
  if($mode -eq 'skip' -and (Get-Content -LiteralPath (Join-Path (Split-Path $assets) 'settings.txt') -Raw) -notmatch 'extra_models=0'){throw 'Skip preference missing.'}
  if(@(Get-Process -Name 'oku_read','oku_read_worker','oku_read_directml_worker','oku_read_cpu_worker','oku_read_vulkan_worker','oku_read_setup_gpu' -ErrorAction SilentlyContinue).Count){throw 'Installer left a runtime or setup helper running.'}
  $startupKey=[Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Software\Microsoft\Windows\CurrentVersion\Run')
  try {if($startupKey -and $null -ne $startupKey.GetValue('OkuRead',$null,[Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)){throw 'Installer enabled startup.'}}
  finally {if($startupKey){$startupKey.Dispose()}}
  Test-InstalledLaunch
  $row.app_launched=$true
  $row.uninstall_exit=Run-Msi @('/x',$Msi,$switch) (Join-Path $ReportDirectory ($mode+'-uninstall.log'))
  if($row.uninstall_exit -ne 0 -or (Test-Path -LiteralPath (Join-Path $application 'oku_read.exe')) -or (Test-Path -LiteralPath (Join-Path $assets 'active.txt'))){throw 'Unattended uninstall failed.'}
  foreach($entry in $package.payload){if(Test-Path -LiteralPath (Join-Path $application $entry.path)){throw "Uninstall left a payload file behind: $($entry.path)"}}
  foreach($shortcutPath in $shortcuts){if(Test-Path -LiteralPath $shortcutPath){throw 'Uninstall left an OkuRead shortcut behind.'}}
  $row.shortcuts_removed=$true
  $row.passed=$true
 }
 [pscustomobject]@{event='unattended_installer';passed=$true;mode=$Mode;modes=$modes.Count;capture_used=$false;gpu_tests_ran=$false} | ConvertTo-Json -Compress
} finally {
 [pscustomobject]@{schema=1;arch=$package.arch;mode=$Mode;expected_modes=$modes.Count;rows=$rows;passed=$rows.Count -eq $modes.Count -and @($rows | Where-Object { -not $_.passed }).Count -eq 0;app_launched=@($rows | Where-Object app_launched).Count -gt 0;capture_used=$false;gpu_tests_ran=$false} | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $ReportDirectory 'result.json') -Encoding UTF8
}

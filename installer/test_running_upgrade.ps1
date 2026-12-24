# Disposable-runner transactions only; never run this on the owner machine.
param(
    [Parameter(Mandatory)][string]$Msi,
    [Parameter(Mandatory)][string]$PreviousMsi,
    [Parameter(Mandatory)][string]$PackageManifest,
    [Parameter(Mandatory)][string]$ReportDirectory,
    [Parameter(Mandatory)][string]$LaunchProbe,
    [ValidateSet('all','fresh-launch','quiet-upgrade','cancel-upgrade')][string]$Scenario='all'
)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows'){throw 'Run only on a disposable GitHub Windows runner.'}
$Msi=[IO.Path]::GetFullPath($Msi)
$PreviousMsi=[IO.Path]::GetFullPath($PreviousMsi)
$app=Join-Path $env:LOCALAPPDATA 'Programs\OkuRead'
if(Test-Path (Join-Path $app 'oku_read.exe')){throw 'An existing installation was left untouched.'}
New-Item -ItemType Directory -Path $ReportDirectory -ErrorAction Stop | Out-Null
& $LaunchProbe | Tee-Object -FilePath (Join-Path $ReportDirectory 'token-session.log')
if($LASTEXITCODE){throw 'Token diagnostics failed.'}
$package=Get-Content $PackageManifest -Raw | ConvertFrom-Json
. (Join-Path $PSScriptRoot 'directml_payload.ps1')
Assert-DirectMLPayload $package
$installer=New-Object -ComObject WindowsInstaller.Installer
function Product-Code($path){$db=$installer.OpenDatabase([IO.Path]::GetFullPath($path),0);$v=$db.OpenView('SELECT `Value` FROM `Property` WHERE `Property` = ''ProductCode''');[void]$v.Execute();$r=$v.Fetch();$r.StringData(1)}
$oldCode=Product-Code $PreviousMsi;$newCode=Product-Code $Msi
function Processes { @(Get-CimInstance Win32_Process | Where-Object {$_.ExecutablePath -and $_.ExecutablePath.StartsWith($app+'\',[StringComparison]::OrdinalIgnoreCase)}) }
function Assert-Count([int]$count){
 $end=[DateTime]::UtcNow.AddSeconds(15)
 do {$found=@(Processes);if($found.Count -eq $count){
   if($count -eq 1){
    if([IO.Path]::GetFileName($found[0].ExecutablePath) -ine 'oku_read.exe'){throw 'Expected the real main executable.'}
    & $LaunchProbe --inspect $found[0].ProcessId | Tee-Object -FilePath (Join-Path $ReportDirectory 'token-session.log') -Append
    if($LASTEXITCODE){throw 'Launched process identity/session/elevation verification failed.'}
   }
   return
  };Start-Sleep -Milliseconds 100}while([DateTime]::UtcNow -lt $end)
 throw "Expected $count installation processes; found $($found.Count)."
}
function Start-App {
 $p=Start-Process (Join-Path $app 'oku_read.exe') -ArgumentList '--startup' -WorkingDirectory $app -PassThru -WindowStyle Hidden
 Start-Sleep -Milliseconds 750
 if($p.HasExited){throw 'Real OkuRead did not remain running; the upgrade test cannot silently pass.'}
 Assert-Count 1
 $second=Start-Process (Join-Path $app 'oku_read.exe') -ArgumentList '--startup' -WorkingDirectory $app -PassThru -WindowStyle Hidden
 if(-not $second.WaitForExit(5000) -or $second.ExitCode -ne 0){throw 'Single-instance startup failed.'};Assert-Count 1
}
function Transaction([string]$name,[string[]]$arguments){
 $si=[Diagnostics.ProcessStartInfo]::new();$si.FileName="$env:WINDIR\System32\msiexec.exe";$si.UseShellExecute=$false
 foreach($a in ($arguments+@('/norestart','/L*v',(Join-Path $ReportDirectory ($name+'.log'))))){$si.ArgumentList.Add($a)}
 $p=[Diagnostics.Process]::Start($si)
 try {if(-not $p.WaitForExit(1320000)){$p.Kill();throw 'MSI deadline exceeded.'};if($p.ExitCode -ne 0){throw "$name failed: $($p.ExitCode)"}}finally{$p.Dispose()}
}
function Verify-New {
 if((Get-ItemPropertyValue -Path 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run' -Name OkuRead) -ne ('"'+(Join-Path $app 'oku_read.exe')+'" --startup')){throw 'Upgrade changed opted-in startup.'}
 if((Get-Content -LiteralPath (Join-Path $env:LOCALAPPDATA 'OkuRead\settings.txt') -Raw) -notmatch 'extra_models=0'){throw 'Upgrade changed Extra models Off.'}
 if($installer.ProductState($newCode) -ne 5 -or $installer.ProductState($oldCode) -ne -1){throw 'New/old registration differs.'}
 foreach($entry in $package.payload){if((Get-FileHash (Join-Path $app $entry.path)).Hash.ToLowerInvariant() -ne $entry.sha256){throw 'Replacement payload differs.'}}
}
Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
public static class OkuReadCancelTransaction {
 [UnmanagedFunctionPointer(CallingConvention.StdCall, CharSet=CharSet.Unicode)]
 public delegate int Handler(IntPtr context, uint kind, [MarshalAs(UnmanagedType.LPWStr)] string message);
 [DllImport("msi.dll", CharSet=CharSet.Unicode)] static extern IntPtr MsiSetExternalUIW(Handler handler, uint filter, IntPtr context);
 [DllImport("msi.dll", CharSet=CharSet.Unicode)] static extern uint MsiInstallProductW(string path, string properties);
 [DllImport("msi.dll", CharSet=CharSet.Unicode)] static extern uint MsiEnableLogW(uint mode, string path, uint attributes);
 [DllImport("msi.dll")] static extern uint MsiSetInternalUI(uint level, IntPtr window);
 public static bool Triggered;
 public static string[] Actions;
 public static uint Run(string path, string action, string log) {
  Triggered=false; var actions=new List<string>();
  Handler handler=(context,kind,message)=> {
   if ((kind & 0xff000000)==0x08000000) {
    actions.Add(message);
    if (!Triggered && message.Contains(": "+action+".")) { Triggered=true; return 2; }
   }
   return 0;
  };
  uint old=MsiSetInternalUI(2,IntPtr.Zero);
  if(MsiEnableLogW(0x3fff,log,0)!=0) throw new Exception("Cannot enable cancellation evidence log.");
  MsiSetExternalUIW(handler,1u<<8,IntPtr.Zero);
  try { return MsiInstallProductW(path,"REBOOT=ReallySuppress OKUREAD_LAUNCH=1"); }
  finally { MsiSetExternalUIW(null,0,IntPtr.Zero); MsiEnableLogW(0,null,0); MsiSetInternalUI(old,IntPtr.Zero); Actions=actions.ToArray(); GC.KeepAlive(handler); }
 }
}
'@
function Cancel-Upgrade([string]$action,[bool]$installPrevious=$true,[bool]$removePrevious=$true) {
 $name='cancel-'+$action
 if($installPrevious){Transaction ($name+'-previous') @('/i',$PreviousMsi,'/qn')}
 $before=@{}; Get-ChildItem -LiteralPath $app -File -Recurse | ForEach-Object {$before[$_.FullName]=(Get-FileHash -LiteralPath $_.FullName).Hash}
 $assets=Join-Path $env:LOCALAPPDATA 'OkuRead\assets\active.txt'
 # A previous hybrid install can have no active CUDA generation at all.
 $hadGeneration=Test-Path -LiteralPath $assets
 if($hadGeneration){$generation=Get-Content -LiteralPath $assets -Raw}
 Start-App
 $code=[OkuReadCancelTransaction]::Run([IO.Path]::GetFullPath($Msi),$action,(Join-Path $ReportDirectory ($name+'.log')))
 [ordered]@{action=$action;exit_code=$code;triggered=[OkuReadCancelTransaction]::Triggered;actions=[OkuReadCancelTransaction]::Actions} | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $ReportDirectory ($name+'.json')) -Encoding utf8
 if($code -ne 1602 -or -not [OkuReadCancelTransaction]::Triggered){throw 'The required MSI cancellation was not exercised.'}
 Assert-Count 0
 if($installer.ProductState($oldCode) -ne 5 -or $installer.ProductState($newCode) -ne -1){throw 'Cancelled upgrade changed product registration.'}
 foreach($file in $before.Keys){if((Get-FileHash -LiteralPath $file).Hash -ne $before[$file]){throw 'Cancelled upgrade did not restore previous payload.'}}
 if((Test-Path -LiteralPath $assets) -ne $hadGeneration -or
    ($hadGeneration -and (Get-Content -LiteralPath $assets -Raw) -cne $generation)){throw 'Cancelled upgrade changed the active model generation.'}
 if($removePrevious){Transaction ($name+'-remove') @('/x',$PreviousMsi,'/qn')}
}
$expectedCases=switch($Scenario){
 'all'{6}
 'fresh-launch'{1}
 'quiet-upgrade'{3}
 'cancel-upgrade'{2}
}
$passed=0
try {
 if($Scenario -in 'all','fresh-launch'){
  Transaction 'fresh-launch' @('/i',$Msi,'/qn','OKUREAD_LAUNCH=1');Assert-Count 1
  Transaction 'fresh-running-remove' @('/x',$Msi,'/qn');Assert-Count 0;$passed++
 }
 if($Scenario -in 'all','quiet-upgrade'){
  Transaction 'quiet-previous' @('/i',$PreviousMsi,'/qn','OKUREAD_EXTRA_MODELS=0')
  $run='HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
  New-Item -Path $run -Force | Out-Null
  $startup='"'+(Join-Path $app 'oku_read.exe')+'" --startup'
  Set-ItemProperty -Path $run -Name OkuRead -Value $startup
  $settings=Join-Path $env:LOCALAPPDATA 'OkuRead\settings.txt'
  if((Get-Content -LiteralPath $settings -Raw) -notmatch 'extra_models=0'){throw 'Previous installer did not save Extra models Off.'}
  Start-App
  Transaction 'quiet-upgrade' @('/i',$Msi,'/qn');Verify-New;Assert-Count 1;$passed++
  Transaction 'quiet-reinstall' @('/i',$Msi,'/qn','REINSTALL=ALL','REINSTALLMODE=a','OKUREAD_LAUNCH=0');Verify-New;Assert-Count 0;$passed++
  Start-App
  Transaction 'quiet-running-uninstall' @('/x',$Msi,'/qn');Assert-Count 0
  if(Test-Path (Join-Path $app 'oku_read.exe')){throw 'Uninstall left payload.'};$passed++
 }
 if($Scenario -in 'all','cancel-upgrade'){
  Cancel-Upgrade 'InstallValidate' $true $false;$passed++
  Cancel-Upgrade 'InstallModels' $false $true;$passed++
 }
}finally{
 [ordered]@{scenario=$Scenario;passed_cases=$passed;expected_cases=$expectedCases;passed=($passed -eq $expectedCases);capture_used=$false;gpu_tests_ran=$false} | ConvertTo-Json | Set-Content (Join-Path $ReportDirectory 'result.json')
}

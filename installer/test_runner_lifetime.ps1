# Real MSI transactions are forbidden outside disposable hosted runners.
param([string]$Msi,[string]$Probe,[string]$ReportDirectory)
$ErrorActionPreference='Stop'
if($env:GITHUB_ACTIONS -ne 'true' -or $env:RUNNER_OS -ne 'Windows'){throw 'Disposable Windows runner only.'}
$Msi=[IO.Path]::GetFullPath($Msi)
$app=Join-Path $env:LOCALAPPDATA 'Programs/OkuRead'
if(Test-Path "$app/oku_read.exe"){throw 'Existing installation left untouched.'}
New-Item -ItemType Directory $ReportDirectory | Out-Null
function Transaction($operation,$name){
 $p=Start-Process msiexec.exe -ArgumentList @($operation,('"'+$Msi+'"'),'/qn','/norestart','OKUREAD_LAUNCH=0','/L*v',('"'+$ReportDirectory+'/'+$name+'.log"')) -WindowStyle Hidden -PassThru
 if(-not $p.WaitForExit(1320000) -or $p.ExitCode -ne 0){throw 'Lifetime MSI transaction failed.'}
}
Transaction '/i' 'install'
try {
 $p=Start-Process "$app/oku_read.exe" -ArgumentList '--startup' -WorkingDirectory $app -WindowStyle Hidden -PassThru
 Start-Sleep -Seconds 3
 if($p.HasExited){throw "Real app exited: $($p.ExitCode)"}
 & $Probe --inspect $p.Id | Tee-Object "$ReportDirectory/direct-launch.log"
 if($LASTEXITCODE){throw 'Real direct launch token verification failed.'}
 'real_app_running_after_direct_start=true' | Add-Content "$ReportDirectory/direct-launch.log"
 Stop-Process -Id $p.Id
 $p.WaitForExit()
}finally{Transaction '/x' 'uninstall'}

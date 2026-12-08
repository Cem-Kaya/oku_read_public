# Parse/run harness functions with a fake process table. Never invokes msiexec.
$ErrorActionPreference='Stop'
$path=Join-Path $PSScriptRoot 'test_running_upgrade.ps1'
$tokens=$null;$errors=$null
$ast=[Management.Automation.Language.Parser]::ParseFile($path,[ref]$tokens,[ref]$errors)
if($errors.Count){throw 'Runner script does not parse.'}
$function=$ast.Find({param($n)$n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Processes'},$true)
Invoke-Expression $function.Extent.Text
$app='Z:\fixture\OkuRead'
function Get-CimInstance {
 [pscustomobject]@{ExecutablePath='Z:\fixture\OkuRead\oku_read.exe'}
 [pscustomobject]@{ExecutablePath='z:\FIXTURE\okuread\oku_read_worker.exe'}
 [pscustomobject]@{ExecutablePath='Z:\fixture\OkuRead-other\oku_read.exe'}
 [pscustomobject]@{ExecutablePath='Z:\developer\oku_read.exe'}
 [pscustomobject]@{ExecutablePath=$null}
}
$selected=@(Processes)
if($selected.Count -ne 2){throw 'Runner process filter widened its folder scope.'}
# Prove the guard rejects this host before touching fixture paths or msiexec.
$saved=$env:GITHUB_ACTIONS
try {
 $env:GITHUB_ACTIONS='false';$refused=$false
 try {& $path -Msi fixture -PreviousMsi fixture -PackageManifest fixture -ReportDirectory fixture -LaunchProbe fixture}catch {if($_ -match 'disposable GitHub Windows runner'){$refused=$true}else{throw}}
 if(-not $refused){throw 'Real-MSI harness host guard missing.'}
}finally{$env:GITHUB_ACTIONS=$saved}
# COM Execute returns a null pipeline item unless explicitly suppressed. Only
# the product-code string may reach the indexed ProductState property.
class RunnerRow { [string] StringData([int]$index){return '{00000000-0000-0000-0000-000000000001}'} }
class RunnerView { [object] Execute(){return $null} [object] Fetch(){return [RunnerRow]::new()} }
class RunnerDatabase { [object] OpenView([string]$query){return [RunnerView]::new()} }
class RunnerInstaller { [object] OpenDatabase([string]$path,[int]$mode){return [RunnerDatabase]::new()} }
$installer=[RunnerInstaller]::new()
$productFunction=$ast.Find({param($n)$n -is [Management.Automation.Language.FunctionDefinitionAst] -and $n.Name -eq 'Product-Code'},$true)
Invoke-Expression $productFunction.Extent.Text
$code=@(Product-Code 'fixture')
if($code.Count -ne 1 -or $code[0] -isnot [string]){throw 'Product-Code emitted extra COM pipeline values.'}
'runner script contracts: 4 passed'

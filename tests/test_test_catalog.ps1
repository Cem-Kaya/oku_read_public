$ErrorActionPreference='Stop'
. (Join-Path $PSScriptRoot '../tools/test_catalog.ps1')
function Fixture([string]$Name,[string[]]$Labels,[bool]$Disabled=$false) {
    [pscustomobject]@{name=$Name;properties=@([pscustomobject]@{name='LABELS';value=$Labels},[pscustomobject]@{name='DISABLED';value=$Disabled})}
}
function Refused($Value) {
    try { Assert-WindowFreeCatalog -Value $Value | Out-Null;return $false }catch { return $true }
}
$console=Fixture 'core' @('headless','window-free')
$native=Fixture 'prototype_review_paint' @('headless','window-test') $true
$result=Assert-WindowFreeCatalog -Value ([pscustomobject]@{tests=@($console,$native)})
if($result.window_free_tests.Count -ne 1 -or $result.other_fixtures_disabled -ne 1) { throw 'The positive catalogue control failed.' }
$bad=@(
    [pscustomobject]@{tests=@($console,(Fixture 'prototype_review_paint' @('headless','window-test')))},
    [pscustomobject]@{tests=@($console,(Fixture 'new_native_test' @('window-free')))},
    [pscustomobject]@{tests=@((Fixture 'core' @('window-free','window-test')))},
    [pscustomobject]@{tests=@((Fixture 'core' @('window-free') $true))},
    [pscustomobject]@{tests=@($native)}
)
foreach($value in $bad) { if(-not (Refused $value)) { throw 'An invalid or window-creating selection passed the negative control.' } }
Assert-WindowFreeCatalog -Value ([pscustomobject]@{tests=@($console,(Fixture 'prototype_review_paint' @('headless','window-test')))}) -AllowWindowTests | Out-Null
Write-Output '{"event":"test_catalog_negative_controls","passed":true,"negative_cases":5,"windows_created":false}'
. (Join-Path $PSScriptRoot '../tools/prototype/qualification.ps1')
$build='Z:\Projects\OkuRead\local-work-data\build\generated-qualification-fixture'
$passed=@{test_scope='window-methods';window_methods_isolated=$true;window_tests_authorized=$true;tests_executed_in_this_run=$true;exit_code=0;test_filter=$null;build_directory=$build}
Assert-NativeMethodEvidence -Qualification ([pscustomobject]$passed) -BuildDirectory $build
$changes=@(
    @{test_scope='window-free'},@{window_methods_isolated=$false},@{window_methods_isolated=$null},
    @{window_methods_isolated='true'},@{window_tests_authorized=$false},@{tests_executed_in_this_run=$false},
    @{exit_code=1},@{test_filter='prototype_review_paint'},@{build_directory=$build+'-different'}
)
foreach($change in $changes) {
    $invalid=$passed.Clone();foreach($key in $change.Keys) { $invalid[$key]=$change[$key] }
    $refused=$false;try { Assert-NativeMethodEvidence -Qualification ([pscustomobject]$invalid) -BuildDirectory $build }catch { $refused=$true }
    if(-not $refused) { throw 'An incomplete or unisolated native qualification passed the manual-trial gate.' }
}
Write-Output '{"event":"native_qualification_negative_controls","passed":true,"negative_cases":9,"windows_created":false}'
$controls=[pscustomobject]@{event='own_window';handle=123;kind=1;visible=$true;responsive=$true}
if(-not (Test-ManualStartupEvidence -Records @($controls) -WindowHandle 123)) { throw 'The tagged startup positive control failed.' }
if(Test-ManualStartupEvidence -Records @() -WindowHandle 123) { throw 'An empty observer log passed startup qualification.' }
foreach($invalid in @(
    [pscustomobject]@{event='own_window';handle=123;kind=0;visible=$true;responsive=$true},
    [pscustomobject]@{event='own_window';handle=123;kind=1;visible=$false;responsive=$true},
    [pscustomobject]@{event='own_window';handle=123;kind=1;visible=$true;responsive=$false},
    [pscustomobject]@{event='own_window';handle=456;kind=1;visible=$true;responsive=$true}
)) { if(Test-ManualStartupEvidence -Records @($invalid) -WindowHandle 123) { throw 'An error dialog, hidden/unresponsive controls or wrong HWND passed startup qualification.' } }
Write-Output '{"event":"manual_startup_negative_controls","passed":true,"negative_cases":5,"windows_created":false}'

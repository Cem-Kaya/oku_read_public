param([string]$Catalog,[switch]$AllowWindowTests)
$ErrorActionPreference='Stop'

function Assert-WindowFreeCatalog {
    param([Parameter(Mandatory=$true)]$Value,[switch]$AllowWindowTests,[switch]$AllowIsolatedUiTests)
    if($AllowWindowTests -and $AllowIsolatedUiTests) { throw 'Choose one window test scope.' }
    # Audited console/file-only entry points from tools/test_catalog.json.
    # Adding a label is not sufficient to put another executable into the
    # owner's background test selection.
    $specPath=Join-Path $PSScriptRoot 'test_catalog.json'
    $spec=Get-Content -LiteralPath $specPath -Raw | ConvertFrom-Json
    $allowed=@($spec.windows_window_free)
    $privateCases=@($spec.windows_isolated_ui_scenarios | ForEach-Object { 'native_runtime_'+$_ })
    $selected=@();$isolated=@();$disabled=0
    foreach($test in $Value.tests) {
        $labels=@(($test.properties | Where-Object name -eq 'LABELS').value)
        $off=($test.properties | Where-Object name -eq 'DISABLED').value
        if($labels -contains 'window-free') {
            if($test.name -cnotin $allowed -or $off -or $labels -contains 'window-test' -or $labels -contains 'isolated-ui' -or $test.name -cin $selected) { throw ('Unaudited or conflicting window-free test: '+$test.name) }
            $selected+=$test.name
        } elseif($AllowIsolatedUiTests -and -not $off -and $labels -contains 'isolated-ui' -and $labels -contains 'window-test') {
            if($test.name -cnotin $privateCases -or $labels -cnotcontains 'headless' -or $test.name -in $isolated) {
                throw ('Unaudited or conflicting isolated UI test: '+$test.name)
            }
            $isolated+=$test.name
        } elseif(-not $AllowWindowTests -and -not $off) { throw ('Window-creating fixture is enabled without a reservation: '+$test.name) }
        elseif($off) { $disabled++ }
    }
    if($selected.Count -eq 0) { throw 'The catalogue has no audited window-free tests.' }
    [pscustomobject]@{window_free_tests=$selected;isolated_ui_tests=$isolated;other_fixtures_disabled=$disabled;window_tests_authorized=[bool]$AllowWindowTests}
}

if($MyInvocation.InvocationName -ne '.') {
    if(-not $Catalog) { throw 'Provide the CTest JSON catalogue to validate before running tests.' }
    Assert-WindowFreeCatalog -Value (Get-Content -LiteralPath $Catalog -Raw | ConvertFrom-Json) -AllowWindowTests:$AllowWindowTests | ConvertTo-Json -Depth 3
}

param([string]$Catalog,[switch]$AllowWindowTests)
$ErrorActionPreference='Stop'

function Assert-WindowFreeCatalog {
    param([Parameter(Mandatory=$true)]$Value,[switch]$AllowWindowTests,[switch]$AllowIsolatedUiTests)
    if($AllowWindowTests -and $AllowIsolatedUiTests) { throw 'Choose one window test scope.' }
    # Audited console/file-only entry points. Adding a label is not sufficient
    # to put another executable into the owner's background test selection.
    $allowed=@('core','independence_guard','independence_negative_fixtures','prototype_ocr_codegen','prototype_binary_independence','prototype_native_snapshot_decode','prototype_native_workflow','prototype_file_image_decode')
    $allowed+='native_snapshot_wire','native_capture_exposure','native_process_transport'
    $allowed+='prototype_recognition_words','native_drawing_plan','native_reading_blocks','native_control_placement'
    $allowed+='verified_asset_files','prototype_native_snapshot_decoder_self_test','native_snapshot_decoder_unit','native_snapshot_decoder_differential','native_snapshot_decoder_malformed','native_snapshot_decoder_resident'
    # Review each scenario for generated fixtures, private settings, no capture
    # and no real input. The runner also checks the exact command and resources.
    $privateCases=@(
        'snapshot','document','close_paths','hotkey_toggle','refresh_timeout','pause_ready',
        'auto_retained','auto_stops','settings_persist','settings_shortcuts','settings_screenshots',
        'preparation_lifecycle','preparation_cancel','virtual_desktop_manual','theme_contrast','reflow_225'
    ) | ForEach-Object { 'native_runtime_'+$_ }
    $selected=@();$isolated=@();$disabled=0
    foreach($test in $Value.tests) {
        $labels=@(($test.properties | Where-Object name -eq 'LABELS').value)
        $off=($test.properties | Where-Object name -eq 'DISABLED').value
        if($labels -contains 'window-free') {
            if($test.name -notin $allowed -or $off -or $labels -contains 'window-test' -or $labels -contains 'isolated-ui') { throw ('Unaudited or conflicting window-free test: '+$test.name) }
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

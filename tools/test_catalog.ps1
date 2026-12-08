param([string]$Catalog,[switch]$AllowWindowTests)
$ErrorActionPreference='Stop'

function Assert-WindowFreeCatalog {
    param([Parameter(Mandatory=$true)]$Value,[switch]$AllowWindowTests)
    # Audited console/file-only entry points. Adding a label is not sufficient
    # to put another executable into the owner's background test selection.
    $allowed=@('core','independence_guard','independence_negative_fixtures','probe_binary_independence','prototype_binary_independence','prototype_text_readback_contract','prototype_lifecycle_log_sharing','prototype_native_snapshot_decode','prototype_reading_hold','prototype_native_workflow','prototype_file_image_decode','test_catalog_negative_fixtures')
    $allowed+='native_snapshot_wire','native_capture_exposure','native_toolbar_policy','native_startup_policy','native_icon_resources'
    $allowed+='model_residency','installed_paths_development','installed_paths_installed','msi_offline_core'
    $allowed+='prototype_ocr_codegen','prototype_recognition_words','proposal_bound','upright_refit','native_precision','rerender_fit','ink_cover'
    $allowed+='native_process_transport','msi_closing_contract','msi_progress_contract','msi_runner_contract'
    $allowed+='native_block_visual','native_warp_visual','native_projection_identity','native_drawing_plan','native_retained_overlay','native_reading_blocks','native_horizontal_reading'
    $allowed+='verified_asset_files','prototype_native_snapshot_decoder_self_test','native_snapshot_decoder_unit','native_snapshot_decoder_differential','native_snapshot_decoder_malformed','native_snapshot_decoder_resident'
    $selected=@();$disabled=0
    foreach($test in $Value.tests) {
        $labels=@(($test.properties | Where-Object name -eq 'LABELS').value)
        $off=($test.properties | Where-Object name -eq 'DISABLED').value
        if($labels -contains 'window-free') {
            if($test.name -notin $allowed -or $off -or $labels -contains 'window-test') { throw ('Unaudited or conflicting window-free test: '+$test.name) }
            $selected+=$test.name
        } elseif(-not $AllowWindowTests -and -not $off) { throw ('Window-creating fixture is enabled without a reservation: '+$test.name) }
        elseif($off) { $disabled++ }
    }
    if($selected.Count -eq 0) { throw 'The catalogue has no audited window-free tests.' }
    [pscustomobject]@{window_free_tests=$selected;other_fixtures_disabled=$disabled;window_tests_authorized=[bool]$AllowWindowTests}
}

if($MyInvocation.InvocationName -ne '.') {
    if(-not $Catalog) { throw 'Provide the CTest JSON catalogue to validate before running tests.' }
    Assert-WindowFreeCatalog -Value (Get-Content -LiteralPath $Catalog -Raw | ConvertFrom-Json) -AllowWindowTests:$AllowWindowTests | ConvertTo-Json -Depth 3
}

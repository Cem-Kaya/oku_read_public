# Shared, window-free evidence gate. A historical headless pass that created
# HWNDs on the owner's desktop cannot authorize a normal application trial.
function Assert-NativeMethodEvidence {
    param([Parameter(Mandatory=$true)]$Qualification,[Parameter(Mandatory=$true)][string]$BuildDirectory)
    $isolated=$Qualification.window_methods_isolated -is [bool] -and $Qualification.window_methods_isolated
    $authorized=$Qualification.window_tests_authorized -is [bool] -and $Qualification.window_tests_authorized
    $executed=$Qualification.tests_executed_in_this_run -is [bool] -and $Qualification.tests_executed_in_this_run
    if($Qualification.test_scope -ne 'window-methods' -or -not $isolated -or -not $authorized -or -not $executed -or $Qualification.exit_code -ne 0 -or $Qualification.test_filter -or $Qualification.build_directory -ne $BuildDirectory) {
        throw 'A passing, complete native method run inside the private-desktop host for this exact build is required. Input-desktop, filtered, window-free-only or older evidence is insufficient.'
    }
}

function Test-ManualStartupEvidence {
    param([Parameter(Mandatory=$true)][AllowEmptyCollection()][object[]]$Records,[Parameter(Mandatory=$true)][long]$WindowHandle)
    foreach($record in $Records) {
        if($record.event -eq 'own_window' -and $record.handle -eq $WindowHandle -and $record.kind -eq 1 -and $record.visible -eq $true -and $record.responsive -eq $true) { return $true }
    }
    return $false
}

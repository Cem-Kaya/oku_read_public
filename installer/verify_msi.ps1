# Read-only MSI database validation. Never installs or executes a custom action.
param([Parameter(Mandatory)][string]$Msi,[Parameter(Mandatory)][string]$Report,[Parameter(Mandatory)][string]$Version,
      [Nullable[bool]]$ExpectedDirectML,[ValidateSet('x64','arm64')][string]$Arch='x64')
$ErrorActionPreference='Stop'
$installer=New-Object -ComObject WindowsInstaller.Installer
$database=$installer.OpenDatabase([IO.Path]::GetFullPath($Msi),0)
function Read-Rows([string]$Query,[int]$Columns){
    $view=$database.OpenView($Query);[void]$view.Execute()
    try { while($row=$view.Fetch()){ $values=@();for($i=1;$i -le $Columns;$i++){$values+=,$row.StringData($i)}; ,$values } }
    finally {[void]$view.Close()}
}
$script:checks=0
function Check([bool]$Value,[string]$Message){$script:checks++;if(-not $Value){throw $Message}}
$platform = ($database.SummaryInformation(0).Property(7) -split ';')[0]
Check ($platform -eq $Arch) "MSI platform $platform differs from expected $Arch"
$actions=@{};foreach($row in (Read-Rows 'SELECT `Action`,`Type`,`Source`,`Target` FROM `CustomAction`' 4)){$actions[$row[0]]=$row}
foreach($name in 'CloseOkuRead','LaunchOkuRead','ScheduleModels','RollbackModels','InstallModels','CommitModels','RemoveModels'){
    Check ($actions.ContainsKey($name)) ('Missing action '+$name)
    Check ($actions[$name][2] -eq 'SetupActions' -and $actions[$name][3] -eq $name) ('Wrong entry '+$name)
    Check (([int]$actions[$name][1] -band 1) -eq 1) ('Action is not a native DLL '+$name)
}
foreach($name in 'RollbackModels','InstallModels','CommitModels','RemoveModels'){
    $kind=[int]$actions[$name][1]
    Check (($kind -band 1024) -ne 0 -and ($kind -band 2048) -eq 0) ('Action must be deferred and impersonated '+$name)
}
Check (([int]$actions.RollbackModels[1] -band 256) -ne 0) 'Rollback action missing rollback flag'
foreach($name in 'CommitModels','RemoveModels'){Check (([int]$actions[$name][1] -band 512) -ne 0) ('Commit flag missing '+$name)}
$sequence=@{};foreach($row in (Read-Rows 'SELECT `Action`,`Condition`,`Sequence` FROM `InstallExecuteSequence`' 3)){$sequence[$row[0]]=$row}
Check ([int]$sequence.InstallFiles[2] -lt [int]$sequence.RollbackModels[2]) 'Rollback registration precedes helper installation'
Check ([int]$sequence.RollbackModels[2] -lt [int]$sequence.InstallModels[2]) 'Rollback must be registered before model writes'
Check ([int]$sequence.InstallModels[2] -lt [int]$sequence.CommitModels[2]) 'Commit scheduled before model preparation'
Check ([int]$sequence.CostFinalize[2] -lt [int]$sequence.ScheduleModels[2]) 'Model folders scheduled before costing'
foreach($name in 'ScheduleModels','RollbackModels','InstallModels','CommitModels','RemoveModels'){
    Check ($sequence[$name][1].Contains('NOT UPGRADINGPRODUCTCODE')) ('Old-version removal can affect replacement models '+$name)
}
Check ($sequence.RemoveModels[1].Contains('REMOVE ~= "ALL"')) 'Model removal is not restricted to uninstall'
$admin=@(Read-Rows 'SELECT `Action` FROM `AdminExecuteSequence`' 1)
Check (-not @($admin | Where-Object {$_[0] -in 'InstallModels','RemoveModels','ScheduleModels'}).Count) 'Administrative extraction runs model actions'
$files=@(Read-Rows 'SELECT `FileName`,`FileSize` FROM `File`' 2)
Check (-not @($files | Where-Object {$_[0] -match '\.(plan|png|bmp|jpg)$'}).Count) 'MSI bundles plans or images'
Check (@($files | Where-Object {$_[0] -match 'oku_read_setup_gpu\.exe$'}).Count -eq 1) 'GPU preparation helper missing'
# Inspect the final database independently of staging. A builder must be
# installed under runtime by the default feature even on a different GPU.
$runtime=@(Read-Rows 'SELECT `Directory`,`Directory_Parent`,`DefaultDir` FROM `Directory`' 3 | Where-Object {
    $_[1] -eq 'INSTALLFOLDER' -and $_[2] -match '(^|\|)runtime$'
})
Check ($runtime.Count -eq 1) 'Runtime directory missing'
$payloadComponents=@(Read-Rows 'SELECT `Feature_`,`Component_` FROM `FeatureComponents`' 2 | Where-Object {
    $_[0] -eq 'OkuReadProduct'
} | ForEach-Object { $_[1] })
$runtimeComponents=@(Read-Rows 'SELECT `Component`,`Directory_` FROM `Component`' 2 | Where-Object {
    $_[1] -eq $runtime[0][0] -and $_[0] -in $payloadComponents
} | ForEach-Object { $_[0] })
$runtimeFiles=@(Read-Rows 'SELECT `FileName`,`FileSize`,`Component_` FROM `File`' 3 | Where-Object {
    $_[2] -in $runtimeComponents -and [long]$_[1] -gt 0
} | ForEach-Object { ($_[0] -split '\|')[-1] })
if ($Arch -eq 'x64') {
foreach($target in 'ptx','sm75','sm86','sm89','sm120'){
    $builder="nvinfer_builder_resource_${target}_11.dll"
    Check (@($runtimeFiles | Where-Object { $_ -eq $builder }).Count -eq 1) ("Missing or duplicate TensorRT builder in runtime: "+$builder)
}
}
# Verify target directories, sizes and unconditional default-feature membership.
$hybrid = @($files | Where-Object {$_[0] -match '(^|\|)oku_read_directml_worker\.exe$'}).Count -gt 0
if ($null -ne $ExpectedDirectML) { Check ($hybrid -eq $ExpectedDirectML) 'DirectML worker differs from the qualified package' }
. (Join-Path $PSScriptRoot 'directml_payload.ps1')
$assets = Get-MsiAssets $hybrid $Arch
if ($Arch -eq 'x64') { Add-NvrtcAssets $assets @($runtimeFiles | ForEach-Object { 'runtime/' + $_ }) }
$directories=@{}
foreach ($row in (Read-Rows 'SELECT `Directory`,`Directory_Parent`,`DefaultDir` FROM `Directory`' 3)) { $directories[$row[0]]=$row }
$componentFolders=@{}
foreach ($row in (Read-Rows 'SELECT `Component`,`Directory_`,`Condition`,`Attributes` FROM `Component`' 4)) {
    if ($row[0] -in $payloadComponents -and !$row[2] -and ([int]$row[3] -band 256)) { $componentFolders[$row[0]]=$row[1] }
}
foreach ($row in (Read-Rows 'SELECT `FileName`,`FileSize`,`Component_` FROM `File`' 3)) {
    $path = ($row[0] -split '\|')[-1]
    $folder=$componentFolders[$row[2]]
    for ($depth=0; $folder -ne 'INSTALLFOLDER'; $depth++) {
        Check ($depth -lt 8 -and $folder -and $directories.ContainsKey($folder)) ('Wrong asset directory or feature for '+$path)
        $dir=$directories[$folder]
        $path=(($dir[2] -split '\|')[-1])+'/'+$path
        $folder=$dir[1]
    }
    Check ($assets.ContainsKey($path) -and [long]$row[1] -gt 0) ('Unexpected or duplicate asset '+$path)
    if ($assets[$path].bytes) { Check ([long]$row[1] -eq $assets[$path].bytes) ('Wrong size for '+$path) }
    $assets.Remove($path)
}
Check ($assets.Count -eq 0) ('Missing assets '+($assets.Keys -join ', '))
# Windows Installer keeps an installed file whose version is equal or newer, so
# a stale numeric VERSIONINFO silently leaves old binaries after an upgrade.
$fileVersions=@(Read-Rows 'SELECT `FileName`,`Version` FROM `File`' 2)
$programs=@('oku_read.exe','oku_read_worker.exe','oku_read_document.exe','oku_read_snapshot_decoder.exe','oku_read_setup_gpu.exe')
if ($hybrid) { $programs+='oku_read_directml_worker.exe','oku_read_cpu_worker.exe' }
if ($hybrid -and $Arch -eq 'x64') { $programs+='oku_read_vulkan_worker.exe' }
foreach($name in $programs){
    $match=@($fileVersions | Where-Object {$_[0] -match ('(^|\|)'+[regex]::Escape($name)+'$')})
    Check ($match.Count -eq 1 -and $match[0][1] -eq ($Version+'.0')) ('Binary version differs from the release, so upgrades would keep the old file: '+$name)
}
$properties=@{};foreach($row in (Read-Rows 'SELECT `Property`,`Value` FROM `Property`' 2)){$properties[$row[0]]=$row[1]}
Check (-not $properties.ContainsKey('ALLUSERS') -or $properties.ALLUSERS -eq '') 'Package is not strictly per-user'
Check ($properties.ProductName -eq 'OkuRead') 'Product name changed'
Check ($properties.ProductVersion -eq $Version) 'MSI version differs from its release tag'
Check ($properties.OKUREAD_PREPARE_GPU -eq '0') 'Default installation must not require a GPU or enabled NVIDIA display'
Check (-not $properties.ContainsKey('OKUREAD_EXTRA_MODELS') -or $properties.OKUREAD_EXTRA_MODELS -eq '') 'Extra models must preserve absent-property upgrade behavior'
Check ($properties.SecureCustomProperties.Split(';') -contains 'OKUREAD_EXTRA_MODELS') 'Extra models option must remain a secure public property'
Check ($properties.UpgradeCode -eq '{B59FF586-0C12-470F-9C49-3A16549DDE65}') 'UpgradeCode changed'
$shortcuts=@{};foreach($row in (Read-Rows 'SELECT `Shortcut`,`Name`,`Directory_`,`Component_`,`Target`,`Arguments`,`WkDir`,`Icon_`,`IconIndex` FROM `Shortcut`' 9)){$shortcuts[$row[0]]=$row}
Check ($shortcuts.Count -eq 2 -and $shortcuts.ContainsKey('OkuReadShortcut') -and $shortcuts.ContainsKey('OkuReadDesktopShortcut')) 'Start menu and desktop shortcuts are required'
foreach($id in 'OkuReadShortcut','OkuReadDesktopShortcut'){
    $shortcut=$shortcuts[$id]
    Check ($shortcut[1] -eq 'OkuRead') ('Unexpected release shortcut name '+$id)
    Check ([string]::IsNullOrEmpty($shortcut[5])) ('Release shortcut enables diagnostic or startup flags '+$id)
    Check ($shortcut[4] -eq '[INSTALLFOLDER]oku_read.exe' -and $shortcut[6] -eq 'INSTALLFOLDER') ('Shortcut target or working directory changed '+$id)
    Check ($shortcut[7] -eq 'OkuReadIcon.ico' -and $shortcut[8] -eq '0') ('Shortcut uses the wrong icon '+$id)
}
Check ($shortcuts.OkuReadShortcut[2] -eq 'OkuReadStartMenu' -and $shortcuts.OkuReadShortcut[3] -eq 'StartMenu') 'Start menu shortcut is in the wrong folder or component'
Check ($shortcuts.OkuReadDesktopShortcut[2] -eq 'DesktopFolder' -and $shortcuts.OkuReadDesktopShortcut[3] -eq 'DesktopShortcut') 'Desktop shortcut must use the current-user desktop'
$desktopComponent=@(Read-Rows 'SELECT `Directory_`,`KeyPath`,`Condition` FROM `Component` WHERE `Component` = ''DesktopShortcut''' 3)
Check ($desktopComponent.Count -eq 1 -and $desktopComponent[0][0] -eq 'DesktopFolder' -and [string]::IsNullOrEmpty($desktopComponent[0][2])) 'Desktop shortcut component is absent or conditional'
$registry=@{};foreach($row in (Read-Rows 'SELECT `Registry`,`Root`,`Key`,`Name`,`Component_` FROM `Registry`' 5)){$registry[$row[0]]=$row}
$desktopKey=$registry[$desktopComponent[0][1]]
Check ($null -ne $desktopKey -and $desktopKey[1] -eq '1' -and $desktopKey[2] -eq 'Software\OkuRead\Installer' -and $desktopKey[3] -eq 'DesktopShortcut' -and $desktopKey[4] -eq 'DesktopShortcut') 'Desktop shortcut needs its own HKCU component key'
$desktopFeature=@(Read-Rows 'SELECT `Feature_` FROM `FeatureComponents` WHERE `Component_` = ''DesktopShortcut''' 1)
Check ($desktopFeature.Count -eq 1 -and $desktopFeature[0][0] -eq 'OkuReadProduct') 'Desktop shortcut is not in the default product feature'
$desktopRemoval=@(Read-Rows 'SELECT `FileKey` FROM `RemoveFile` WHERE `DirProperty` = ''DesktopFolder''' 1)
Check ($desktopRemoval.Count -eq 0) 'Uninstall must remove our shortcut, not remove or clear the desktop folder'
Check ($properties.ARPPRODUCTICON -eq 'OkuReadIcon.ico') 'Installed apps entry uses the wrong icon'
$icons=@(Read-Rows 'SELECT `Name` FROM `Icon`' 1)
Check ($icons.Count -eq 1 -and $icons[0][0] -eq 'OkuReadIcon.ico') 'MSI icon resource missing'
$startup=@(Read-Rows 'SELECT `Root`,`Key`,`Name` FROM `Registry`' 3 | Where-Object {
    $_[0] -eq '1' -and $_[1] -eq 'Software\Microsoft\Windows\CurrentVersion\Run' -and $_[2] -eq 'OkuRead'
})
Check ($startup.Count -eq 0) 'Installer enables Windows startup without the user opting in'
Check ([int]$sequence.RemoveExistingProducts[2] -gt [int]$sequence.InstallExecute[2] -and [int]$sequence.RemoveExistingProducts[2] -lt [int]$sequence.InstallFinalize[2]) 'Upgrade removal must remain inside the completed replacement transaction'
$components=@(Read-Rows 'SELECT `Attributes`,`KeyPath` FROM `Component`' 2)
foreach($row in $components){Check (([int]$row[0] -band 4) -ne 0) 'Per-user component needs an HKCU key path'}
# Buffer the large embedded cabinets even on high-latency work drives.
$stream=[IO.BufferedStream]::new([IO.File]::OpenRead([IO.Path]::GetFullPath($Msi)),4MB)
try { $digest=(Get-FileHash -InputStream $stream -Algorithm SHA256).Hash.ToLowerInvariant() }
finally { $stream.Dispose() }
$result=[ordered]@{event='msi_structure';passed=$true;checks=$script:checks;msi=[IO.Path]::GetFullPath($Msi);sha256=$digest;file_count=$files.Count;start_menu_shortcut=$true;desktop_shortcut=$true;model_actions_executed=$false;msi_installed=$false;windows_created=$false}

Check ([int]$sequence.CostFinalize[2] -lt [int]$sequence.CloseOkuRead[2] -and [int]$sequence.CloseOkuRead[2] -lt [int]$sequence.InstallValidate[2]) 'Close must precede validation and payload mutation after folder costing'
Check ($sequence.CloseOkuRead[1] -eq 'NOT UPGRADINGPRODUCTCODE') 'Close runs once in the new transaction, including maintenance'
Check (([int]$actions.CloseOkuRead[1] -band 3072) -eq 0) 'Close must be immediate and impersonated'
Check ([int]$sequence.LaunchOkuRead[2] -gt [int]$sequence.InstallFinalize[2]) 'Launch must follow successful commit'
Check ($sequence.LaunchOkuRead[1].Contains('REMOVE') -and $sequence.LaunchOkuRead[1].Contains('UILevel < 5') -and $sequence.LaunchOkuRead[1].Contains('OKUREAD_WAS_RUNNING')) 'Launch condition matrix missing'
Check ($properties.OKUREAD_LAUNCH -eq $null -or $properties.OKUREAD_LAUNCH -eq '') 'Launch property must be absent by default'
Check ($properties.SecureCustomProperties.Split(';') -contains 'OKUREAD_LAUNCH') 'Launch option must be secure'
Check ($properties.WIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT -eq 'Start OkuRead' -and $properties.WIXUI_EXITDIALOGOPTIONALCHECKBOX -eq '1') 'Stock accessible launch checkbox missing'
Check ($properties.MSIRESTARTMANAGERCONTROL -eq 'Disable') 'Scoped process closing must replace Restart Manager'
$uiSequence=@(Read-Rows 'SELECT `Action` FROM `InstallUISequence`' 1)
Check (-not @($uiSequence | Where-Object {$_[0] -in 'CloseOkuRead','LaunchOkuRead'}).Count) 'No close/launch during the wizard or before success'
$events=@(Read-Rows 'SELECT `Dialog_`,`Control_`,`Event`,`Argument`,`Condition` FROM `ControlEvent`' 5)
Check (@($events | Where-Object {$_[0] -eq 'ExitDialog' -and $_[1] -eq 'Finish' -and $_[2] -eq 'DoAction' -and $_[3] -eq 'LaunchOkuRead' -and $_[4].Contains('REMOVE') -and $_[4].Contains('OKUREAD_LAUNCH')}).Count -eq 1) 'Launch must be attached only to successful Finish'
$expected=Get-Content -LiteralPath (Join-Path $PSScriptRoot 'progress_text.json') -Raw | ConvertFrom-Json -AsHashtable
$text=@{};foreach($row in (Read-Rows 'SELECT `Action`,`Description`,`Template` FROM `ActionText`' 3)){
 $text[$row[0]]=$row
 Check ($row[1] -notmatch '\[\d+\]') ('Raw description placeholder '+$row[0])
 Check ($row[2] -notmatch '\[\d+\]' -or ($row[0] -eq 'InstallModels' -and $row[2] -eq '[1]')) ('Raw template placeholder '+$row[0])
}
foreach($action in $expected.Keys){Check ($text.ContainsKey($action) -and $text[$action][1] -eq $expected[$action] -and [string]::IsNullOrEmpty($text[$action][2])) ('Plain status missing '+$action)}
$checkbox=@(Read-Rows 'SELECT `Text`,`Control_Next`,`Attributes` FROM `Control` WHERE `Dialog_` = ''ExitDialog'' AND `Control` = ''OptionalCheckBox''' 3)
Check ($checkbox.Count -eq 1 -and $checkbox[0][0] -eq '[WIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT]' -and $checkbox[0][1] -eq 'Finish' -and (([int]$checkbox[0][2] -band 2) -ne 0)) 'Stock checkbox must be enabled, named, and tab to Finish'
$uiRows=@{};$uiOrder=@{};foreach($row in (Read-Rows 'SELECT `Action`,`Condition`,`Sequence` FROM `InstallUISequence`' 3)){$uiRows[$row[0]]=$row[1];$uiOrder[$row[0]]=[int]$row[2]}
Check ($uiRows['SetWIXUI_EXITDIALOGOPTIONALCHECKBOX'].Contains('OKUREAD_LAUNCH') -and $actions.SetWIXUI_EXITDIALOGOPTIONALCHECKBOX[3] -eq '{}') 'Launch zero must uncheck the default'
Check ($uiRows['SetWIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT'].Contains('REMOVE') -and $actions.SetWIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT[3] -eq '{}') 'Uninstall must hide the stock launch checkbox'
$otherCheckboxes=@(Read-Rows 'SELECT `Dialog_` FROM `Control` WHERE `Control` = ''OptionalCheckBox''' 1)
Check ($otherCheckboxes.Count -eq 1 -and $otherCheckboxes[0][0] -eq 'ExitDialog') 'Failure/cancellation pages cannot offer launch'
Check ($uiOrder.SetWIXUI_EXITDIALOGOPTIONALCHECKBOXTEXT -gt $uiOrder.ExecuteAction) 'Hide launch on uninstall after maintenance selection and execution'
$result.checks=$script:checks
$result.directml=$hybrid
$result.cpu=$hybrid
$result.arch=$Arch
$result.vulkan=$hybrid -and $Arch -eq 'x64'
$result.tensorrt_rtx=$Arch -eq 'arm64'
$result | ConvertTo-Json | Set-Content -LiteralPath $Report -Encoding utf8

$result | ConvertTo-Json -Compress

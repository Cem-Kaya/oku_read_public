# Window-free checks for the release audit. No Windows Installer calls or binaries.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'directml_payload.ps1')

function New-TestManifest([bool]$Hybrid, [string]$Arch="x64") {
    $expected = Get-MsiAssets $Hybrid $Arch
    if ($Arch -eq "x64") {
    $expected['runtime/nvrtc64_130_0.dll'] = @{}
    $expected['runtime/nvrtc-builtins64_134.dll'] = @{}
    }
    $imports = @{}
    $payload = foreach ($path in $expected.Keys) {
        $pin = $expected[$path]
        if ($path -match '\.(exe|dll)$') { $imports[$path] = @('kernel32.dll') }
        @{path=$path; bytes=($pin.bytes ?? 1); sha256=($pin.sha256 ?? ('a' * 64))}
    }
    $manifest = @{arch=$Arch; imports=$imports; payload=$payload; bundled_model_weights=$Hybrid}
    if ($Hybrid) {
        $imports['oku_read_cpu_worker.exe'] = @('onnxruntime.dll')
        $imports['oku_read_directml_worker.exe'] = @('onnxruntime.dll','directml.dll')
        $imports['oku_read_vulkan_worker.exe'] = @('vulkan-1.dll','vcomp140.dll')
        $manifest += @{cpu=$true; directml=$true; vulkan=($Arch -eq "x64"); tensorrt_rtx=($Arch -eq "arm64")}
    }
    return $manifest | ConvertTo-Json -Depth 6 | ConvertFrom-Json
}

function Assert-Rejected($Package, [string]$Case) {
    try { Assert-DirectMLPayload $Package }
    catch { return }
    throw "Accepted invalid manifest for $Case"
}

Assert-DirectMLPayload (New-TestManifest $true 'arm64')
foreach ($name in 'runtime/nvrtc64_130_0.dll','runtime/tensorrt_rtx_1_8.dll','onnxruntime.dll','DirectML.dll') {
    $arm = New-TestManifest $true 'arm64'
    ($arm.payload | Where-Object path -eq $name).sha256 = '0' * 64
    Assert-Rejected $arm "changed ARM64 $name"
}
$arm = New-TestManifest $true 'arm64'
$arm.arch = 'x64'
Assert-Rejected $arm 'ARM64 payload marked x64'
Assert-DirectMLPayload (New-TestManifest $false)
Assert-DirectMLPayload (New-TestManifest $true)
foreach ($name in 'oku_read_cpu_worker.exe','oku_read_directml_worker.exe','oku_read_vulkan_worker.exe',
                  'oku_read_worker.exe','vcomp140.dll','licenses/ncnn-LICENSE.txt','models/ncnn/manifest.json',
                  'models/ncnn/det/medium/model.ncnn.param','models/ncnn/rec/medium/model.ncnn.bin',
                  'models/ncnn/rec/small/model.ncnn.bin','models/directml/det-tiny.onnx','models/rec/small/inference.onnx') {
    $package = New-TestManifest $true
    $package.payload = @($package.payload | Where-Object path -ne $name)
    Assert-Rejected $package "missing $name"
}
foreach ($name in 'models/ncnn/manifest.json','models/ncnn/det/medium/model.ncnn.bin',
                  'models/ncnn/rec/medium/model.ncnn.param','models/ncnn/det/tiny/model.ncnn.bin',
                  'models/directml/rec-small.onnx','models/rec/medium/dictionary.bin') {
    $package = New-TestManifest $true
    ($package.payload | Where-Object path -eq $name).sha256 = '0' * 64
    Assert-Rejected $package "changed $name"
}
foreach ($name in 'vulkan-1.dll','ncnn.dll','extra.lnk','models/ncnn/rec/tiny/model.ncnn.bin') {
    $package = New-TestManifest $true
    $package.payload += @{path=$name; bytes=1; sha256=('a' * 64)}
    Assert-Rejected $package "extra $name"
}
foreach ($name in 'oku_read_cpu_worker.exe','oku_read_directml_worker.exe','oku_read_vulkan_worker.exe') {
    $package = New-TestManifest $true
    $package.imports.$name += 'nvcuda.dll'
    Assert-Rejected $package "CUDA dependency in $name"
}
$package = New-TestManifest $false
$package.payload += @{path='oku_read_cpu_worker.exe'; bytes=1; sha256=('a' * 64)}
$package.imports | Add-Member -NotePropertyName 'oku_read_cpu_worker.exe' -NotePropertyValue @('onnxruntime.dll')
Assert-Rejected $package 'CPU worker in CUDA-only package'
'MSI payload audit tests passed.'

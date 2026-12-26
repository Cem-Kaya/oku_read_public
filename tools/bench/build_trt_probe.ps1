# Run in an x64 MSVC development shell. Creates local benchmark plans only.
[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Sdk,
    [Parameter(Mandatory)] [string] $Output,
    [string] $Models = ".work\models",
    [switch] $FixedRecognition
)
$ErrorActionPreference = "Stop"
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$sdkRoot = (Resolve-Path -LiteralPath $Sdk).Path
$modelsRoot = (Resolve-Path -LiteralPath $Models).Path
$pins = Get-Content -LiteralPath "$root\installer\setup_manifest.hpp" -Raw
foreach ($task in 'det','rec') {
    $leaf = "models/$task/medium/inference.onnx"
    $hash = (Get-FileHash "$modelsRoot\$task\medium\inference.onnx" -Algorithm SHA256).Hash
    if ($pins -notmatch ('L"' + [regex]::Escape($leaf) + '",L"[^"]+","' + $hash + '"')) {
        throw "Unrecognized Medium model for $task"
    }
}
if (-not $env:CUDA_PATH) { throw 'Set CUDA_PATH to a CUDA Toolkit installation.' }
$libs = if (Test-Path "$sdkRoot\lib\tensorrt_rtx_1_8.lib") {
    'tensorrt_rtx_1_8.lib','tensorrt_onnxparser_rtx_1_8.lib'
} else {
    'nvinfer_11.lib','nvonnxparser_11.lib'
}
$out = (New-Item -ItemType Directory -Path $Output).FullName
$previousPath = $env:PATH
Push-Location -LiteralPath $out
try {
    $env:PATH = "$sdkRoot\bin;$env:CUDA_PATH\bin\x64;$previousPath"
    & cl.exe /nologo /std:c++20 /EHsc /MD /O2 /DNDEBUG /utf-8 `
        "/I$sdkRoot\include" "/I$env:CUDA_PATH\include" "/I$root\src" "/I$root\include" `
        "$PSScriptRoot\trt_sdk_probe.cpp" /link "/LIBPATH:$sdkRoot\lib" `
        "/LIBPATH:$env:CUDA_PATH\lib\x64" cudart_static.lib $libs
    if ($LASTEXITCODE) { throw 'Probe compilation failed.' }
    $tasks = if ($FixedRecognition) { 'det','rec1','rec8' } else { 'det','rec' }
    foreach ($task in $tasks) {
        $model = $task.Substring(0,3)
        & "$out\trt_sdk_probe.exe" --build $task "$modelsRoot\$model\medium\inference.onnx" "$out\$task.plan"
        if ($LASTEXITCODE) { throw "Plan build failed for $task." }
    }
} finally {
    Pop-Location
    $env:PATH = $previousPath
}

# Shared by the read-only MSI and release audits. Use the staging pins, but
# independently require the complete shipping file set.
function Get-PinnedDirectMLAssets {
    $pins = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../tools/directml/payload.json') -Raw | ConvertFrom-Json -AsHashtable
    $assets = @{}
    foreach ($path in 'onnxruntime.dll','DirectML.dll','onnxruntime_providers_shared.dll',
                      'models/det/medium/inference.onnx','models/rec/medium/inference.onnx',
                      'models/directml/det.onnx','models/directml/rec.onnx','models/rec/medium/dictionary.bin',
                      'licenses/onnxruntime-LICENSE.txt','licenses/onnxruntime-ThirdPartyNotices.txt',
                      'licenses/DirectML-LICENSE.txt','licenses/DirectML-ThirdPartyNotices.txt') {
        $pin = $pins[$path]
        if ($pin.Count -ne 2 -or $pin[0] -le 0 -or $pin[1] -cnotmatch '^[a-f0-9]{64}$') { throw "Invalid DirectML pin for $path" }
        $assets[$path] = @{bytes=$pin[0]; sha256=$pin[1]}
    }
    if ($assets.Count -ne $pins.Count) { throw 'Unexpected DirectML staging assets.' }
    return $assets
}

function Get-MsiAssets([bool]$Hybrid) {
    $pins = Get-PinnedDirectMLAssets
    $assets = @{'setup/dictionary.bin'=$pins['models/rec/medium/dictionary.bin']}
    foreach ($path in 'oku_read.exe','oku_read_worker.exe','oku_read_setup_gpu.exe',
                      'oku_read_document.exe','oku_read_snapshot_decoder.exe',
                      'msvcp140.dll','msvcp140_atomic_wait.dll','vcruntime140.dll','vcruntime140_1.dll',
                      'licenses/OkuFlow-LICENSE.txt','licenses/NVAPI-LICENSE.txt','licenses/NOTICE.txt',
                      'licenses/Visual-Cpp-LICENSE.rtf','licenses/Medium-model-LICENSE.txt',
                      'licenses/CUDA-LICENSE.txt','licenses/TensorRT-11.4-LICENSE.html',
                      'runtime/nvinfer_11.dll','runtime/nvonnxparser_11.dll') {
        $assets[$path] = @{}
    }
    $presets = Get-Content -LiteralPath (Join-Path $PSScriptRoot '../CMakePresets.json') -Raw | ConvertFrom-Json
    $release = $presets.configurePresets | Where-Object { $_.name -eq 'msvc-cuda-release' }
    $assets['runtime/nvinfer_builder_resource_ptx_11.dll'] = @{}
    foreach ($arch in $release.cacheVariables.CMAKE_CUDA_ARCHITECTURES.Split(';')) {
        if ($arch -match '^([0-9]+)-real$') {
            $assets["runtime/nvinfer_builder_resource_sm$($Matches[1])_11.dll"] = @{}
        }
    }
    if (!$Hybrid) { return $assets }
    $assets += $pins
    foreach ($path in 'oku_read_cpu_worker.exe','oku_read_directml_worker.exe','oku_read_vulkan_worker.exe',
                      'msvcp140_1.dll','vcomp140.dll','licenses/ncnn-LICENSE.txt') {
        $assets[$path] = @{}
    }
    $text = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'ncnn-manifest.json')).Replace("`r`n","`n")
    $bytes = [Text.Encoding]::UTF8.GetBytes($text)
    $sha = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($bytes)).ToLowerInvariant()
    $assets['models/ncnn/manifest.json'] = @{bytes=$bytes.Length; sha256=$sha}
    $models = $text | ConvertFrom-Json -AsHashtable
    foreach ($task in 'det/medium','rec/medium') {
        $model = $models[$task]
        foreach ($kind in 'param','bin') {
            $size = $model[$kind+'_bytes']
            $sha = $model[$kind+'_sha256']
            if ($model.fp16_weights -ne $false -or $size -le 0 -or $sha -cnotmatch '^[a-f0-9]{64}$') {
                throw "Invalid ncnn pin for $task $kind"
            }
            $assets["models/ncnn/$task/model.ncnn.$kind"] = @{bytes=$size; sha256=$sha}
        }
    }
    return $assets
}

# NVRTC filenames carry the selected toolkit version.
function Add-NvrtcAssets($Assets, $Paths) {
    foreach ($prefix in 'nvrtc64','nvrtc-builtins64') {
        $names = @($Paths | Where-Object { $_ -match "^runtime/${prefix}_[0-9_]+\.dll$" })
        if (!$names.Count) { throw "Missing $prefix runtime." }
        foreach ($name in $names) { $Assets[$name] = @{} }
    }
}

function Assert-DirectMLPayload($Package) {
    if ($Package.arch -cne 'x64') { throw 'Expected the x64 MSI payload.' }
    if ($null -ne $Package.directml -and $Package.directml -isnot [bool]) { throw 'Invalid DirectML package marker.' }
    $hybrid = $Package.directml -eq $true
    if ($Package.bundled_model_weights -isnot [bool] -or $Package.bundled_model_weights -ne $hybrid) { throw 'Unexpected bundled model policy.' }
    foreach ($marker in 'cpu','vulkan') {
        if (($null -ne $Package.$marker -and $Package.$marker -isnot [bool]) -or (($Package.$marker -eq $true) -ne $hybrid)) {
            throw "Invalid $marker package marker."
        }
    }
    $expected = Get-MsiAssets $hybrid
    Add-NvrtcAssets $expected $Package.payload.path
    $payload = @{}
    foreach ($entry in $Package.payload) {
        $path = $entry.path
        if ($payload.ContainsKey($path)) { throw "Duplicate package file $path" }
        $payload[$path] = $entry
        if (!$expected.ContainsKey($path)) {
            throw "Unexpected package asset $path"
        }
        if ($path -match '\.(exe|dll)$') {
            $dependencies = $Package.imports.$path
            if (!$dependencies) { throw "Missing imports in $path" }
            if ($path -eq 'oku_read_directml_worker.exe' -and
                ('onnxruntime.dll' -notin $dependencies -or 'directml.dll' -notin $dependencies)) {
                throw 'Missing ONNX Runtime or DirectML worker import.'
            }
            $cpu = $path -eq 'oku_read_cpu_worker.exe'
            $vulkan = $path -eq 'oku_read_vulkan_worker.exe'
            if ($cpu -and 'onnxruntime.dll' -notin $dependencies) { throw 'Missing CPU ONNX Runtime import.' }
            if ($vulkan -and 'vulkan-1.dll' -notin $dependencies) { throw 'Missing system Vulkan import.' }
            $directml = $hybrid -and $path -in 'oku_read_directml_worker.exe','DirectML.dll','onnxruntime.dll','onnxruntime_providers_shared.dll'
            if ($path -notmatch '^runtime/' -and $path -notin 'oku_read_worker.exe','oku_read_setup_gpu.exe' -and
                $dependencies -match '^(nvcuda|cudart|nvrtc|nvinfer|nvonnxparser|cublas|cudnn|nvjitlink)') {
                throw "Unexpected CUDA imports in $path"
            }
            foreach ($dep in $dependencies) {
                if ($cpu -and $dep -eq 'onnxruntime.dll') { continue }
                if ($vulkan -and $dep -in 'vulkan-1.dll','vcomp140.dll') { continue }
                if ($dep -match '(qt6|python|^(vulkan-|ncnn|vcomp|libomp|libiomp))' -or
                    ($dep -match '^(onnxruntime|directml)' -and (!$directml -or $dep -notin 'onnxruntime.dll','onnxruntime_providers_shared.dll','DirectML.dll'))) {
                    throw "Unexpected dependency $dep in $path"
                }
            }
        }
    }
    foreach ($path in $expected.Keys) {
        $entry = $payload[$path]
        $pin = $expected[$path]
        if (!$entry -or $entry.bytes -le 0 -or $entry.sha256 -cnotmatch '^[a-f0-9]{64}$' -or
            ($pin.bytes -and ($entry.bytes -ne $pin.bytes -or $entry.sha256 -cne $pin.sha256))) {
            throw "Missing or unverified package asset $path"
        }
    }
}

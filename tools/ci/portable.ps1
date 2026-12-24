# Run once per target in a fresh vcvarsall environment after portable_inputs.py.
param([Parameter(Mandatory)][ValidateSet('x64', 'arm64')][string]$Arch)
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
if (!$env:OKUREAD_WORK_DIR -or $env:VSCMD_ARG_TGT_ARCH -ne $Arch) {
    throw "Set OKUREAD_WORK_DIR and initialize MSVC for $Arch."
}
$work = (Resolve-Path -LiteralPath $env:OKUREAD_WORK_DIR).Path.Replace('\', '/')
$env:PATH = "$work/venv/Scripts;$env:PATH"
$python = "$work/venv/Scripts/python.exe"
$sdk = if ($Arch -eq 'arm64') { "$work/deps/directml-arm64" } else { "$work/deps/directml" }
$build = "$work/build/$Arch"
& $python -B tools/directml/prepare.py --arch $Arch --sdk $sdk --models "$work/models"

$options = @(
    '-B', $build, "-DOKUREAD_WORK_DIR=$work", "-DPython3_EXECUTABLE=$python",
    '-DCMAKE_BUILD_TYPE=Release', '-DOKUREAD_BUILD_INSTALLER=OFF',
    '-DOKUREAD_ENABLE_CUDA=OFF', '-DOKUREAD_ENABLE_VULKAN=OFF', '-DOKUREAD_ENABLE_DIRECTML=ON',
    "-DOKUREAD_DIRECTML_SDK=$sdk", "-DOKUREAD_DIRECTML_MODELS=$work/models",
    "-DOKUREAD_GLSLC=$work/host/glslc.exe", "-DOKUREAD_SPIRV_CROSS=$work/host/spirv-cross.exe",
    "-DOKUREAD_DXC=$work/host/dxc.exe"
)
if ($Arch -eq 'x64') {
    cmake --preset msvc-directml @options -DOKUREAD_BUILD_TESTS=ON -DOKUREAD_INSTALLED_LAYOUT=OFF
    cmake --build $build --target oku_read_cpu_worker oku_read_cpu_kernel_tests oku_read_snapshot_decoder --parallel 4
    ctest --test-dir $build --show-only=json-v1 > "$build/catalog.json"
    & tools/test_catalog.ps1 -Catalog "$build/catalog.json"
    foreach ($test in 'cpu_ocr_kernels', 'cpu_worker_protocol', 'directml_model_staging') {
        ctest --test-dir $build -L '^window-free$' -R "^$test`$" --no-tests=error --output-on-failure --output-junit "$build/$test.xml"
        $report = [xml](Get-Content -LiteralPath "$build/$test.xml" -Raw)
        if ($report.testsuite.tests -ne '1' -or $report.testsuite.testcase.status -ne 'run') {
            throw "Required test did not run: $test"
        }
    }
    exit 0
}

cmake --preset msvc-arm64 @options -DOKUREAD_BUILD_TESTS=OFF -DOKUREAD_INSTALLED_LAYOUT=ON
cmake --build $build --target oku_read_shipping --parallel 4
& $python -B tools/directml/stage_models.py --arch arm64 --verify-only --output $build
$versionLine = Select-String -LiteralPath "$build/CMakeCache.txt" -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(\d+\.\d+\.\d+)$'
if (!$versionLine) { throw 'Missing three-part project version.' }
$version = $versionLine.Matches[0].Groups[1].Value
$out = "$work/portable"
& $python -B installer/build_portable.py --build $build --arch arm64 --crt "$work/crt" `
    --crt-license "$work/crt/LICENSE.RTF" --model-license "$work/models/MODEL_LICENSES.txt" `
    --version $version --output $out

# An artifact glob can succeed with just one matching file. Require the whole set.
$zip = "OkuRead-$version-arm64-portable.zip"
$manifest = Get-Content -LiteralPath "$out/portable-manifest.json" -Raw | ConvertFrom-Json
$sums = @(Get-Content -LiteralPath "$out/SHA256SUMS")
foreach ($file in $zip, 'portable-manifest.json') {
    $hash = (Get-FileHash -LiteralPath "$out/$file" -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($sums.Count -ne 2 -or $sums -cnotcontains "$hash  $file") { throw "Checksum mismatch for $file." }
    if ($file -eq $zip -and ($manifest.zip -cne $zip -or $manifest.zip_sha256 -cne $hash -or
            $manifest.zip_bytes -le 0 -or $manifest.zip_bytes -ne (Get-Item -LiteralPath "$out/$file").Length)) {
        throw 'Portable ZIP does not match the manifest.'
    }
}
Write-Output "Verified $zip SHA-256 $($manifest.zip_sha256)"

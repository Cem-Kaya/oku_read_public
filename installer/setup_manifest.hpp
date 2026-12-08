#pragma once
#include <array>
#include <cstdint>
#include <string_view>

namespace okuread::setup {
// Immutable Medium revisions. Setup is the only network-enabled executable.
struct Asset {
    std::wstring_view relative;
    std::wstring_view url;
    std::string_view sha256;
    std::uint64_t bytes;
};
inline constexpr std::array assets{
    Asset{L"models/det/medium/inference.onnx",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_det_onnx/resolve/61323801669c338b7891481ec7bac61ce31b576a/inference.onnx","eb13b44b25bb36f89528b68720af8a61d9cf381176107f465db1757b65d086e1",62032837},
    Asset{L"models/det/medium/inference.yml",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_det_onnx/resolve/61323801669c338b7891481ec7bac61ce31b576a/inference.yml","7298d5ead546584af2504d03355f881ac7a7bc0eb1e282d3e159277c1d0af871",886},
    Asset{L"models/det/medium/README.md",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_det_onnx/resolve/61323801669c338b7891481ec7bac61ce31b576a/README.md","3046e3aab0194a2291bb3941c93b980c2b3a938a24a5be88354968f6d6187ac8",16089},
    Asset{L"models/rec/medium/inference.onnx",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_rec_onnx/resolve/50c7eacafc52fa7bcf4194e8cd08e46f8558504b/inference.onnx","9c09abf0957f7968c7586464b7397b84ad2387a0497a351af40e9acc71b673ba",76554979},
    Asset{L"models/rec/medium/inference.yml",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_rec_onnx/resolve/50c7eacafc52fa7bcf4194e8cd08e46f8558504b/inference.yml","991b700facf5b50a7de193468207d5f4255b538dde0d312ae3b7c7a9b6873129",150580},
    Asset{L"models/rec/medium/README.md",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_medium_rec_onnx/resolve/50c7eacafc52fa7bcf4194e8cd08e46f8558504b/README.md","ebce8d28436623ecab4952e24935aed86b3f8ecaf8f8736b92d5544f60fae1e9",16587}
};
inline constexpr std::array optional_assets{
    Asset{L"models/det/tiny/inference.onnx",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_tiny_det_onnx/resolve/2ba1506c0380b8f0b03dd142459aac66d4421f6c/inference.onnx","193bab7a04fca699a6c82e6abb5b81bdb28177f0abd4062552b04908dafb19f8",1780590},
    Asset{L"models/det/tiny/inference.yml",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_tiny_det_onnx/resolve/2ba1506c0380b8f0b03dd142459aac66d4421f6c/inference.yml","3ac018be6f97499a08faa3bbdeb33640968d9307f6736d152902747a9f259593",883},
    Asset{L"models/rec/small/inference.onnx",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_small_rec_onnx/resolve/b8f84f0b80c529de40b4fbb3544b84fa7233a513/inference.onnx","5435fd747c9e0efe15a96d0b378d5bd157e9492ed8fd80edf08f30d02fa24634",21159378},
    Asset{L"models/rec/small/inference.yml",L"https://huggingface.co/PaddlePaddle/PP-OCRv6_small_rec_onnx/resolve/b8f84f0b80c529de40b4fbb3544b84fa7233a513/inference.yml","ab078671bb49f06228eadccd34f1bb501e157f7a047095ffb943ba81512c77d1",150579}
};
inline constexpr Asset dictionary{L"models/rec/medium/dictionary.bin",L"","81cd1b0b70ba51cf7e7706cb9835c2b781f22f6b647863d4cd31b2c389ee787a",131092};
inline constexpr std::string_view manifest_id="okuread-medium-20261103-v1";
}

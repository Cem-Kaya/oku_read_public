// GPU smoke test for the Linux CUDA build (WSL or native): the verified-cache
// leaf hash kernel (cuda/verified_ocr_hash.cu) must equal SHA-256 computed on
// the CPU for every 4096-byte leaf of generated data, including partial final
// leaves. Console only: no window, display, capture or input. Exits 77 (skip)
// when no CUDA device is available.
#include <okuread/ocr/artifacts.hpp>
#include <cuda_runtime.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace okuread::prototype::verified {
// Declared with the verified cache in src/prototype/verified_cache.hpp.
void hash_leaves(const void*, size_t, unsigned char*, cudaStream_t);
} // namespace okuread::prototype::verified

namespace {
int failures{};
void check(bool condition, const std::string& name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name.c_str());
        ++failures;
    }
}
bool cuda_ok(cudaError_t result, const char* operation) {
    if (result == cudaSuccess) return true;
    std::fprintf(stderr, "FAIL %s: %s\n", operation, cudaGetErrorString(result));
    ++failures;
    return false;
}
void le64(std::vector<std::byte>& message, std::uint64_t value) {
    for (int i = 0; i < 8; ++i) message.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFF));
}
// SHA256("OKULEAF1" || LE64(total) || LE64(leaf) || LE64(valid) || leaf bytes)
okuread::Digest cpu_leaf(std::span<const std::byte> data, std::size_t leaf) {
    const auto valid = std::min<std::size_t>(4096, data.size() - leaf * 4096);
    std::vector<std::byte> message;
    for (const char c : std::string_view("OKULEAF1")) message.push_back(static_cast<std::byte>(c));
    le64(message, data.size());
    le64(message, leaf);
    le64(message, valid);
    message.insert(message.end(), data.begin() + static_cast<std::ptrdiff_t>(leaf * 4096),
                   data.begin() + static_cast<std::ptrdiff_t>(leaf * 4096 + valid));
    return okuread::sha256(message);
}
} // namespace

int main() {
    int devices = 0;
    const auto counted = cudaGetDeviceCount(&devices);
    // Skip only when there is no device. A driver or runtime failure on a
    // machine that has one is a real failure.
    if (counted == cudaErrorNoDevice || (counted == cudaSuccess && devices == 0)) {
        std::printf("{\"event\":\"gpu_leaf_hash\",\"skipped\":\"no CUDA device\"}\n");
        return 77;
    }
    if (!cuda_ok(counted, "count CUDA devices")) return 1;
    cudaDeviceProp properties{};
    if (!cuda_ok(cudaGetDeviceProperties(&properties, 0), "device properties")) return 1;

    std::mt19937 rng(20261221);
    std::size_t leaves_checked = 0;
    for (const std::size_t size : {std::size_t{1}, std::size_t{31}, std::size_t{4095}, std::size_t{4096},
                                   std::size_t{4097}, std::size_t{65536 + 17}, std::size_t{3 * 1024 * 1024 + 5}}) {
        std::vector<std::byte> data(size);
        for (auto& b : data) b = static_cast<std::byte>(rng() & 0xFF);
        const auto leaves = (size + 4095) / 4096;
        void* input = nullptr;
        unsigned char* output = nullptr;
        if (!cuda_ok(cudaMalloc(&input, size), "allocate input") ||
            !cuda_ok(cudaMalloc(reinterpret_cast<void**>(&output), leaves * 32), "allocate output")) {
            cudaFree(input);
            return 1;
        }
        std::vector<unsigned char> gpu(leaves * 32);
        bool ran = cuda_ok(cudaMemcpy(input, data.data(), size, cudaMemcpyHostToDevice), "upload");
        if (ran) {
            okuread::prototype::verified::hash_leaves(input, size, output, nullptr);
            ran = cuda_ok(cudaGetLastError(), "launch") &&
                  cuda_ok(cudaMemcpy(gpu.data(), output, gpu.size(), cudaMemcpyDeviceToHost), "download");
        }
        cudaFree(input);
        cudaFree(output);
        if (!ran) break;
        for (std::size_t leaf = 0; leaf < leaves; ++leaf) {
            const auto expected = cpu_leaf(data, leaf);
            check(std::memcmp(gpu.data() + leaf * 32, expected.data(), 32) == 0,
                  "leaf " + std::to_string(leaf) + " of " + std::to_string(size) + " bytes");
            ++leaves_checked;
        }
    }
    std::printf("{\"event\":\"gpu_leaf_hash\",\"device\":\"%s\",\"compute\":\"%d.%d\",\"leaves\":%zu,\"passed\":%s}\n",
                properties.name, properties.major, properties.minor, leaves_checked, failures ? "false" : "true");
    return failures ? 1 : 0;
}

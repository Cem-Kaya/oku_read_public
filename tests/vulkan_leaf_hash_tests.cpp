// Vulkan compute smoke test for Linux (Omarchy or WSL): the verified-cache
// leaf hash shader (src/vulkan/shaders/verified_ocr_hash.comp) must equal
// SHA-256 computed on the CPU for every 4096-byte leaf of generated data,
// including partial final leaves, on every available Vulkan compute device
// (GPU and/or CPU software Vulkan). Console only: no window, display, capture
// or input. Exits 77 (skip) when no Vulkan device is available.
#include "context.hpp"
#include "verified_ocr_hash.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace {
int failures{};
void check(bool condition, const std::string& name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name.c_str());
        ++failures;
    }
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

void run_on_device(const okuread::vulkan::ContextOptions& options, const char* label) {
    okuread::vulkan::Context ctx(options);
    const auto& info = ctx.device_info();
    okuread::vulkan::VerifiedLeafHasher hasher(ctx);

    std::mt19937 rng(20261221);
    std::size_t leaves_checked = 0;
    for (const std::size_t size : {std::size_t{1}, std::size_t{31}, std::size_t{4095}, std::size_t{4096},
                                   std::size_t{4097}, std::size_t{65536 + 17}, std::size_t{3 * 1024 * 1024 + 5}}) {
        std::vector<std::byte> data(size);
        for (auto& b : data) b = static_cast<std::byte>(rng() & 0xFF);
        const auto leaves = (size + 4095) / 4096;
        const auto gpu = hasher.hash_leaves(data);
        check(gpu.size() == leaves * 32, std::string(label) + ": output length for " + std::to_string(size));
        if (gpu.size() != leaves * 32) continue;
        for (std::size_t leaf = 0; leaf < leaves; ++leaf) {
            const auto expected = cpu_leaf(data, leaf);
            check(std::memcmp(gpu.data() + leaf * 32, expected.data(), 32) == 0,
                  std::string(label) + ": leaf " + std::to_string(leaf) + " of " + std::to_string(size) + " bytes");
            ++leaves_checked;
        }
    }
    std::printf("{\"event\":\"vulkan_leaf_hash\",\"mode\":\"%s\",\"device\":\"%s\",\"api\":\"%u.%u.%u\",\"subgroup\":%u,"
                "\"f64\":%s,\"i64\":%s,\"i64_atomics\":%s,\"dma_buf\":%s,\"leaves\":%zu,\"passed\":%s}\n",
                label, info.name.c_str(),
                VK_API_VERSION_MAJOR(info.api_version), VK_API_VERSION_MINOR(info.api_version),
                VK_API_VERSION_PATCH(info.api_version), info.subgroup_size,
                info.shader_float64 ? "true" : "false", info.shader_int64 ? "true" : "false",
                info.buffer_int64_atomics ? "true" : "false", info.external_memory_dma_buf ? "true" : "false",
                leaves_checked, failures ? "false" : "true");
}
} // namespace

int main() {
    try {
        const auto devices = okuread::vulkan::Context::enumerate_devices();
        if (devices.empty()) {
            const char* req = std::getenv("OKUREAD_VULKAN_REQUIRE_EXECUTION");
            if (req && req[0] == '1') {
                std::fprintf(stderr, "FAIL vulkan_leaf_hash: OKUREAD_VULKAN_REQUIRE_EXECUTION=1 but no Vulkan device found\n");
                return 1;
            }
            std::printf("{\"event\":\"vulkan_leaf_hash\",\"skipped\":\"no Vulkan compute device\"}\n");
            return 77;
        }
        bool tested_any = false;
        const bool has_gpu = std::any_of(devices.begin(), devices.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
                   d.device_type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        });
        const bool has_cpu = std::any_of(devices.begin(), devices.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_CPU;
        });
        if (has_gpu) {
            run_on_device({okuread::vulkan::DevicePreference::gpu_only, {}}, "gpu");
            tested_any = true;
        }
        if (has_cpu) {
            run_on_device({okuread::vulkan::DevicePreference::cpu_only, {}}, "cpu");
            tested_any = true;
        }
        if (!tested_any) {
            run_on_device({okuread::vulkan::DevicePreference::prefer_gpu, {}}, "default");
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL vulkan_leaf_hash exception: %s\n", ex.what());
        return 1;
    }
    return failures ? 1 : 0;
}

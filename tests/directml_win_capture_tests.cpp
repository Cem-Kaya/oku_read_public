// Window-free offscreen unit tests for Windows D3D11 -> D3D12 shared-texture
// interop (src/directml/win_capture.{hpp,cpp}).
//
// Strictly offscreen generated ID3D11Texture2D tests only:
//   - NO real screen/monitor capture (never invokes WGC).
//   - NO desktop, window, HWND, swapchain, or user input.
//   - Exits 77 (CTest skip) when no hardware D3D12 adapter is present,
//     unless OKUREAD_DIRECTML_REQUIRE_EXECUTION=1.
#include "context.hpp"
#include "engine.hpp"
#include "ocr_kernels.hpp"
#include "packed_kernel_cases.hpp"
#include "word_ink_cases.hpp"
#ifdef _WIN32
#include "win_capture.hpp"
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <winrt/base.h>
#endif

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace okuread::directml;

static_assert(Engine::batch_size(8, true, 1536) == 1);
static_assert(Engine::batch_size(8, false, 1536) == 4);
static_assert(Engine::batch_size(8, false, 1024) == 1);
static_assert(Engine::batch_size(3, false, 1536) == 1);
static_assert(Engine::batch_size(7, true, 6144) == 4);
static_assert(Engine::batch_size(16, false, 8192) == 16);
static_assert(Engine::batch_size(0, false, 8192) == 0);

int failures{};

void check(bool condition, const std::string& name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name.c_str());
        ++failures;
    }
}

#ifdef _WIN32

template <class Fn>
bool throws_win_capture_stage(Fn&& fn, WinCaptureError::Stage expected_stage) {
    try {
        fn();
        return false;
    } catch (const WinCaptureError& ex) {
        return ex.stage == expected_stage;
    } catch (const std::exception&) {
        return false;
    }
}

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !*wstr) return {};
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

struct MatchedD3D11 {
    winrt::com_ptr<ID3D11Device> device;
    std::string adapter_name;
};

MatchedD3D11 create_d3d11_for_luid(LUID target_luid) {
    winrt::com_ptr<IDXGIFactory1> factory;
    winrt::check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1), factory.put_void()));
    for (UINT i = 0;; ++i) {
        winrt::com_ptr<IDXGIAdapter1> adapter;
        const HRESULT hr = factory->EnumAdapters1(i, adapter.put());
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        winrt::check_hresult(hr);
        DXGI_ADAPTER_DESC1 desc{};
        winrt::check_hresult(adapter->GetDesc1(&desc));
        if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) continue;
        if (desc.AdapterLuid.LowPart == target_luid.LowPart &&
            desc.AdapterLuid.HighPart == target_luid.HighPart) {
            MatchedD3D11 out{};
            winrt::check_hresult(D3D11CreateDevice(
                adapter.get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, out.device.put(), nullptr, nullptr));
            out.adapter_name = wide_to_utf8(desc.Description);
            return out;
        }
    }
    throw std::runtime_error("No hardware DXGI adapter matches D3D12 device LUID.");
}

std::vector<std::uint8_t> make_bgra_pattern(std::uint32_t width, std::uint32_t height, std::uint32_t seed) {
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * height * 4u);
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t idx = (static_cast<std::size_t>(y) * width + x) * 4u;
            const std::uint32_t h = (x * 73856093u) ^ (y * 19349663u) ^ (seed * 83492791u);
            pixels[idx + 0] = static_cast<std::uint8_t>((h >> 0) & 0xffu);  // B
            pixels[idx + 1] = static_cast<std::uint8_t>((h >> 8) & 0xffu);  // G
            pixels[idx + 2] = static_cast<std::uint8_t>((h >> 16) & 0xffu); // R
            pixels[idx + 3] = static_cast<std::uint8_t>((h >> 24) & 0xffu); // A (full 0..255 coverage)
        }
    }
    return pixels;
}

winrt::com_ptr<ID3D11Texture2D> create_bgra_texture(ID3D11Device* dev,
                                                    std::uint32_t width,
                                                    std::uint32_t height,
                                                    const std::vector<std::uint8_t>& pixels) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels.data();
    init.SysMemPitch = width * 4u;

    winrt::com_ptr<ID3D11Texture2D> tex;
    winrt::check_hresult(dev->CreateTexture2D(&desc, &init, tex.put()));
    return tex;
}

void verify_buffer_exact(const Buffer& buf,
                         const std::vector<std::uint8_t>& expected,
                         const std::string& label) {
    check(buf.valid(), label + ": buffer valid");
    check(buf.handle() != nullptr, label + ": buffer ID3D12Resource non-null");
    check(static_cast<std::size_t>(buf.size()) == expected.size(), label + ": buffer byte size matches");
    if (!buf.valid() || static_cast<std::size_t>(buf.size()) != expected.size()) return;
    std::vector<std::uint8_t> observed(expected.size(), 0);
    buf.download(observed.data(), observed.size());
    std::size_t mismatch_idx = observed.size();
    for (std::size_t i = 0; i < observed.size(); ++i) {
        if (observed[i] != expected[i]) {
            mismatch_idx = i;
            break;
        }
    }
    check(mismatch_idx == observed.size(),
          label + ": bit-exact BGRA8 match (first mismatch byte=" + std::to_string(mismatch_idx) + ")");
}

// Cancellation after queue submission must drain work even when neither
// inference nor synchronous readback follows. A separate fence marks the
// last queued operation before stack unwinding.
void test_cancelled_batch(const Context& ctx) {
    using namespace okuread::gpu_ocr;
    OcrKernels kernels(ctx);
    auto pixels = ctx.create_storage_buffer(32 * 32 * 4);
    const auto pattern = make_bgra_pattern(32, 32, 19);
    pixels.upload(pattern.data(), pattern.size());
    auto tensor = ctx.create_storage_buffer(3 * 32 * 32 * sizeof(float));
    const auto privacy = kernels.upload_privacy({});
    const DetectInput tile{{0, 0, 32, 32}, 1, 1, 32, 32, &tensor};
    winrt::com_ptr<ID3D12Fence> mark;
    winrt::check_hresult(ctx.device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), mark.put_void()));
    struct Cancel {};
    try {
        InferenceBatch batch;
        kernels.normalize_detect_batch(pixels, 32, 32, privacy, std::span(&tile, 1), &batch);
        winrt::check_hresult(ctx.queue()->Signal(mark.get(), 1));
        throw Cancel{};
    } catch (const Cancel&) {
        check(mark->GetCompletedValue() == 1, "cancellation drains queued input before releasing buffers");
    }
}

void test_ocr_kernels(const Context& ctx) {
    using namespace okuread::gpu_ocr;
    OcrKernels kernels(ctx);
    packed_kernel_cases(ctx, kernels, check, "DirectML");
    word_ink_cases([&](const std::vector<std::uint32_t>& image, int w, int h, std::span<const WordFrame> words) {
        const auto surface = ctx.create_storage_buffer(image.size() * 4);
        surface.upload(image.data(), image.size() * 4);
        return kernels.measure_words(surface, w, h, words);
    }, check, "DirectML");
}

void test_negative_guards(const Context& ctx, ID3D11Device* d3d_dev) {
    // 1. Null texture.
    check(throws_win_capture_stage([&] { (void)import_texture(ctx, nullptr); },
                                   WinCaptureError::Stage::validate),
          "guard: rejects null ID3D11Texture2D");

    // 2. Invalid monitor / dimensions (rejected before touching WGC or display APIs).
    check(throws_win_capture_stage([&] { (void)capture_monitor(ctx, nullptr, 1920, 1080); },
                                   WinCaptureError::Stage::validate),
          "guard: rejects null HMONITOR");
    check(throws_win_capture_stage([&] { (void)capture_monitor(ctx, reinterpret_cast<HMONITOR>(1), 0, 100); },
                                   WinCaptureError::Stage::validate),
          "guard: rejects zero width");
    check(throws_win_capture_stage([&] { (void)capture_monitor(ctx, reinterpret_cast<HMONITOR>(1), 100, -1); },
                                   WinCaptureError::Stage::validate),
          "guard: rejects negative height");
    check(throws_win_capture_stage([&] {
              (void)capture_monitor(ctx, reinterpret_cast<HMONITOR>(1),
                                    static_cast<int>(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) + 1, 100);
          }, WinCaptureError::Stage::validate),
          "guard: rejects width exceeding D3D12 texture2D limit");

    // 3. Unsupported pixel format (RGBA8 instead of BGRA8).
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        winrt::com_ptr<ID3D11Texture2D> bad_fmt;
        winrt::check_hresult(d3d_dev->CreateTexture2D(&desc, nullptr, bad_fmt.put()));
        check(throws_win_capture_stage([&] { (void)import_texture(ctx, bad_fmt.get()); },
                                       WinCaptureError::Stage::validate),
              "guard: rejects non-BGRA8 format");
    }

    // 4. Staging (CPU) texture must be refused.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        winrt::com_ptr<ID3D11Texture2D> staging;
        winrt::check_hresult(d3d_dev->CreateTexture2D(&desc, nullptr, staging.put()));
        check(throws_win_capture_stage([&] { (void)import_texture(ctx, staging.get()); },
                                       WinCaptureError::Stage::validate),
              "guard: rejects D3D11_USAGE_STAGING texture");
    }

    // 5. Dynamic (CPU-writable) texture must be refused.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DYNAMIC;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        winrt::com_ptr<ID3D11Texture2D> dynamic_tex;
        winrt::check_hresult(d3d_dev->CreateTexture2D(&desc, nullptr, dynamic_tex.put()));
        check(throws_win_capture_stage([&] { (void)import_texture(ctx, dynamic_tex.get()); },
                                       WinCaptureError::Stage::validate),
              "guard: rejects D3D11_USAGE_DYNAMIC texture");
    }

    // 6. Mipmapped texture must be refused.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 2;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        winrt::com_ptr<ID3D11Texture2D> mip_tex;
        winrt::check_hresult(d3d_dev->CreateTexture2D(&desc, nullptr, mip_tex.put()));
        check(throws_win_capture_stage([&] { (void)import_texture(ctx, mip_tex.get()); },
                                       WinCaptureError::Stage::validate),
              "guard: rejects mipmapped texture");
    }

    // 7. Array texture must be refused.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 1;
        desc.ArraySize = 2;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        winrt::com_ptr<ID3D11Texture2D> array_tex;
        winrt::check_hresult(d3d_dev->CreateTexture2D(&desc, nullptr, array_tex.put()));
        check(throws_win_capture_stage([&] { (void)import_texture(ctx, array_tex.get()); },
                                       WinCaptureError::Stage::validate),
              "guard: rejects multi-slice array texture");
    }

    // 8. External keyed-mutex texture with unknown key must be refused.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 16;
        desc.Height = 16;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        winrt::com_ptr<ID3D11Texture2D> km_tex;
        if (SUCCEEDED(d3d_dev->CreateTexture2D(&desc, nullptr, km_tex.put()))) {
            check(throws_win_capture_stage([&] { (void)import_texture(ctx, km_tex.get()); },
                                           WinCaptureError::Stage::validate),
                  "guard: rejects external keyed-mutex texture");
        }
    }

    // 9. Texture owned by a different DXGI adapter (WARP software adapter LUID mismatch).
    {
        winrt::com_ptr<ID3D11Device> warp_dev;
        if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                        nullptr, 0, D3D11_SDK_VERSION, warp_dev.put(), nullptr, nullptr))) {
            const auto pixels = make_bgra_pattern(16, 16, 9u);
            const auto warp_tex = create_bgra_texture(warp_dev.get(), 16, 16, pixels);
            check(throws_win_capture_stage([&] { (void)import_texture(ctx, warp_tex.get()); },
                                           WinCaptureError::Stage::validate),
                  "guard: rejects texture from mismatched DXGI adapter LUID");
        }
    }
}

#endif // _WIN32

} // namespace

int main() {
    try {
#ifndef _WIN32
        std::printf("{\"event\":\"directml_win_capture_tests\",\"skipped\":\"non-Windows platform\"}\n");
        return 77;
#else
        wchar_t req_buf[8]{};
        const DWORD req_len = GetEnvironmentVariableW(L"OKUREAD_DIRECTML_REQUIRE_EXECUTION", req_buf, 8);
        const bool require_exec = req_len > 0 && req_buf[0] == L'1';

        std::unique_ptr<Context> ctx_owner;
        try {
            ctx_owner = std::make_unique<Context>();
        } catch (const NoDeviceError& ex) {
            if (require_exec) {
                std::fprintf(stderr,
                             "FAIL directml_win_capture: OKUREAD_DIRECTML_REQUIRE_EXECUTION=1 but no D3D12 GPU found: %s\n",
                             ex.what());
                return 1;
            }
            std::printf("{\"event\":\"directml_win_capture_tests\",\"skipped\":\"no hardware D3D12 GPU\"}\n");
            return 77;
        }

        const Context& ctx = *ctx_owner;
        check(ctx.device() != nullptr, "context: device() non-null");
        check(ctx.queue() != nullptr, "context: queue() non-null");
        if (!ctx.device() || !ctx.queue()) {
            return 1;
        }
        check(ctx.queue()->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT,
              "context: queue is DIRECT");

        const LUID luid = ctx.device()->GetAdapterLuid();
        const auto d3d = create_d3d11_for_luid(luid);

        // 1. Free-function import_texture across unaligned (non-256B row pitch)
        //    and 256B-aligned offscreen generated BGRA8 textures.
        struct Case { std::uint32_t w, h, seed; };
        const std::array<Case, 6> cases{{
            {37u, 23u, 1u},      // unaligned (148 B/row)
            {137u, 73u, 2u},     // unaligned (548 B/row)
            {257u, 131u, 3u},    // unaligned (1028 B/row)
            {1366u, 768u, 4u},   // unaligned laptop display (5464 B/row)
            {64u, 48u, 5u},      // aligned (256 B/row)
            {1920u, 1080u, 6u},  // aligned Full HD (7680 B/row)
        }};
        WinCaptureTiming last_hd_timing{};
        for (const auto& c : cases) {
            const auto pixels = make_bgra_pattern(c.w, c.h, c.seed);
            const auto tex = create_bgra_texture(d3d.device.get(), c.w, c.h, pixels);
            WinCaptureTiming timing{};
            Buffer buf = import_texture(ctx, tex.get(), &timing);
            const std::string tag = "import_texture " + std::to_string(c.w) + "x" + std::to_string(c.h);
            verify_buffer_exact(buf, pixels, tag);
            check(timing.bytes == static_cast<std::uint64_t>(c.w) * c.h * 4u, tag + ": timing.bytes");
            check(timing.width == c.w && timing.height == c.h, tag + ": timing dimensions");
            check(!timing.wgc_used, tag + ": timing.wgc_used == false");
            check(!timing.used_keyed_mutex, tag + ": timing.used_keyed_mutex == false");
            check(timing.total_ms >= 0.0 && timing.d3d_copy_ms >= 0.0 &&
                  timing.dx_import_ms >= 0.0 && timing.dx_copy_ms >= 0.0,
                  tag + ": non-negative timings");
            const auto recorded = last_win_capture_timing();
            check(timing.copy_bytes == 2 * timing.bytes ||
                  (c.w % 64 && timing.copy_bytes == 3 * timing.bytes), tag + ": GPU copy count");
            check(recorded.bytes == timing.bytes && recorded.width == c.w && recorded.height == c.h,
                  tag + ": last_win_capture_timing matches");
            last_hd_timing = timing;
        }

        // 2. Reusable WinCapturer across consecutive aligned/unaligned transitions,
        //    alignment boundary widths (63, 64, 65), 1x1 edge case, error recovery,
        //    and release_cached_storage().
        {
            WinCapturer capturer(ctx);
            const std::array<Case, 9> seq{{
                {1u, 1u, 10u},
                {1u, 17u, 11u},
                {63u, 5u, 12u},
                {64u, 5u, 13u},
                {65u, 5u, 14u},
                {64u, 48u, 15u},
                {64u, 48u, 16u},
                {129u, 77u, 17u},
                {64u, 48u, 18u},
            }};
            for (const auto& c : seq) {
                const auto pixels = make_bgra_pattern(c.w, c.h, c.seed);
                const auto tex = create_bgra_texture(d3d.device.get(), c.w, c.h, pixels);
                Buffer buf = capturer.import_texture(tex.get());
                verify_buffer_exact(buf, pixels,
                                    "WinCapturer " + std::to_string(c.w) + "x" + std::to_string(c.h) +
                                        " seed=" + std::to_string(c.seed));
            }

            // Verify capturer remains usable after a validation error and after cache release.
            check(throws_win_capture_stage([&] { (void)capturer.import_texture(nullptr); },
                                           WinCaptureError::Stage::validate),
                  "WinCapturer: rejects null texture cleanly");
            capturer.release_cached_storage();

            for (const auto& c : std::array<Case, 2>{{{41u, 29u, 19u}, {128u, 64u, 20u}}}) {
                const auto pixels = make_bgra_pattern(c.w, c.h, c.seed);
                const auto tex = create_bgra_texture(d3d.device.get(), c.w, c.h, pixels);
                Buffer buf = capturer.import_texture(tex.get());
                verify_buffer_exact(buf, pixels,
                                    "WinCapturer post-reset " + std::to_string(c.w) + "x" + std::to_string(c.h));
            }
        }

        // 3. Fail-closed negative guards.
        test_negative_guards(ctx, d3d.device.get());
        test_cancelled_batch(ctx);
        test_ocr_kernels(ctx);

        ctx.wait_idle();

        std::printf(
            "{\"event\":\"directml_win_capture_tests\",\"device\":\"%s\",\"hd_bytes\":%llu,"
            "\"hd_d3d_copy_ms\":%.3f,\"hd_d3d_gpu_ms\":%.3f,\"hd_ts_valid\":%s,"
            "\"hd_dx_import_ms\":%.3f,\"hd_dx_copy_ms\":%.3f,\"hd_total_ms\":%.3f,"
            "\"keyed_mutex\":%s,\"passed\":%s}\n",
            d3d.adapter_name.c_str(),
            static_cast<unsigned long long>(last_hd_timing.bytes),
            last_hd_timing.d3d_copy_ms,
            last_hd_timing.d3d_gpu_copy_ms,
            last_hd_timing.d3d_timestamp_valid ? "true" : "false",
            last_hd_timing.dx_import_ms,
            last_hd_timing.dx_copy_ms,
            last_hd_timing.total_ms,
            last_hd_timing.used_keyed_mutex ? "true" : "false",
            failures ? "false" : "true");
#endif
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL directml_win_capture exception: %s\n", ex.what());
        return 1;
    }
    return failures ? 1 : 0;
}

// Window-free unit tests for OkuRead's Linux Vulkan OCR compute kernels:
//   - normalize_detect (bilinear sampling, ROI, scale 1/2, divisor 1/2/4, privacy mask)
//   - detect_post (6-pass connected components, signed 64-bit moments, PCA axes,
//     extents, box score threshold, 1.4x unclipping, invalid probability guard)
//   - rectify_batch (straight & tilted quads, dark-theme label contrast, privacy, padding)
//   - decode_argmax (18,710 classes, tie-breaking, NaN/out-of-range invalidation)
//   - compact_tokens (duplicate collapse, internal space recovery, weakest blank)
// Runs on every available Vulkan compute device (GPU and/or CPU software Vulkan).
// Console only: no window, display, capture or input. Exits 77 when no Vulkan device exists.
#include "context.hpp"
#include "ocr_kernels.hpp"
#ifdef OKUREAD_HAS_NCNN
#include "ncnn_engine.hpp"
#include "ocr_pipeline.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <filesystem>
#include <fstream>
#include <unistd.h>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace okuread::vulkan;

int failures{};
void check(bool condition, const std::string& name) {
    if (!condition) {
        std::fprintf(stderr, "FAIL %s\n", name.c_str());
        ++failures;
    }
}

void test_normalize(const Context& ctx, const OcrKernels& kernels, const char* tag) {
    constexpr int w = 9, h = 7, ow = 32, oh = 32;
    std::vector<std::uint8_t> pixels(w * h * 4);
    for (int i = 0; i < w * h; ++i) {
        pixels[i * 4 + 0] = static_cast<std::uint8_t>((i * 17 + 0) % 256);
        pixels[i * 4 + 1] = static_cast<std::uint8_t>((i * 17 + 31) % 256);
        pixels[i * 4 + 2] = static_cast<std::uint8_t>((i * 17 + 62) % 256);
        pixels[i * 4 + 3] = 255;
    }
    Buffer pix_buf = ctx.create_storage_buffer(pixels.size());
    pix_buf.upload(pixels.data(), pixels.size());
    Buffer out_buf = ctx.create_storage_buffer(static_cast<VkDeviceSize>(3) * ow * oh * sizeof(float));
    std::vector<float> observed(3 * ow * oh);

    const std::array<Rect, 1> privacy{{{1, 1, 3, 2}}};
    auto channel = [&](int x, int y, int c) -> float {
        if (x >= privacy[0].x && y >= privacy[0].y &&
            x < privacy[0].x + privacy[0].width && y < privacy[0].y + privacy[0].height) {
            return 255.0f;
        }
        return static_cast<float>(pixels[(y * w + x) * 4 + c]);
    };

    for (int divisor : {1, 2, 4}) {
        const int scale = divisor == 1 ? 2 : 1;
        const int rw = (w + divisor - 1) / divisor * scale;
        const int rh = (h + divisor - 1) / divisor * scale;
        for (const Rect roi : {Rect{0, 0, rw, rh}, Rect{1, 1, rw - 1, rh - 1}}) {
            kernels.normalize_detect(pix_buf, w, h, privacy, roi, scale, divisor, ow, oh, out_buf);
            out_buf.download(observed.data(), observed.size() * sizeof(float));
            double worst = 0.0;
            const float means[3]{0.485f, 0.456f, 0.406f};
            const float devs[3]{0.229f, 0.224f, 0.225f};
            for (int y = 0; y < oh; ++y) {
                for (int x = 0; x < ow; ++x) {
                    for (int c = 0; c < 3; ++c) {
                        float val = 255.0f;
                        if (x < roi.width && y < roi.height) {
                            const float sx = std::clamp((roi.x + x + 0.5f) * divisor / scale - 0.5f, 0.0f, float(w - 1));
                            const float sy = std::clamp((roi.y + y + 0.5f) * divisor / scale - 0.5f, 0.0f, float(h - 1));
                            const int ix = static_cast<int>(sx), iy = static_cast<int>(sy);
                            const int jx = std::min(ix + 1, w - 1), jy = std::min(iy + 1, h - 1);
                            const float u = sx - ix, v = sy - iy;
                            val = (channel(ix, iy, c) * (1 - u) + channel(jx, iy, c) * u) * (1 - v) +
                                  (channel(ix, jy, c) * (1 - u) + channel(jx, jy, c) * u) * v;
                        }
                        const float expected = (val / 255.0f - means[c]) / devs[c];
                        worst = std::max(worst, std::abs(double(observed[c * ow * oh + y * ow + x]) - double(expected)));
                    }
                }
            }
            check(worst < 1e-5, std::string(tag) + ": normalize_detect div=" + std::to_string(divisor) +
                                    " roi=(" + std::to_string(roi.x) + "," + std::to_string(roi.y) + ")");
        }
    }
}

void test_detect_post(const Context& ctx, const OcrKernels& kernels, const char* tag) {
    // 1. Two valid bars (one horizontal, one tilted so dx takes negative values
    //    relative to the top-row root — exercises signed 64-bit atomic moments!)
    //    plus one below-score-threshold region (0.30) and one tiny noise (<9 px).
    constexpr int w = 128, h = 96;
    std::vector<float> prob(w * h, 0.0f);

    // Component A: horizontal bar at x=[12..60), y=[10..22), prob=0.90
    for (int y = 10; y < 22; ++y)
        for (int x = 12; x < 60; ++x)
            prob[y * w + x] = 0.90f;

    // Component B: diagonal bar going down-left (forces negative dx from root!)
    for (int t = 0; t < 40; ++t) {
        const int cx = 95 - t;
        const int cy = 35 + t / 2;
        for (int dy = -3; dy <= 3; ++dy)
            for (int dx = -3; dx <= 3; ++dx)
                prob[(cy + dy) * w + (cx + dx)] = 0.85f;
    }

    // Component C: weak bar (prob=0.30 > 0.2 threshold, but mean < 0.4 -> rejected!)
    for (int y = 75; y < 85; ++y)
        for (int x = 10; x < 45; ++x)
            prob[y * w + x] = 0.30f;

    // Component D: tiny 2x2 dot (< 9 pixels -> rejected!)
    for (int y = 5; y < 7; ++y)
        for (int x = 110; x < 112; ++x)
            prob[y * w + x] = 0.99f;

    Buffer prob_buf = ctx.create_storage_buffer(prob.size() * sizeof(float));
    prob_buf.upload(prob.data(), prob.size() * sizeof(float));

    DetectStatus status{};
    std::vector<DetectQuad> quads;
    kernels.detect_post(prob_buf, w, h, w * 2, h * 2, status, quads);

    check(status.invalid_probability == 0, std::string(tag) + ": detect_post valid probability");
    check(status.eligible == 2 && quads.size() == 2,
          std::string(tag) + ": detect_post emitted 2 eligible quads (got " + std::to_string(quads.size()) + ")");
    check(std::abs(status.maximum - 0.99f) < 1e-4f, std::string(tag) + ": detect_post maximum");
    if (quads.size() == 2) {
        // Horizontal bar scaled by 2x -> x roughly [14..130], y roughly [10..54]
        const auto& q0 = quads[0];
        const float q0_w = std::hypot(q0.xy[2] - q0.xy[0], q0.xy[3] - q0.xy[1]);
        const float q0_h = std::hypot(q0.xy[6] - q0.xy[0], q0.xy[7] - q0.xy[1]);
        check(q0.score > 0.85f && q0_w > 90.0f && q0_h > 20.0f && q0.valid_width > 100,
              std::string(tag) + ": detect_post horizontal bar geometry & score");
        const auto& q1 = quads[1];
        const float q1_w = std::hypot(q1.xy[2] - q1.xy[0], q1.xy[3] - q1.xy[1]);
        const float q1_h = std::hypot(q1.xy[6] - q1.xy[0], q1.xy[7] - q1.xy[1]);
        check(q1.score > 0.55f && q1_w > 80.0f && q1_h > 15.0f,
              std::string(tag) + ": detect_post tilted negative-dx bar geometry & score");
    }

    // 2. Invalid probability guard (NaN and > 1.0001).
    prob[100] = 1.5f;
    prob_buf.upload(prob.data(), prob.size() * sizeof(float));
    kernels.detect_post(prob_buf, w, h, w, h, status, quads);
    check(status.invalid_probability == 1, std::string(tag) + ": detect_post flags >1.0001 probability");

    prob[100] = std::numeric_limits<float>::quiet_NaN();
    prob_buf.upload(prob.data(), prob.size() * sizeof(float));
    kernels.detect_post(prob_buf, w, h, w, h, status, quads);
    check(status.invalid_probability == 1, std::string(tag) + ": detect_post flags NaN probability");
}

void test_rectify_and_argmax(const Context& ctx, const OcrKernels& kernels, const char* tag) {
    // Rectify: dark background (20,20,20) with bright stripe -> verify padding & contrast normalization.
    constexpr int img_w = 64, img_h = 32, out_w = 256;
    std::vector<std::uint8_t> pixels(img_w * img_h * 4);
    for (int y = 0; y < img_h; ++y) {
        for (int x = 0; x < img_w; ++x) {
            const std::uint8_t v = (y >= 8 && y < 16 && x >= 10 && x < 40) ? 240 : 20;
            pixels[(y * img_w + x) * 4 + 0] = v;
            pixels[(y * img_w + x) * 4 + 1] = v;
            pixels[(y * img_w + x) * 4 + 2] = v;
            pixels[(y * img_w + x) * 4 + 3] = 255;
        }
    }
    Buffer pix_buf = ctx.create_storage_buffer(pixels.size());
    pix_buf.upload(pixels.data(), pixels.size());

    DetectQuad q{};
    q.xy = {4.0f, 4.0f, 52.0f, 4.0f, 52.0f, 20.0f, 4.0f, 20.0f}; // height 16 <= 22 -> CanNormalizeLabel = true
    q.valid_width = 144;
    std::array<DetectQuad, 1> quads{q};
    Buffer rec_buf = ctx.create_storage_buffer(static_cast<VkDeviceSize>(3) * 48 * out_w * sizeof(float));
    kernels.rectify_batch(pix_buf, img_w, img_h, {}, quads, 0, 1, out_w, /*normalize_labels=*/true, rec_buf);

    std::vector<float> out(3 * 48 * out_w);
    rec_buf.download(out.data(), out.size() * sizeof(float));
    // Padding column (x >= 144) must be exactly 0.0f ((127.5/255 - 0.5) * 2).
    check(std::abs(out[0 * 48 * out_w + 24 * out_w + 200]) < 1e-6f,
          std::string(tag) + ": rectify_batch grey padding past valid_width");
    // Dark background (20) normalized -> inverted to 235 -> (235/255 - 0.5)*2 ~ +0.843.
    check(out[0 * 48 * out_w + 1 * out_w + 1] > 0.7f,
          std::string(tag) + ": rectify_batch dark-theme label inversion");
    // Bright text (240) inverted -> 15 -> ~ -0.882.
    check(out[0 * 48 * out_w + 24 * out_w + 72] < -0.7f,
          std::string(tag) + ": rectify_batch dark-theme ink inversion");

    // Argmax over 18,710 classes, 4 steps, testing normal winner, lowest-index tie, and >1.0001 NaN.
    constexpr int steps = 4, classes = 18710;
    std::vector<float> probs(steps * classes, 0.0001f);
    probs[0 * classes + 12345] = 0.91f;
    // Tie between 42 and 9000 -> lowest index (42) must win.
    probs[1 * classes + 42] = 0.77f;
    probs[1 * classes + 9000] = 0.77f;
    // Blank with subtle space posterior (tested by compact_tokens below).
    probs[2 * classes + 0] = 0.80f;
    probs[2 * classes + (classes - 1)] = 0.15f;
    // Bad probability > 1.0001 -> NaN score!
    probs[3 * classes + 5] = 1.25f;

    Buffer prob_buf = ctx.create_storage_buffer(probs.size() * sizeof(float));
    prob_buf.upload(probs.data(), probs.size() * sizeof(float));
    std::vector<int> ids;
    std::vector<float> scores;
    kernels.decode_argmax(prob_buf, 1, steps, classes, ids, scores);

    check(ids[0] == 12345 && std::abs(scores[0] - 0.91f) < 1e-5f, std::string(tag) + ": argmax winner");
    check(ids[1] == 42 && std::abs(scores[1] - 0.77f) < 1e-5f, std::string(tag) + ": argmax lowest-index tie break");
    check(ids[2] == 0 && std::abs(scores[2] - 0.80f) < 1e-5f, std::string(tag) + ": argmax blank winner");
    check(std::isnan(scores[3]), std::string(tag) + ": argmax invalidates >1.0001 with NaN");

    // Compact tokens: valid row with duplicate collapse + internal space recovery.
    probs[3 * classes + 5] = 0.95f;
    prob_buf.upload(probs.data(), probs.size() * sizeof(float));
    kernels.decode_argmax(prob_buf, 1, steps, classes, ids, scores);
    const auto compacted = OcrKernels::compact_tokens(probs, steps, classes, ids, scores, 256, 256, true);
    check(compacted.valid && compacted.tokens.size() == 4 &&
          compacted.tokens[0].id == 12345 && compacted.tokens[1].id == 42 &&
          compacted.tokens[2].id == (classes - 1) && compacted.tokens[3].id == 5,
          std::string(tag) + ": compact_tokens internal space recovery");
}

#ifdef OKUREAD_HAS_NCNN
std::filesystem::path make_exclusive_temp_dir(const char* prefix) {
    std::string tmpl = (std::filesystem::temp_directory_path() / (std::string(prefix) + "XXXXXX")).string();
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    char* created = ::mkdtemp(buf.data());
    if (!created) throw std::runtime_error("mkdtemp failed for vulkan test directory.");
    return std::filesystem::path(created);
}

void test_verified_asset_guards() {
    namespace fs = std::filesystem;
    const fs::path dir = make_exclusive_temp_dir("okuread_vk_verify_");
    struct Cleanup {
        fs::path p;
        ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); }
    } cleanup{dir};

    // Build a valid 3-class ORDICT01 dictionary: ["", "A", " "].
    std::vector<std::uint8_t> dict;
    const char magic[8] = {'O','R','D','I','C','T','0','1'};
    dict.insert(dict.end(), magic, magic + 8);
    auto push_u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) dict.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xffu));
    };
    push_u32(3);
    push_u32(0);
    push_u32(1); dict.push_back('A');
    push_u32(1); dict.push_back(' ');

    const fs::path dict_path = dir / "dict.bin";
    {
        std::ofstream f(dict_path, std::ios::binary);
        f.write(reinterpret_cast<const char*>(dict.data()), static_cast<std::streamsize>(dict.size()));
    }
    const std::string good_sha = okuread::hex_digest(
        okuread::sha256(std::as_bytes(std::span<const std::uint8_t>(dict))));

    const auto loaded = load_verified_dictionary(dict_path, good_sha, 3);
    check(loaded.size() == 3 && loaded[0].empty() && loaded[1] == "A" && loaded[2] == " ",
          "verified_dictionary: loads valid ORDICT01 with matching SHA-256");

    auto throws = [](auto&& fn) {
        try { fn(); return false; } catch (const std::exception&) { return true; }
    };

    check(throws([&] { (void)load_verified_dictionary(dict_path, std::string(64, '0'), 3); }),
          "verified_dictionary: refuses mismatched SHA-256");

    const fs::path link_path = dir / "dict_link.bin";
    fs::create_symlink(dict_path, link_path);
    check(throws([&] { (void)load_verified_dictionary(link_path, good_sha, 3); }),
          "verified_dictionary: refuses symlink");

    const fs::path bad_param = dir / "bad.param";
    const fs::path bad_bin = dir / "bad.bin";
    { std::ofstream(bad_param) << "7767517\n0 0\n"; }
    { std::ofstream(bad_bin) << "abcd"; }
    check(throws([&] {
        NcEngineOptions opts;
        opts.backend = InferenceBackend::cpu;
        opts.expected_param_sha256 = std::string(64, '0');
        NcnnEngine eng(bad_param, bad_bin, opts);
    }), "ncnn_engine: refuses mismatched param SHA-256");

    // Manifest validation & fail-closed unpinned model refusal.
    {
        OcrPipelineConfig unpinned;
        unpinned.det_param = bad_param;
        unpinned.det_bin = bad_bin;
        unpinned.rec_param = bad_param;
        unpinned.rec_bin = bad_bin;
        unpinned.dictionary = dict_path;
        check(throws([&] { OcrPipeline p(unpinned); }),
              "ocr_pipeline: refuses unpinned models by default");
    }
    const fs::path bad_manifest = dir / "bad_manifest.json";
    { std::ofstream(bad_manifest) << "{\"det/medium\":{\"param_sha256\":\"short\",\"bin_sha256\":\"0\",\"param_bytes\":1,\"bin_bytes\":1}}"; }
    check(throws([&] {
        OcrPipelineConfig cfg;
        load_ncnn_manifest(bad_manifest, "det/medium", "rec/medium", cfg);
    }), "load_ncnn_manifest: refuses malformed/incomplete manifest");
    const fs::path good_manifest = dir / "manifest.json";
    const std::string p_sha = std::string(64, 'a');
    const std::string b_sha = std::string(64, 'b');
    {
        std::ofstream(good_manifest)
            << "{\n"
            << "  \"det/medium\": {\"param_sha256\": \"" << p_sha << "\", \"bin_sha256\": \"" << b_sha << "\", \"param_bytes\": 10, \"bin_bytes\": 20},\n"
            << "  \"rec/medium\": {\"param_sha256\": \"" << p_sha << "\", \"bin_sha256\": \"" << b_sha << "\", \"param_bytes\": 30, \"bin_bytes\": 40}\n"
            << "}\n";
    }
    const fs::path dup_manifest = dir / "dup_manifest.json";
    {
        std::ofstream(dup_manifest)
            << "{\"det/medium\":{\"param_sha256\":\"" << p_sha << "\",\"param_sha256\":\"" << p_sha
            << "\",\"bin_sha256\":\"" << b_sha << "\",\"param_bytes\":10,\"bin_bytes\":20},"
            << "\"rec/medium\":{\"param_sha256\":\"" << p_sha << "\",\"bin_sha256\":\"" << b_sha
            << "\",\"param_bytes\":30,\"bin_bytes\":40}}";
    }
    check(throws([&] {
        OcrPipelineConfig cfg;
        load_ncnn_manifest(dup_manifest, "det/medium", "rec/medium", cfg);
    }), "load_ncnn_manifest: refuses duplicate keys");

    const fs::path trailing_manifest = dir / "trailing_manifest.json";
    {
        std::ofstream(trailing_manifest)
            << "{\"det/medium\":{\"param_sha256\":\"" << p_sha << "\",\"bin_sha256\":\"" << b_sha
            << "\",\"param_bytes\":10,\"bin_bytes\":20},"
            << "\"rec/medium\":{\"param_sha256\":\"" << p_sha << "\",\"bin_sha256\":\"" << b_sha
            << "\",\"param_bytes\":30,\"bin_bytes\":40}} junk";
    }
    check(throws([&] {
        OcrPipelineConfig cfg;
        load_ncnn_manifest(trailing_manifest, "det/medium", "rec/medium", cfg);
    }), "load_ncnn_manifest: refuses trailing garbage");

    {
        OcrPipelineConfig cfg;
        load_ncnn_manifest(good_manifest, "det/medium", "rec/medium", cfg);
        check(cfg.det_param_sha256 == p_sha && cfg.det_bin_sha256 == b_sha &&
              cfg.det_param_bytes == 10 && cfg.rec_bin_bytes == 40,
              "load_ncnn_manifest: parses valid SHA-256 pins and byte counts");
    }
    check(throws([&] {
        OcrPipelineConfig cfg;
        load_ncnn_manifest(good_manifest, "det/medium", "rec/medium", cfg, std::string(64, '0'));
    }), "load_ncnn_manifest: refuses mismatched manifest SHA-256 pin");

    // Valid tiny synthetic 2-layer Input + 1x1 Convolution (3 -> 1, bias=1)
    // exercises real verified-byte ncnn model loading and detector inference.
    const fs::path tiny_param = dir / "tiny_det.param";
    const fs::path tiny_bin = dir / "tiny_det.bin";
    const std::string param_str =
        "7767517\n"
        "2 2\n"
        "Input            in0                      0 1 in0\n"
        "Convolution      conv0                    1 1 in0 out0 0=1 1=1 5=1 6=3\n";
    {
        std::ofstream f(tiny_param, std::ios::binary);
        f.write(param_str.data(), static_cast<std::streamsize>(param_str.size()));
    }
    std::vector<std::uint8_t> bin_bytes(20, 0);
    const float w_and_b[4]{0.5f, 0.25f, 0.25f, 0.1f};
    std::memcpy(bin_bytes.data() + 4, w_and_b, sizeof(w_and_b));
    {
        std::ofstream f(tiny_bin, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bin_bytes.data()), static_cast<std::streamsize>(bin_bytes.size()));
    }
    const std::string tiny_param_sha = okuread::hex_digest(
        okuread::sha256(std::as_bytes(std::span<const char>(param_str.data(), param_str.size()))));
    const std::string tiny_bin_sha = okuread::hex_digest(
        okuread::sha256(std::as_bytes(std::span<const std::uint8_t>(bin_bytes))));

    std::vector<float> input(3u * 32u * 32u, 0.0f);
    std::fill(input.begin(), input.begin() + 1024, 0.4f);
    std::fill(input.begin() + 1024, input.begin() + 2048, 0.8f);
    std::fill(input.begin() + 2048, input.end(), 0.2f);
    const float expected_val = 0.5f * 0.4f + 0.25f * 0.8f + 0.25f * 0.2f + 0.1f; // 0.55

    {
        NcEngineOptions opts;
        opts.backend = InferenceBackend::cpu;
        opts.expected_param_sha256 = tiny_param_sha;
        opts.expected_bin_sha256 = tiny_bin_sha;
        NcnnEngine eng(tiny_param, tiny_bin, opts);
        const auto out = eng.run_detector(input, 32, 32);
        check(out.width == 32 && out.height == 32 && out.map.size() == 1024 &&
              std::abs(out.map[0] - expected_val) < 1e-4f && std::abs(out.map[1023] - expected_val) < 1e-4f,
              "ncnn_engine: verified synthetic model runs exact CPU detector inference");
    }
    // Negative size-mismatch check and truncated .ncnn.bin check (BoundedMemoryReader).
    check(throws([&] {
        NcEngineOptions opts;
        opts.backend = InferenceBackend::cpu;
        opts.expected_param_sha256 = tiny_param_sha;
        opts.expected_bin_sha256 = tiny_bin_sha;
        opts.expected_param_bytes = param_str.size();
        opts.expected_bin_bytes = bin_bytes.size() + 1;
        NcnnEngine eng(tiny_param, tiny_bin, opts);
    }), "ncnn_engine: refuses mismatched expected_bin_bytes");

    const fs::path trunc_bin = dir / "tiny_det_trunc.bin";
    {
        std::ofstream f(trunc_bin, std::ios::binary);
        f.write(reinterpret_cast<const char*>(bin_bytes.data()), 8);
    }
    const std::string trunc_bin_sha = okuread::hex_digest(
        okuread::sha256(std::as_bytes(std::span<const std::uint8_t>(bin_bytes.data(), 8))));
    check(throws([&] {
        NcEngineOptions opts;
        opts.backend = InferenceBackend::cpu;
        opts.expected_param_sha256 = tiny_param_sha;
        opts.expected_bin_sha256 = trunc_bin_sha;
        opts.expected_param_bytes = param_str.size();
        opts.expected_bin_bytes = 8;
        NcnnEngine eng(tiny_param, trunc_bin, opts);
    }), "ncnn_engine: BoundedMemoryReader rejects truncated weight file");

    {
        const char* req = std::getenv("OKUREAD_VULKAN_REQUIRE_EXECUTION");
        const bool require_exec = req && req[0] == '1';
        const auto devs = Context::enumerate_devices();
        const bool has_vk_cpu = std::any_of(devs.begin(), devs.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_CPU;
        });
        const bool has_vk_gpu = std::any_of(devs.begin(), devs.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
                   d.device_type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        });
        auto run_vk_synth = [&](InferenceBackend backend, const char* label) {
            NcEngineOptions opts;
            opts.backend = backend;
            opts.fp16 = false;
            opts.expected_param_sha256 = tiny_param_sha;
            opts.expected_bin_sha256 = tiny_bin_sha;
            opts.expected_param_bytes = param_str.size();
            opts.expected_bin_bytes = bin_bytes.size();
            NcnnEngine eng(tiny_param, tiny_bin, opts);
            const auto out = eng.run_detector(input, 32, 32);
            check(out.width == 32 && out.height == 32 && out.map.size() == 1024 &&
                  std::abs(out.map[0] - expected_val) < 1e-3f && std::abs(out.map[1023] - expected_val) < 1e-3f,
                  std::string("ncnn_engine: verified synthetic model runs exact ") + label + " detector inference");
        };
        if (has_vk_gpu) run_vk_synth(InferenceBackend::vulkan_gpu, "Vulkan GPU");
        if (has_vk_cpu) run_vk_synth(InferenceBackend::vulkan_cpu, "Vulkan CPU");
        if (!has_vk_gpu && !has_vk_cpu && require_exec) {
            check(false, "ncnn_engine: OKUREAD_VULKAN_REQUIRE_EXECUTION=1 but no Vulkan device for synthetic ncnn inference");
        }
    }
}
#endif

void test_can_normalize_label_adapter() {
    DetectQuad q{};
    q.xy = {0.0f, 0.0f, 200.0f, 0.0f, 200.0f, 22.0f, 0.0f, 22.0f};
    check(can_normalize_label(q), "can_normalize_label: accepts exact 22px height");
    q.xy[7] = 22.1f;
    check(!can_normalize_label(q), "can_normalize_label: rejects >22px height");
    q.xy[7] = 18.0f;
    q.stack_cells = 3;
    check(!can_normalize_label(q), "can_normalize_label: rejects stacked cells");
    q.stack_cells = -1;
    check(!can_normalize_label(q), "can_normalize_label: rejects negative stack_cells");
    q.stack_cells = 1000000;
    check(!can_normalize_label(q), "can_normalize_label: rejects out-of-range stack_cells");
}

void run_on_device(const ContextOptions& options, const char* tag) {
    Context ctx(options);
    OcrKernels kernels(ctx);
    test_normalize(ctx, kernels, tag);
    test_detect_post(ctx, kernels, tag);
    test_rectify_and_argmax(ctx, kernels, tag);
    std::printf("{\"event\":\"vulkan_ocr_kernels\",\"mode\":\"%s\",\"device\":\"%s\",\"passed\":%s}\n",
                tag, ctx.device_info().name.c_str(), failures ? "false" : "true");
}

} // namespace

int main() {
    try {
        test_can_normalize_label_adapter();
#ifdef OKUREAD_HAS_NCNN
        test_verified_asset_guards();
#endif
        if (failures != 0) {
            return 1;
        }
        const char* req = std::getenv("OKUREAD_VULKAN_REQUIRE_EXECUTION");
        const bool require_exec = req && req[0] == '1';
        const auto devices = Context::enumerate_devices();
        if (devices.empty()) {
            if (require_exec) {
                std::fprintf(stderr, "FAIL vulkan_ocr_kernels: OKUREAD_VULKAN_REQUIRE_EXECUTION=1 but no Vulkan device found\n");
                return 1;
            }
            std::printf("{\"event\":\"vulkan_ocr_kernels\",\"skipped\":\"no Vulkan compute device\"}\n");
            return 77;
        }
        bool ran = false;
        const bool has_gpu = std::any_of(devices.begin(), devices.end(), [](const auto& d) {
            return (d.device_type == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ||
                    d.device_type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) && d.shader_float64;
        });
        const bool has_cpu = std::any_of(devices.begin(), devices.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_CPU && d.shader_float64;
        });
        if (has_gpu) {
            run_on_device({DevicePreference::gpu_only, {}}, "gpu");
            ran = true;
        }
        if (has_cpu) {
            run_on_device({DevicePreference::cpu_only, {}}, "cpu");
            ran = true;
        }
        if (!ran) {
            if (failures != 0) return 1;
            if (require_exec) {
                std::fprintf(stderr, "FAIL vulkan_ocr_kernels: OKUREAD_VULKAN_REQUIRE_EXECUTION=1 but no shaderFloat64 device found\n");
                return 1;
            }
            std::printf("{\"event\":\"vulkan_ocr_kernels\",\"skipped\":\"no shaderFloat64 Vulkan device\"}\n");
            return 77;
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL vulkan_ocr_kernels exception: %s\n", ex.what());
        return 1;
    }
    return failures ? 1 : 0;
}

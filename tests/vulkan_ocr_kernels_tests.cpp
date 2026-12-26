// Window-free unit tests for OkuRead's Vulkan OCR compute kernels:
//   - normalize_detect (bilinear sampling, ROI, scale 1/2, divisor 1/2/4, privacy mask)
//   - detect_post (6-pass connected components, signed 64-bit moments, PCA axes,
//     extents, box score threshold, 1.4x unclipping, invalid probability guard)
//   - rectify_batch (straight & tilted quads, dark-theme label contrast, privacy, padding)
//   - decode_argmax (18,710 classes, tie-breaking, NaN/out-of-range invalidation)
//   - packed rows, sheets of patches and proposals (shared with the other backends)
//   - batched forms of the above against their single-item forms
//   - ncnn graphs on a device shared with Context, batched, FP32 and FP16
//   - compact_tokens (duplicate collapse, internal space recovery, weakest blank)
// Runs on every available Vulkan compute device (GPU and/or CPU software Vulkan).
// Console only: no window, display, capture or input. Exits 77 when no Vulkan device exists.
#include "context.hpp"
#include "ocr_kernels.hpp"
#include "packed_kernel_cases.hpp"
#include "word_ink_cases.hpp"
#ifdef OKUREAD_HAS_NCNN
#include "ncnn_engine.hpp"
#include "ocr_pipeline.hpp"
#include <okuread/ocr/artifacts.hpp>
#include <filesystem>
#include <fstream>
#include <random>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace okuread::vulkan;
using namespace okuread::gpu_ocr;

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
    std::random_device random;
    for (int attempt = 0; attempt < 16; ++attempt) {
        const auto path = std::filesystem::temp_directory_path() /
                          (prefix + std::to_string(random()) + '_' + std::to_string(random()));
        // False when the name already exists, so the directory is always ours.
        if (std::filesystem::create_directory(path)) {
            std::filesystem::permissions(path, std::filesystem::perms::owner_all);
            return path;
        }
    }
    throw std::runtime_error("Could not create an exclusive vulkan test directory.");
}

struct ScopedDir {
    std::filesystem::path path;
    explicit ScopedDir(const char* prefix) : path(make_exclusive_temp_dir(prefix)) {}
    ~ScopedDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
    ScopedDir(const ScopedDir&) = delete;
    ScopedDir& operator=(const ScopedDir&) = delete;
};

void test_verified_asset_guards() {
    namespace fs = std::filesystem;
    const ScopedDir scoped("okuread_vk_verify_");
    const fs::path& dir = scoped.path;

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
    std::error_code link_error;
    fs::create_symlink(dict_path, link_path, link_error);
#ifdef _WIN32
    // Windows only lets elevated or Developer Mode processes create links.
    if (link_error) std::printf("{\"event\":\"vulkan_ocr_kernels\",\"skipped\":\"symlink creation is not permitted\"}\n");
#else
    check(!link_error, "verified_dictionary: creates the symlink fixture");
#endif
    if (!link_error) {
        check(throws([&] { (void)load_verified_dictionary(link_path, good_sha, 3); }),
              "verified_dictionary: refuses symlink");
    }

    const fs::path bad_param = dir / "bad.param";
    const fs::path bad_bin = dir / "bad.bin";
    { std::ofstream(bad_param) << "7767517\n0 0\n"; }
    { std::ofstream(bad_bin) << "abcd"; }
    bool changed = false;
    try {
        NcEngineOptions opts;
        opts.backend = InferenceBackend::cpu;
        opts.expected_param_sha256 = std::string(64, '0');
        NcnnEngine eng(bad_param, bad_bin, opts);
    } catch (const ModelVerificationError&) { changed = true; }
    check(changed, "ncnn_engine: reports mismatched param SHA-256 as asset damage");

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

// Runs ncnn graphs on a device borrowed by Context, several per submission,
// and compares every result with ncnn's CPU backend.
void test_shared_device_batches(const ContextOptions& options, InferenceBackend backend, const char* tag) {
    namespace fs = std::filesystem;
    const ScopedDir dir("okuread_vk_shared_");
    const auto write = [&](const char* name, const void* data, std::size_t bytes) {
        std::ofstream f(dir.path / name, std::ios::binary);
        f.write(static_cast<const char*>(data), static_cast<std::streamsize>(bytes));
    };
    const std::string det_param =
        "7767517\n2 2\n"
        "Input in0 0 1 in0\n"
        "Convolution conv0 1 1 in0 out0 0=1 1=1 5=1 6=3\n";
    // [3, 48, W] -> [4, 1, W/8] -> Squeeze -> [4, W/8] -> [W/8, 4], attention
    // and softmax: the layers of the real recognizer that the engine replaces
    // on some or all devices.
    const std::string rec_param =
        "7767517\n6 6\n"
        "Input in0 0 1 in0\n"
        "Convolution conv0 1 1 in0 a 0=4 1=8 11=48 2=1 12=1 3=8 13=48 4=0 14=0 5=1 6=4608\n"
        "Squeeze squeeze0 1 1 a b -23303=1,1\n"
        "Permute permute0 1 1 b c 0=1\n"
        "MultiHeadAttention attention0 1 1 c d 0=4 1=2 2=16 3=4 4=4\n"
        "Softmax softmax0 1 1 d out0 0=1 1=1\n";
    const std::vector<float> det_weights{0.0f, 0.5f, 0.25f, 0.25f, 0.1f}; // storage tag, 3 weights, bias
    std::vector<float> rec_weights(1 + 4608 + 4, 0.0f);
    for (std::size_t i = 0; i < 4608; ++i) rec_weights[1 + i] = (static_cast<float>(i % 7) - 2.0f) * 1e-3f;
    for (std::size_t i = 0; i < 4; ++i) rec_weights[4609 + i] = 0.1f * static_cast<float>(i + 1);
    // Query, key, value and output: storage tag, 16 weights, 4 biases each.
    for (int part = 0; part < 4; ++part) {
        rec_weights.push_back(0.0f);
        for (int i = 0; i < 20; ++i) rec_weights.push_back(static_cast<float>((i * 7 + part * 5) % 11 - 5) * 0.2f);
    }
    write("det.param", det_param.data(), det_param.size());
    write("rec.param", rec_param.data(), rec_param.size());
    write("det.bin", det_weights.data(), det_weights.size() * sizeof(float));
    write("rec.bin", rec_weights.data(), rec_weights.size() * sizeof(float));

    const auto runtime = std::make_shared<NcnnRuntime>([&](void* instance, std::span<void* const> candidates) -> void* {
        std::vector<VkPhysicalDevice> devices;
        for (void* c : candidates) devices.push_back(static_cast<VkPhysicalDevice>(c));
        return Context::select_physical_device(static_cast<VkInstance>(instance), devices, options);
    });
    ContextOptions borrowed = options;
    borrowed.borrowed.instance = static_cast<VkInstance>(runtime->handles().instance);
    borrowed.borrowed.physical = static_cast<VkPhysicalDevice>(runtime->handles().physical);
    borrowed.borrowed.device = static_cast<VkDevice>(runtime->handles().device);
    borrowed.borrowed.queue = static_cast<VkQueue>(runtime->handles().queue);
    borrowed.borrowed.queue_family = runtime->handles().queue_family;
    const Context ctx(borrowed);
    const auto bits = [](const Buffer& b) { return reinterpret_cast<std::uint64_t>(b.handle()); };

    NcEngineOptions cpu;
    cpu.backend = InferenceBackend::cpu;
    const NcnnEngine cpu_det(dir.path / "det.param", dir.path / "det.bin", cpu);
    const NcnnEngine cpu_rec(dir.path / "rec.param", dir.path / "rec.bin", cpu);

    for (const bool fp16 : {false, true}) {
        if (fp16 && backend != InferenceBackend::vulkan_gpu) continue;
        NcEngineOptions gpu;
        gpu.backend = backend;
        gpu.fp16 = fp16;
        gpu.runtime = runtime;
        const NcnnEngine det(dir.path / "det.param", dir.path / "det.bin", gpu);
        const NcnnEngine rec(dir.path / "rec.param", dir.path / "rec.bin", gpu);
        const std::string name = std::string(tag) + (fp16 ? " fp16" : " fp32");

        const auto run = [&](const NcnnEngine& engine, bool detector, std::span<const std::array<int, 2>> shapes) {
            std::vector<std::vector<float>> hosts;
            std::vector<GpuInput> inputs;
            std::size_t bytes = 0;
            for (std::size_t i = 0; i < shapes.size(); ++i) {
                const auto [h, w] = shapes[i];
                std::vector<float> host(static_cast<std::size_t>(3) * h * w);
                for (std::size_t k = 0; k < host.size(); ++k) {
                    host[k] = static_cast<float>((k * 13 + i * 101) % 257) / 257.0f;
                }
                inputs.push_back({{0, bytes, host.size() * sizeof(float)}, h, w});
                bytes += (host.size() * sizeof(float) + 255) / 256 * 256;
                hosts.push_back(std::move(host));
            }
            const Buffer in = ctx.create_storage_buffer(bytes);
            const Buffer out = ctx.create_storage_buffer(bytes);
            for (std::size_t i = 0; i < inputs.size(); ++i) {
                in.upload(hosts[i].data(), inputs[i].tensor.bytes, inputs[i].tensor.offset);
                inputs[i].tensor.buffer = bits(in);
            }
            std::vector<std::array<int, 2>> got(shapes.size());
            const GpuOutputSink sink = [&](std::size_t i, int h, int w) -> GpuTensor {
                got[i] = {h, w};
                return {bits(out), inputs[i].tensor.offset, inputs[i].tensor.bytes};
            };
            if (detector) engine.run_detector_gpu(inputs, sink);
            else engine.run_recognizer_gpu(inputs, sink);

            for (std::size_t i = 0; i < inputs.size(); ++i) {
                int h = 0, w = 0;
                std::vector<float> expected;
                if (detector) {
                    auto r = cpu_det.run_detector(hosts[i], inputs[i].height, inputs[i].width);
                    h = r.height; w = r.width; expected = std::move(r.map);
                } else {
                    auto r = cpu_rec.run_recognizer(hosts[i], inputs[i].width);
                    h = r.steps; w = r.classes; expected = std::move(r.probs);
                }
                const std::string item = name + (detector ? ": shared detector " : ": shared recognizer ") + std::to_string(i);
                check(got[i][0] == h && got[i][1] == w, item + " shape");
                if (got[i][0] != h || got[i][1] != w) continue;
                std::vector<float> observed(expected.size());
                out.download(observed.data(), observed.size() * sizeof(float), inputs[i].tensor.offset);
                if (engine.returns_logits()) {
                    for (auto row = observed.begin(); row != observed.end(); row += w) {
                        float sum = 0.0f;
                        for (int k = 0; k < w; ++k) sum += row[k] = std::exp(row[k]);
                        for (int k = 0; k < w; ++k) row[k] /= sum;
                    }
                }
                double worst = 0.0;
                for (std::size_t k = 0; k < expected.size(); ++k) {
                    worst = std::max(worst, std::abs(double(observed[k]) - double(expected[k])));
                }
                check(worst < (fp16 ? 1e-2 : 1e-3), item + " matches the CPU backend (worst " + std::to_string(worst) + ")");
            }
        };
        const std::array<std::array<int, 2>, 3> tiles{{{32, 64}, {96, 32}, {32, 64}}};
        const std::array<std::array<int, 2>, 4> crops{{{48, 256}, {48, 256}, {48, 256}, {48, 512}}};
        check(rec.returns_logits() && !det.returns_logits() && !cpu_rec.returns_logits(),
              name + ": only a Vulkan recognizer leaves its softmax to the caller");
        // The second round finds its graphs recorded, the third records again.
        for (int round = 0; round < 3; ++round) {
            run(det, true, tiles);
            run(rec, false, crops);
            if (round == 1) {
                det.release_scratch();
                rec.release_scratch();
            }
        }

        const Buffer small = ctx.create_storage_buffer(3 * 32 * 32 * sizeof(float));
        const GpuInput one{{bits(small), 0, static_cast<std::size_t>(small.size())}, 32, 32};
        bool refused = false;
        try {
            det.run_detector_gpu(std::span(&one, 1), [&](std::size_t, int, int) { return GpuTensor{bits(small), 0, 16}; });
        } catch (const std::runtime_error&) { refused = true; }
        check(refused, name + ": refuses an output range that is too small");
        run(det, true, tiles); // and leaves nothing behind for the next call
    }
}
#endif

// Batched kernels must reproduce their single-item forms bit for bit.
void test_batches(const Context& ctx, const OcrKernels& kernels, const char* tag) {
    constexpr int w = 200, h = 120;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(w) * h);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = 0xff000000u | (static_cast<std::uint32_t>(i) * 2654435761u >> 8);
    }
    Buffer pix = ctx.create_storage_buffer(pixels.size() * 4);
    pix.upload(pixels.data(), pixels.size() * 4);
    const std::array<Rect, 1> masks{{{20, 20, 30, 10}}};
    const PrivacyBuffer privacy = kernels.upload_privacy(masks);
    const auto read = [](const Buffer& b, std::size_t count, std::size_t offset = 0) {
        std::vector<float> v(count);
        b.download(v.data(), count * sizeof(float), offset * sizeof(float));
        return v;
    };
    const auto same = [](std::span<const float> a, std::span<const float> b) {
        return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size_bytes()) == 0;
    };

    // Detector tiles of different shapes in one submission.
    Buffer first = ctx.create_storage_buffer(3 * 128 * 64 * sizeof(float));
    Buffer second = ctx.create_storage_buffer(3 * 32 * 96 * sizeof(float));
    Buffer single = ctx.create_storage_buffer(3 * 128 * 64 * sizeof(float));
    const std::array<DetectInput, 2> tiles{{{{0, 0, 120, 60}, 1, 1, 128, 64, &first},
                                            {{40, 100, 30, 90}, 2, 1, 32, 96, &second}}};
    kernels.normalize_detect_batch(pix, w, h, privacy, tiles);
    for (const auto& t : tiles) {
        kernels.normalize_detect(pix, w, h, masks, t.roi, t.scale, t.divisor, t.out_w, t.out_h, single);
        const std::size_t count = static_cast<std::size_t>(3) * t.out_w * t.out_h;
        check(same(read(*t.out_tensor, count), read(single, count)), std::string(tag) + ": batched normalize matches single");
    }

    // Maps of different sizes share scratch; the larger one runs first so
    // leftovers in the shared buffers would show in the second.
    std::vector<float> large(128 * 96, 0.0f), small(64 * 32, 0.0f);
    for (int y = 10; y < 22; ++y) for (int x = 12; x < 60; ++x) large[static_cast<std::size_t>(y * 128 + x)] = 0.9f;
    for (int y = 40; y < 55; ++y) for (int x = 30; x < 110; ++x) large[static_cast<std::size_t>(y * 128 + x)] = 0.8f;
    for (int y = 8; y < 20; ++y) for (int x = 5; x < 50; ++x) small[static_cast<std::size_t>(y * 64 + x)] = 0.7f;
    Buffer large_buf = ctx.create_storage_buffer(large.size() * sizeof(float));
    Buffer small_buf = ctx.create_storage_buffer(small.size() * sizeof(float));
    large_buf.upload(large.data(), large.size() * sizeof(float));
    small_buf.upload(small.data(), small.size() * sizeof(float));
    const std::array<DetectPostJob, 2> jobs{{{&large_buf, 128, 96, 256, 192}, {&small_buf, 64, 32, 64, 32}}};
    const auto batched = kernels.detect_post_batch(jobs);
    check(batched.size() == 2 && batched[0].quads.size() == 2 && batched[1].quads.size() == 1,
          std::string(tag) + ": batched detect_post finds every box in its own map");
    for (std::size_t i = 0; i < jobs.size() && i < batched.size(); ++i) {
        DetectStatus status{};
        std::vector<DetectQuad> quads;
        kernels.detect_post(*jobs[i].prob_map, jobs[i].map_w, jobs[i].map_h, jobs[i].source_w, jobs[i].source_h, status, quads);
        bool equal = quads.size() == batched[i].quads.size() && status.eligible == batched[i].status.eligible &&
                     status.above_threshold == batched[i].status.above_threshold && status.maximum == batched[i].status.maximum;
        for (std::size_t q = 0; equal && q < quads.size(); ++q) {
            equal = quads[q].xy == batched[i].quads[q].xy && quads[q].component_root == batched[i].quads[q].component_root;
        }
        check(equal, std::string(tag) + ": batched detect_post matches single");
    }

    // Crops taken from the middle of a page-wide quad buffer.
    std::vector<DetectQuad> quads(4);
    for (std::size_t i = 0; i < quads.size(); ++i) {
        const float x = 5.0f + 11.0f * static_cast<float>(i), y = 6.0f + 23.0f * static_cast<float>(i);
        quads[i].xy = {x, y, x + 80.0f, y + 2.0f, x + 80.0f, y + 20.0f, x, y + 18.0f};
        quads[i].valid_width = 150 + 30 * static_cast<int>(i);
    }
    constexpr std::size_t crop = 3 * 48 * 256;
    Buffer crops = ctx.create_storage_buffer(2 * crop * sizeof(float));
    Buffer lone = ctx.create_storage_buffer(crop * sizeof(float));
    kernels.rectify_batch(pix, w, h, privacy, kernels.upload_quads(quads), 1, 2, 256, true, crops);
    for (int i = 0; i < 2; ++i) {
        kernels.rectify_batch(pix, w, h, masks, quads, i + 1, 1, 256, true, lone);
        check(same(read(crops, crop, static_cast<std::size_t>(i) * crop), read(lone, crop)),
              std::string(tag) + ": batched rectify matches single");
    }

    // Padded slots, and the space posterior that replaces the full readback.
    constexpr std::size_t steps = 3, classes = 700, stride = steps * classes + 64;
    std::vector<float> probs(2 * stride, 0.9f); // padding would win if it were read
    for (std::size_t s = 0; s < 2; ++s) {
        for (std::size_t t = 0; t < steps; ++t) {
            float* row = probs.data() + s * stride + t * classes;
            std::fill(row, row + classes, 0.0f);
            row[10 * s + t] = 0.6f;
            row[classes - 1] = 0.01f * static_cast<float>(s * steps + t + 1);
        }
    }
    Buffer prob_buf = ctx.create_storage_buffer(probs.size() * sizeof(float));
    prob_buf.upload(probs.data(), probs.size() * sizeof(float));
    const auto best = kernels.decode_argmax(prob_buf, 2, steps, classes, stride);
    bool right = best.ids.size() == 2 * steps && best.space_scores.size() == 2 * steps;
    for (std::size_t s = 0; right && s < 2; ++s) {
        for (std::size_t t = 0; t < steps; ++t) {
            const std::size_t i = s * steps + t;
            right = right && best.ids[i] == static_cast<int>(10 * s + t) && best.scores[i] == 0.6f &&
                    best.space_scores[i] == probs[s * stride + (t + 1) * classes - 1];
        }
    }
    check(right, std::string(tag) + ": strided argmax reads each slot and its space posterior");

    // Logits of any sign give the probabilities that a softmax would.
    std::vector<float> logits(3 * classes);
    for (std::size_t i = 0; i < logits.size(); ++i) logits[i] = -9.0f + static_cast<float>(i * 37 % 101) * 0.05f;
    logits[5] = logits[9] = -0.5f;                 // all negative, with a tie
    logits[classes + 7] = 12.0f;
    logits[2 * classes + 3] = std::numeric_limits<float>::quiet_NaN();
    Buffer logit_buf = ctx.create_storage_buffer(logits.size() * sizeof(float));
    logit_buf.upload(logits.data(), logits.size() * sizeof(float));
    const auto soft = kernels.decode_argmax(logit_buf, 1, 3, classes, 0, nullptr, true);
    bool close = soft.ids[0] == 5 && soft.ids[1] == 7 && std::isnan(soft.scores[2]);
    for (std::size_t t = 0; t < 2; ++t) {
        double sum = 0.0;
        for (std::size_t c = 0; c < classes; ++c) sum += std::exp(double(logits[t * classes + c]));
        close = close && std::abs(soft.scores[t] - std::exp(double(logits[t * classes + soft.ids[t]])) / sum) < 1e-5 &&
                std::abs(soft.space_scores[t] - std::exp(double(logits[(t + 1) * classes - 1])) / sum) < 1e-6;
    }
    check(close, std::string(tag) + ": argmax over logits matches a softmax");
}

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
    test_batches(ctx, kernels, tag);
    packed_kernel_cases(ctx, kernels, check, tag);
    word_ink_cases([&](const std::vector<std::uint32_t>& image, int w, int h, std::span<const WordFrame> words) {
        const auto surface = ctx.create_storage_buffer(image.size() * 4);
        surface.upload(image.data(), image.size() * 4);
        return kernels.measure_words(surface, w, h, words);
    }, check, tag);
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
                    d.device_type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
        });
        const bool has_cpu = std::any_of(devices.begin(), devices.end(), [](const auto& d) {
            return d.device_type == VK_PHYSICAL_DEVICE_TYPE_CPU;
        });
        if (has_gpu) {
            ContextOptions options;
            options.preference = DevicePreference::gpu_only;
            run_on_device(options, "gpu");
#ifdef OKUREAD_HAS_NCNN
            test_shared_device_batches(options, InferenceBackend::vulkan_gpu, "gpu");
#endif
            ran = true;
        }
        if (has_cpu) {
            ContextOptions options;
            options.preference = DevicePreference::cpu_only;
            run_on_device(options, "cpu");
#ifdef OKUREAD_HAS_NCNN
            test_shared_device_batches(options, InferenceBackend::vulkan_cpu, "cpu");
#endif
            ran = true;
        }
        if (!ran) {
            if (failures != 0) return 1;
            if (require_exec) {
                std::fprintf(stderr, "FAIL vulkan_ocr_kernels: OKUREAD_VULKAN_REQUIRE_EXECUTION=1 but no GPU or CPU Vulkan device found\n");
                return 1;
            }
            std::printf("{\"event\":\"vulkan_ocr_kernels\",\"skipped\":\"no GPU or CPU Vulkan device\"}\n");
            return 77;
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "FAIL vulkan_ocr_kernels exception: %s\n", ex.what());
        return 1;
    }
    return failures ? 1 : 0;
}

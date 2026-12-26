// Standalone offscreen GPU OCR runner for generated or
// explicitly supplied local BGRA8 fixtures. No window, display, or capture.
#include "ocr_pipeline.hpp"
#ifdef OKUREAD_USE_DIRECTML
#include "model_pins.hpp"
#include <okuread/ocr/install_paths.hpp>
#endif
#include "snapshot_native.hpp"
#include "worker_snapshot_wire.hpp"
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

std::string json_escape(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out.push_back(static_cast<char>(c));
            }
        }
    }
    return out;
}

std::string utf16_to_utf8(okuread::text_view units) {
    std::string out;
    out.reserve(units.size());
    for (std::size_t i = 0; i < units.size(); ++i) {
        std::uint32_t cp = static_cast<std::uint16_t>(units[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units.size()) {
            const std::uint32_t low = static_cast<std::uint16_t>(units[i + 1]);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                ++i;
            }
        }
        if (cp < 0x80) {
            out.push_back(static_cast<char>(cp));
        } else if (cp < 0x800) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp < 0x10000) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
}

} // namespace

int main(int argc, char** argv) {
    using namespace okuread::gpu_ocr;
    OcrPipelineConfig cfg;
#ifdef OKUREAD_USE_DIRECTML
    using namespace okuread::directml;
    const auto models = okuread::installation::module_directory() / "models";
    bool trim_after_page = false;
    cfg.detector = models / "directml/det.onnx";
    cfg.recognizer = models / "directml/rec.onnx";
    cfg.tiny_detector = models / "directml/det-tiny.onnx";
    cfg.small_recognizer = models / "directml/rec-small.onnx";
    cfg.dictionary = models / "rec/medium/dictionary.bin";
#else
    using namespace okuread::vulkan;
    std::filesystem::path manifest_path;
    std::string manifest_sha256;
    std::string det_key = "det/medium";
    std::string rec_key = "rec/medium";
#endif
    std::filesystem::path bgra_path;
    std::filesystem::path batch_path;
    int width = 0, height = 0, scale = 2;
    bool normalize_labels = true;
    bool emit_decoded = false;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        auto next = [&](const char* flag) -> std::string_view {
            if (i + 1 >= argc) throw std::invalid_argument(std::string("Missing value for ") + flag);
            return argv[++i];
        };
#ifdef OKUREAD_USE_DIRECTML
        if (arg == "--serial") cfg.budget_mib = 0;
        else if (arg == "--trim-after-page") trim_after_page = true;
        else if (arg == "--budget-mib") cfg.budget_mib = std::stoul(std::string(next("--budget-mib")));
#else
        if (arg == "--manifest") manifest_path = next("--manifest");
        else if (arg == "--manifest-sha256") manifest_sha256 = std::string(next("--manifest-sha256"));
        else if (arg == "--det-key") det_key = std::string(next("--det-key"));
        else if (arg == "--rec-key") rec_key = std::string(next("--rec-key"));
        else if (arg == "--det-param") cfg.det_param = next("--det-param");
        else if (arg == "--det-bin") cfg.det_bin = next("--det-bin");
        else if (arg == "--rec-param") cfg.rec_param = next("--rec-param");
        else if (arg == "--rec-bin") cfg.rec_bin = next("--rec-bin");
        else if (arg == "--dict") cfg.dictionary = next("--dict");
        else if (arg == "--allow-unpinned-models") cfg.allow_unpinned_models = true;
#endif
        else if (arg == "--emit-decoded") emit_decoded = true;
        else if (arg == "--bgra") bgra_path = next("--bgra");
        else if (arg == "--batch") batch_path = next("--batch");
        else if (arg == "--width") width = std::stoi(std::string(next("--width")));
        else if (arg == "--height") height = std::stoi(std::string(next("--height")));
        else if (arg == "--scale") scale = std::stoi(std::string(next("--scale")));
        else if (arg == "--no-normalize-labels") normalize_labels = false;
#ifndef OKUREAD_USE_DIRECTML
        else if (arg == "--fp32") cfg.fp16 = false;
        else if (arg == "--backend") {
            const auto b = next("--backend");
            if (b == "vulkan-gpu") {
                cfg.vulkan_preference = DevicePreference::gpu_only;
                cfg.inference_backend = InferenceBackend::vulkan_gpu;
            } else if (b == "vulkan-cpu") {
                cfg.vulkan_preference = DevicePreference::cpu_only;
                cfg.inference_backend = InferenceBackend::vulkan_cpu;
            } else if (b == "cpu") {
                cfg.vulkan_preference = DevicePreference::prefer_gpu;
                cfg.inference_backend = InferenceBackend::cpu;
            } else {
                std::fprintf(stderr, "Unknown backend: %.*s\n", int(b.size()), b.data());
                return 2;
            }
        }
#endif
        else {
            std::fprintf(stderr, "Unknown option: %.*s\n", int(arg.size()), arg.data());
            return 2;
        }
    }

    if (batch_path.empty() && (bgra_path.empty() || width < 1 || height < 1)) {
#ifdef OKUREAD_USE_DIRECTML
        std::fprintf(stderr, "Usage: %s --batch LIST [--serial | --budget-mib MIB] [--trim-after-page] [--emit-decoded]\n", argv[0]);
#else
        std::fprintf(stderr, "Usage: %s (--manifest M [--det-key det/medium --rec-key rec/medium] | "
                             "--det-param P --det-bin B --rec-param P --rec-bin B --allow-unpinned-models) --dict D "
                             "(--bgra FILE --width W --height H | --batch LIST) [--scale 1|2] "
                             "[--backend vulkan-gpu|vulkan-cpu|cpu] [--fp32] [--emit-decoded]\n",
                     argv[0]);
#endif
        return 2;
    }

    try {
#ifndef OKUREAD_USE_DIRECTML
        if (!manifest_path.empty()) {
            load_ncnn_manifest(manifest_path, det_key, rec_key, cfg, manifest_sha256, "rec/small", "det/tiny");
        }
#endif
        OcrPipeline pipeline(cfg);
        auto run_one = [&](const std::string& name, const std::filesystem::path& path, int w, int h) {
            if (w < 1 || h < 1 || w > 16384 || h > 16384) {
                throw std::invalid_argument("Invalid BGRA fixture dimensions for: " + name);
            }
            const std::uint64_t expected_u64 =
                static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) * 4ULL;
            constexpr std::uint64_t kMaxBgraBytes = 128ULL * 1024ULL * 1024ULL;
            if (expected_u64 > kMaxBgraBytes) {
                throw std::invalid_argument("BGRA fixture exceeds 128 MiB bound: " + name);
            }
            const std::size_t expected_bytes = static_cast<std::size_t>(expected_u64);
            std::ifstream f(path, std::ios::binary | std::ios::ate);
            if (!f) throw std::runtime_error("Cannot open BGRA fixture: " + path.string());
            const auto pos = f.tellg();
            if (pos < 0 || static_cast<std::uint64_t>(pos) < expected_u64) {
                throw std::runtime_error("BGRA fixture is smaller than width*height*4: " + path.string());
            }
            f.seekg(0);
            std::vector<std::uint8_t> pixels(expected_bytes);
            if (!f.read(reinterpret_cast<char*>(pixels.data()), static_cast<std::streamsize>(expected_bytes))) {
                throw std::runtime_error("Incomplete read from BGRA fixture: " + path.string());
            }
            const auto result = pipeline.analyze_bgra(pixels, w, h, {}, scale, normalize_labels);

            std::string decoded_verified;
            std::string decoded_all;
            std::string oan1_document;
            unsigned verified_words = 0;
            unsigned uncertain_words = 0;
            if (emit_decoded) {
                const std::vector<okuread::prototype::WorkerSnapshotPage> pages{{{0, 0, w, h}, result.words}};
                const okuread::prototype::WorkerSnapshotMetrics metrics{
                    result.timing.total_ms, expected_u64, 0.0, 0.0, false, 0};
                const auto pkt = okuread::prototype::encode_worker_snapshot_packet({1, 1}, pages, metrics);
                const auto parsed = okuread::prototype::parse_worker_packet(pkt);
                okuread::prototype::ipc::Reader r{parsed.payload};
                const auto snap = okuread::native_decode::decode_snapshot(r);
                decoded_verified = utf16_to_utf8(okuread::native_decode::reading_text(snap, false));
                decoded_all = utf16_to_utf8(okuread::native_decode::reading_text(snap, true));
                const auto oan1 = okuread::native_decode::encode_app_stdout(snap, /*best_effort=*/false);
                if (oan1.code != 0 || oan1.bytes.size() < sizeof(okuread::native_decode::Oan1Header)) {
                    throw std::runtime_error("OAN1 encoding failed for decoded GPU snapshot.");
                }
                okuread::native_decode::Oan1Header hdr{};
                std::memcpy(&hdr, oan1.bytes.data(), sizeof(hdr));
                verified_words = hdr.words;
                uncertain_words = hdr.uncertain;
                okuread::text_string doc(hdr.document_characters, okuread::text_unit{});
                std::memcpy(doc.data(), oan1.bytes.data() + sizeof(hdr) + hdr.source_bytes,
                            hdr.document_characters * okuread::native_snapshot_wire::document_character_bytes);
                oan1_document = utf16_to_utf8(doc);
            }

            std::printf("{\"name\":\"%s\",\"scale\":%d,\"tiles\":%d,"
                        "\"compute_device\":\"%s\",\"inference_device\":\"%s\","
                        "\"det_param_sha256\":\"%s\",\"det_bin_sha256\":\"%s\","
                        "\"rec_param_sha256\":\"%s\",\"rec_bin_sha256\":\"%s\","
                        "\"words\":%zu,\"det_calls\":%d,\"rec_calls\":%d,\"det_batches\":%d,\"rec_batches\":%d,"
                        "\"timing\":{\"upload_ms\":%.2f,\"det_pre_ms\":%.2f,\"det_infer_ms\":%.2f,"
                        "\"det_post_ms\":%.2f,\"rec_pre_ms\":%.2f,\"rec_infer_ms\":%.2f,"
                        "\"rec_post_ms\":%.2f,\"total_ms\":%.2f},"
                        "\"text\":\"%s\"",
                        json_escape(name).c_str(), scale, result.detector_tiles,
                        json_escape(pipeline.compute_device().name).c_str(),
#ifdef OKUREAD_USE_DIRECTML
                        json_escape(pipeline.compute_device().name).c_str(),
                        "", kDetectorPin.data(), "", kRecognizerPin.data(),
#else
                        json_escape(pipeline.inference_device()).c_str(),
                        pipeline.det_param_sha256().c_str(),
                        pipeline.det_bin_sha256().c_str(),
                        pipeline.rec_param_sha256().c_str(),
                        pipeline.rec_bin_sha256().c_str(),
#endif
                        result.words.size(), result.detector_calls, result.recognizer_calls,
                        result.detector_batches, result.recognizer_batches,
                        result.timing.upload_ms, result.timing.det_pre_ms, result.timing.det_infer_ms,
                        result.timing.det_post_ms, result.timing.rec_pre_ms, result.timing.rec_infer_ms,
                        result.timing.rec_post_ms, result.timing.total_ms,
                        json_escape(result.reading_text).c_str());
            if (emit_decoded) {
                std::printf(",\"verified_words\":%u,\"uncertain_words\":%u,"
                            "\"decoded_verified\":\"%s\",\"decoded_all\":\"%s\",\"oan1_document\":\"%s\"",
                            verified_words, uncertain_words,
                            json_escape(decoded_verified).c_str(),
                            json_escape(decoded_all).c_str(),
                            json_escape(oan1_document).c_str());
            }
#ifdef OKUREAD_USE_DIRECTML
            std::printf(",\"resident_bytes\":%llu", static_cast<unsigned long long>(pipeline.context().resident_bytes()));
            if (trim_after_page) {
                const bool retained = pipeline.trim_to_budget();
                std::printf(",\"retained\":%s,\"trimmed_bytes\":%llu", retained ? "true" : "false",
                            static_cast<unsigned long long>(pipeline.context().resident_bytes()));
            }
#endif
            std::printf("}\n");
            std::fflush(stdout);
        };

        if (!batch_path.empty()) {
            std::ifstream file_stream;
            if (batch_path != "-") file_stream.open(batch_path);
            std::istream& bf = batch_path == "-" ? std::cin : file_stream;
            if (!bf) throw std::runtime_error("Cannot open batch list.");
            std::string name, file;
            int w = 0, h = 0;
            while (bf >> name >> w >> h && std::getline(bf >> std::ws, file)) {
                run_one(name, file, w, h);
            }
        } else {
            run_one(bgra_path.filename().string(), bgra_path, width, height);
        }
        return 0;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "ERROR: %s\n", ex.what());
        return 1;
    }
}

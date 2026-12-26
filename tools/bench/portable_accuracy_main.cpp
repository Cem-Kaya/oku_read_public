// Read document accuracy and timing of the portable pipeline (DirectML, Vulkan
// or CPU build). Speaks the ORA1/ORS2 protocol of ocr_accuracy_main.cpp, so
// the same images, scoring and paired drivers serve every backend. Pixels
// arrive on a pipe. Nothing is captured, shown or written to disk.
#include "accuracy_pipe.hpp"
#include "ocr_pipeline.hpp"
#if defined(OKUREAD_USE_CPU)
#include "../../src/cpu/model_pins.hpp"
#elif defined(OKUREAD_USE_DIRECTML)
#include "../../src/directml/model_pins.hpp"
#else
#include "../../src/vulkan/model_pins.hpp"
#endif
#include "snapshot_native.hpp"
#include "snapshot_wire.hpp"
#include "worker_snapshot_wire.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <algorithm>
#include <cstdio>
#include <string>

namespace okuread::bench
{
namespace
{
using gpu_ocr::OcrPageResult;
using gpu_ocr::OcrPipeline;

// Medium detector, Medium recognizer, Tiny detector, Small recognizer.
// Zeros stand for a model that this build does not load.
using Identities = std::array<std::string, 4>;

gpu_ocr::OcrPipelineConfig configuration(Identities &models)
{
    const auto root = installation::module_directory() / "models";
    gpu_ocr::OcrPipelineConfig config;
    models.fill(std::string(64, '0'));
#ifdef OKUREAD_USE_ORT
#ifdef OKUREAD_USE_CPU
    using namespace okuread::cpu;
    config.detector = root / "det/medium/inference.onnx";
    config.recognizer = root / "rec/medium/inference.onnx";
    config.small_recognizer = root / "rec/small/inference.onnx";
    config.tiny_detector = root / "det/tiny/inference.onnx";
#else
    using namespace okuread::directml;
    config.detector = root / "directml/det.onnx";
    config.recognizer = root / "directml/rec.onnx";
    config.small_recognizer = root / "directml/rec-small.onnx";
    config.tiny_detector = root / "directml/det-tiny.onnx";
    // The setting that the app sends to its worker, to measure small budgets.
    if (char mib[8]{}; GetEnvironmentVariableA("OKUREAD_BENCH_BUDGET_MIB", mib, sizeof(mib)))
        config.budget_mib = std::stoul(mib);
#endif
    models[0] = kDetectorPin;
    models[1] = kRecognizerPin;
#else
    load_ncnn_manifest(root / "ncnn/manifest.json", "det/medium", "rec/medium", config, vulkan::kManifestSha256, "rec/small", "det/tiny");
    models[0] = config.det_bin_sha256;
    models[1] = config.rec_bin_sha256;
#endif
    config.dictionary = root / "rec/medium/dictionary.bin";
    return config;
}

// What the worker does after a read. False means it would unload the models.
bool retain([[maybe_unused]] OcrPipeline &pipeline)
{
#ifdef OKUREAD_USE_DIRECTML
    return pipeline.trim_to_budget();
#else
    return true;
#endif
}

struct Reading
{
    text_string document;
    Size recognized{}, uncertain{}, words{}, lines{}, curved{};
};

// The worker's packet and the app's decoder, so the score covers what the
// reader sees rather than the pipeline's own word list.
Reading read_document(const OcrPageResult &page, int width, int height, Size index)
{
    const std::vector<prototype::WorkerSnapshotPage> pages{{{0, 0, width, height}, page.words}};
    const auto packet = prototype::encode_worker_snapshot_payload({1, index + 1}, pages, {});
    prototype::ipc::Reader reader{packet.bytes};
    const auto encoded = native_decode::encode_app_stdout(native_decode::decode_snapshot(reader));
    if (encoded.code) throw std::runtime_error("Document exceeds bound");
    auto update = native_app::native_snapshot(encoded.bytes);
    Reading result{std::move(update.document.value()), update.recognized, update.uncertain,
                   update.document_words, update.document_lines};
    result.curved = static_cast<Size>(std::ranges::count_if(page.words, [](const auto &w) { return w.from_curve; }));
    return result;
}

double ms(std::uint64_t ns) { return static_cast<double>(ns) / 1e6; }

int run(int argc, char **argv)
{
    Size repeats{};
    if (argc != 5 || !pipe_only() || std::string_view(argv[1]) != "extra" || std::string_view(argv[2]) != "fp16" ||
        !parse_repeats(argv[3], repeats) || std::string_view(argv[4]) != "default") return 2;
    unsigned stage = 10;
    try
    {
        const auto count = read_count(0x3141524f); // ORA1
        const auto start = Clock::now();
        Identities models;
        OcrPipeline pipeline(configuration(models));
        const auto setup_ns = elapsed_ns(start);
        const std::array<Size, 2> header{0x3253524f, count}; // ORS2
        write_pipe(header.data(), sizeof(header));
        for (const auto &sha : models) write_pipe(sha.data(), 64);
        constexpr std::array<std::uint8_t, 4> fp16{2, 2, 2, 2};
        write_pipe(fp16.data(), sizeof(fp16));
        write_pipe(&repeats, sizeof(repeats));
        write_pipe(&setup_ns, sizeof(setup_ns));

        std::uint64_t remaining = 128ULL << 20;
        std::vector<Latency> samples;
        std::array<std::array<std::uint64_t, 2>, 4> inputs{}; // tiles and crops per model, in header order
        for (Size i = 0; i < count; ++i)
        {
            stage = 20 + i;
            const auto image = read_image(remaining);
            const int width = static_cast<int>(image.width), height = static_cast<int>(image.height);
            const auto pixels = pipeline.context().create_storage_buffer(image.pixels.size());
            pixels.upload(image.pixels.data(), image.pixels.size());
#ifdef OKUREAD_USE_DIRECTML
            pipeline.context().wait_idle(); // the upload is not part of a read
#endif
            // The first read compiles graphs for new shapes. Its document is
            // scored and its time goes to stderr. Only later reads are samples.
            Reading first;
            Latency cold{};
            OcrPageResult page;
            Size different{};
            bool retained = true;
            for (Size read = 0; read <= repeats; ++read)
            {
                auto &sample = read ? samples.emplace_back() : cold;
                const auto begin = Clock::now();
                page = pipeline.analyze_buffer(pixels, width, height);
                sample[0] = elapsed_ns(begin);
                auto reading = read_document(page, width, height, i);
                retained = retain(pipeline) && retained;
                sample[1] = elapsed_ns(begin);
                inputs[0][0] += page.detector_calls;
                inputs[1][0] += page.recognizer_calls;
                if (!read) first = std::move(reading);
                else different += reading.document != first.document;
            }
            const std::array<Size, 7> record{i, first.recognized, first.uncertain, first.words, first.lines,
                                             first.curved, static_cast<Size>(first.document.size())};
            write_pipe(record.data(), sizeof(record));
            write_pipe(first.document.data(), record.back() * 2);
            const auto &t = page.timing;
            std::uint64_t resident{};
#ifdef OKUREAD_USE_DIRECTML
            resident = pipeline.context().resident_bytes() >> 20;
#endif
            std::fprintf(stderr, "{\"page\":%u,\"width\":%d,\"height\":%d,\"cold_ms\":%.2f,\"tiles\":%d,\"crops\":%d,"
                "\"tile_batches\":%d,\"crop_batches\":%d,\"last_ms\":[%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f],"
                "\"resident_mib\":%llu,\"retained\":%s,\"different_repeats\":%u}\n",
                i, width, height, ms(cold[0]), page.detector_calls, page.recognizer_calls, page.detector_batches,
                page.recognizer_batches, t.det_pre_ms, t.det_infer_ms, t.det_post_ms, t.rec_pre_ms, t.rec_infer_ms,
                t.rec_post_ms, t.total_ms, static_cast<unsigned long long>(resident), retained ? "true" : "false", different);
        }
        write_pipe(samples.data(), static_cast<DWORD>(samples.size() * sizeof(Latency)));
        write_pipe("RUN1", 4);
        write_pipe(inputs.data(), sizeof(inputs));
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "error: %s\n", error.what());
        return static_cast<int>(stage);
    }
}
} // namespace
} // namespace okuread::bench

int main(int argc, char **argv) { return okuread::bench::run(argc, argv); }

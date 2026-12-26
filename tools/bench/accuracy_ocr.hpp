#pragma once
// Both on-demand measurements submit identical BGRA fixtures to the production
// GPU pipeline, worker serialization and native snapshot decoder.
#include "accuracy_pipe.hpp"
#include "pipeline.hpp"
#include "candidate_geometry.hpp"
#include "compact_retries.hpp"
#include "snapshot_native.hpp"
#include "snapshot_wire.hpp"
#include "worker_word_wire.hpp"
#include <okuread/ocr/install_paths.hpp>
#include <cstdio>
#include <optional>
#include <string_view>
#include <utility>

namespace okuread::bench
{
using namespace okuread::prototype;
struct Fixture
{
    cudaStream_t stream;
    cudaArray_t array{};
    cudaSurfaceObject_t surface{};
    int width{}, height{};

    void upload(const Image &input)
    {
        width = static_cast<int>(input.width);
        height = static_cast<int>(input.height);
        const cudaChannelFormatDesc format{8, 8, 8, 8, cudaChannelFormatKindUnsigned};
        check(cudaMallocArray(&array, &format, width, height, cudaArraySurfaceLoadStore), "benchmark_image");
        check(cudaMemcpy2DToArrayAsync(array, 0, 0, input.pixels.data(), width * 4, width * 4, height,
                                       cudaMemcpyHostToDevice, stream), "benchmark_upload");
        cudaResourceDesc resource{};
        resource.resType = cudaResourceTypeArray;
        resource.res.array.array = array;
        check(cudaCreateSurfaceObject(&surface, &resource), "benchmark_surface");
    }
    gpu::Image view() const { return {surface, width, height, 0, 80, nullptr, 0}; }
    ~Fixture()
    {
        check(cudaStreamSynchronize(stream), "benchmark_drain");
        if (surface) check(cudaDestroySurfaceObject(surface), "benchmark_surface_release");
        if (array) check(cudaFreeArray(array), "benchmark_image_release");
    }
};

struct Snapshot
{
    reading_fixture::RefreshUpdate update;
    Size curved;
};

// First four counters are logical detection/recognition calls (fresh,
// refreshed). The following two groups count actual engine launches in
// model_plans order. Read the counters outside both timing intervals.
using RefreshCalls = std::array<Size, 12>;
// Optional REC1 records contain wall nanoseconds, three inference durations
// in nanoseconds, then launch counts in Small, Medium, Medium retry order.
using RecognitionSample = std::array<std::uint64_t, 7>;
inline std::array<std::uint64_t, 4> launches(const Pipeline &pipeline)
{
    const auto plans = pipeline.model_plans();
    std::array<std::uint64_t, 4> result{};
    for (std::size_t i = 0; i < plans.size(); ++i)
        result[i] = plans[i].plain + plans[i].replays;
    return result;
}

// A refresh keeps the last frame of a label that moved less than half a pixel
// and reads each new label among fewer neighbours. Word edges and faint marks
// may then differ slightly from reading the whole page again. The words may not.
template<class Words>
void require_same_reading(const Words &fresh, const Words &refreshed, const char *kind)
{
    const auto same_place = [](const auto &a, const auto &b) {
        const auto x = bounds(a.quad.data()), y = bounds(b.quad.data());
        const auto shared = intersection(x, y);
        return shared * 2 >= area(x) + area(y) - shared;
    };
    std::vector<bool> used(refreshed.size());
    std::size_t same{};
    for (const auto &word : fresh)
        for (std::size_t i = 0; i < refreshed.size(); ++i)
            if (!used[i] && refreshed[i].text == word.text && same_place(word, refreshed[i]))
            {
                used[i] = true;
                ++same;
                break;
            }
    const auto different = std::max(fresh.size(), refreshed.size()) - same;
    if (different) std::fprintf(stderr, "%s changed %zu of %zu words\n", kind, different, fresh.size());
    if (different > 4 + fresh.size() / 50) throw std::runtime_error("A later read changed the reading");
}

inline Snapshot recognize(Pipeline &pipeline, Size index, const Image &input, Size repeats,
                          std::uint64_t &epoch, std::vector<Latency> &samples, const Fixture *seed,
                          RefreshCalls &calls, std::vector<RecognitionSample> *profiles)
{
    Fixture image{pipeline.stream()};
    image.upload(input);
    const auto w = image.width, h = image.height;
    pipeline.wait(); // Exclude the fixture upload from every sample.
    std::vector<Word> reference;
    const auto read = [&](Latency &sample, bool refresh, bool measured) {
        // Ordinary reads always start cold. For refreshes only, populate a
        // new epoch from the original desktop before each measured edit.
        pipeline.verified_cache_epoch(++epoch);
        if (refresh)
        {
            const auto prior = pipeline.analyze(seed->view(), {}, 2, [] { return false; }, [](const std::string &) {});
            pipeline.wait();
            pipeline.create_spare_contexts(repeats != 0);
            if (!prior.complete || prior.cancelled) throw std::runtime_error("Incomplete refresh seed");
        }
        PipelineTiming timing{};
        const auto before = seed || profiles ? launches(pipeline) : std::array<std::uint64_t, 4>{};
        const auto start = Clock::now();
        const auto result = pipeline.analyze(image.view(), {}, 2,
                                              [] { return false; }, [](const std::string &) {},
                                              true, {}, {}, profiles ? &timing : nullptr);
        pipeline.wait();
        sample[0] = elapsed_ns(start);
        // The worker does this after every request, one context at a time. Timed
        // repetitions must match each other exactly and stand for a long
        // session, so they get every context as soon as a read could use it.
        pipeline.create_spare_contexts(repeats != 0);
        if (!result.complete || result.cancelled || result.words.size() > 32768)
            throw std::runtime_error("Incomplete analysis");

        // Mirror the worker's single-monitor result, including geometry and style.
        // The native export groups accepted words into the actual reading order.
        ipc::Writer packet;
        packet.token({1, index + 1});
        packet.value(1U);
        packet.value(0);
        packet.value(0);
        packet.value(w);
        packet.value(h);
        packet.value(static_cast<Size>(result.words.size()));
        Size curved{};
        for (const auto &word : result.words)
        {
            append_worker_word(packet, word, w, h);
            if (word.from_curve) ++curved;
        }
        packet.value(0.);
        packet.value(std::uint64_t{});
        packet.value(0.);
        packet.value(0.);
        packet.value(0U);
        packet.value(0U);
        append_worker_words_style_trailer(packet, result.words);
        append_worker_words_cover_trailer(packet, result.words);
        ipc::Reader reader{packet.bytes};
        auto encoded = okuread::native_decode::encode_app_stdout(okuread::native_decode::decode_snapshot(reader));
        if (encoded.code) throw std::runtime_error("Document exceeds bound");

        Snapshot snapshot{native_app::native_snapshot(encoded.bytes), curved};
        sample[1] = elapsed_ns(start);
        const auto after = seed || profiles ? launches(pipeline) : std::array<std::uint64_t, 4>{};
        if (profiles && measured)
        {
            const auto &s = timing.small_recognition;
            const auto &m = timing.medium_recognition;
            const auto &r = timing.medium_retry;
            if (after[3] - before[3] != s.calls || after[1] - before[1] != m.calls + r.calls ||
                s.calls + m.calls + r.calls != result.recognizer_calls)
                throw std::runtime_error("Incomplete recognition timing");
            const auto ns = [](double ms) { return static_cast<std::uint64_t>(ms * 1e6 + .5); };
            profiles->push_back({ns(timing.primary_ms + timing.fallback_ms), ns(s.gpu_ms), ns(m.gpu_ms),
                                 ns(r.gpu_ms), s.calls, m.calls, r.calls});
        }
        if (seed)
        {
            for (std::size_t i = 0; i < after.size(); ++i)
            {
                auto &total = calls[(refresh ? 8 : 4) + i];
                const auto delta = after[i] - before[i];
                if (delta > UINT32_MAX - total) throw std::runtime_error("Invalid engine launch totals");
                total += static_cast<Size>(delta);
            }
            calls[refresh ? 2 : 0] += result.detector_calls;
            calls[refresh ? 3 : 1] += result.recognizer_calls;
            // Compare outside the timer, including uncertain words.
            if (!refresh) reference = result.words;
            else require_same_reading(reference, result.words, "Refresh");
        }
        return snapshot;
    };
    Latency warmup{};
    auto first = read(warmup, false, false);
    // Its short batches ran at full size: a recognizer keeps further batch
    // sizes only once a read has asked for them. Later reads can round
    // differently, so they must match each other exactly, and this one by text
    // and place.
    const auto cold = reference;
    std::optional<Snapshot> later;
    // A zero-timing refresh run still checks one seeded read against fresh OCR.
    const Size checks = seed && !repeats ? 1 : repeats;
    for (Size n = 0; n < checks; ++n)
    {
        auto again = read(repeats ? samples.emplace_back() : warmup, seed != nullptr, true);
        // Score what a refresh shows, not the fresh read it stands in for.
        if (seed && !n) first = std::move(again);
        else if (!seed && !n)
        {
            require_same_reading(cold, reference, "Second read");
            later = std::move(again);
        }
        else if (const auto &same = later ? *later : first;
                 same.update.document != again.update.document || same.curved != again.curved)
            throw std::runtime_error("Read document changed between timing repetitions");
    }
    return first;
}

template<class Consume>
int run_ocr(int argc, char **argv, Size input_magic, Size output_magic, Consume consume)
{
    if (argc < 5 || argc > 9 || !pipe_only()) return 2;
    int next = 5;
    const auto take = [&](std::string_view flag) {
        if (next >= argc || std::string_view(argv[next]) != flag) return false;
        ++next;
        return true;
    };
    const bool refresh = take("--refresh");
    const bool profile = take("--profile-recognition");
    const bool compact = take("--compact-retries");
    const bool build_only = take("--prepare-only");
    const bool prepare = take("--prepare-missing");
    const std::string_view mode(argv[1]);
    const bool extra = mode == "extra";
    const std::string_view request(argv[2]), runs(argv[3]), replay(argv[4]);
    Size repeats{};
    if ((!extra && (mode != "medium" || compact)) || next != argc ||
        (request != "preferred" && request != "fp16" && request != "fp32" && request != "tf32") ||
        !parse_repeats(runs, repeats) || (profile && !repeats) || (compact && prepare) ||
        (build_only && (!compact || refresh || repeats)) ||
        (replay != "default" && replay != "off")) return 2;
    const auto precision = request == "fp32" ? EnginePrecision::diagnostic_fp32 :
                           request == "tf32" ? EnginePrecision::diagnostic_tf32 : EnginePrecision::preferred;
    unsigned stage = 10;
    try
    {
        const auto count = build_only ? 0U : read_count(input_magic);
        stage = 11;
        select_device(0);
        if (GetEnvironmentVariableW(L"NVIDIA_TF32_OVERRIDE", nullptr, 0)) return 14;
        stage = 12;
        if (build_only)
        {
            // A TensorRT builder can retain workspace for the lifetime of its
            // process. Prepare serially, then let a clean worker check residency.
            // The preparation process receives no pixels and never runs inference.
            Stream stream;
            const auto data = okuread::installation::data_root();
            const auto load = [&](bool detect, bool tiny, bool small, EngineProfile variant) {
                Engine engine(data, detect, 0, stream.get(), false, [] { return false; }, [](const std::string &) {},
                              precision, nullptr, true, {}, tiny, small, nullptr, nullptr, nullptr, variant);
                stream.wait();
            };
            load(true, false, false, EngineProfile::standard);
            load(false, false, false, EngineProfile::standard);
            load(true, true, false, EngineProfile::standard);
            load(false, false, true, EngineProfile::standard);
            load(false, false, false, EngineProfile::compact_retry);
            return 0;
        }
        const auto start = Clock::now();
        Pipeline pipeline(okuread::installation::data_root(), 0, [](const std::string &) {}, nullptr,
                          StreamPriority::normal, [] { return false; }, true, prepare, {},
                          1536ULL * 1024 * 1024, extra, precision,
                          compact ? EngineProfile::compact_retry : EngineProfile::standard);
        // The application can proceed at full width if the specialization
        // is unavailable. A requested comparison must fail before any reads.
        if (compact && pipeline.compact_retry_plan().precision == PlanPrecision::absent) return 17;
        if (replay == "off") pipeline.disable_replay_before_inference();
        pipeline.wait();
        const auto setup_ns = elapsed_ns(start);
        const auto plans = pipeline.model_plans();
        std::array<PlanPrecision, 4> actual{};
        const std::array<Size, 2> header{output_magic, count};
        write_pipe(header.data(), sizeof(header));
        for (std::size_t i = 0; i < plans.size(); ++i)
        {
            // Optional engines can be declined at runtime. Never label that
            // fallback as a measurement of the extra-model configuration.
            const bool loaded = i < 2 || extra;
            if (plans[i].sha256.size() != (loaded ? 64U : 0U)) return 13;
            actual[i] = plans[i].precision;
            if (loaded && ((request == "fp16" && actual[i] != PlanPrecision::native_fp16) ||
                           (request == "fp32" && actual[i] != PlanPrecision::strict_fp32) ||
                           (request == "tf32" && actual[i] != PlanPrecision::tf32_allowed))) return 14;
            constexpr std::array<char, 64> empty{};
            write_pipe(loaded ? plans[i].sha256.data() : empty.data(), 64);
        }
        write_pipe(actual.data(), sizeof(actual));
        write_pipe(&repeats, sizeof(repeats));
        write_pipe(&setup_ns, sizeof(setup_ns));
        std::uint64_t remaining = 128ULL * 1024 * 1024;
        std::uint64_t epoch{};
        std::vector<Latency> samples;
        std::vector<RecognitionSample> profiles;
        if (profile) profiles.reserve(count * repeats);
        samples.reserve(count * repeats);
        Fixture seed{pipeline.stream()};
        std::vector<RefreshCalls> calls(count);
        for (Size i = 0; i < count; ++i)
        {
            stage = 20 + i;
            const auto image = read_image(remaining);
            if (refresh && i == 0) seed.upload(image);
            consume(i, image, recognize(pipeline, i, image, repeats, epoch, samples, refresh ? &seed : nullptr,
                                        calls[i], profile ? &profiles : nullptr), repeats);
        }
        if (refresh)
        {
            write_pipe("RFR2", 4);
            write_pipe(calls.data(), static_cast<DWORD>(calls.size() * sizeof(RefreshCalls)));
        }
        if (profile)
        {
            if (profiles.size() != samples.size()) return 16;
            write_pipe("REC1", 4);
            write_pipe(profiles.data(), static_cast<DWORD>(profiles.size() * sizeof(RecognitionSample)));
        }
        write_pipe(samples.data(), static_cast<DWORD>(samples.size() * sizeof(Latency)));
        // Count actual launches, including warm-ups. A loaded optional plan
        // may legitimately receive no work on a particular set of images.
        write_pipe("RUN1", 4);
        for (const auto &plan : pipeline.model_plans())
        {
            if (plan.replays && (replay == "off" || plan.precision != PlanPrecision::native_fp16)) return 15;
            const std::array<std::uint64_t, 2> launches{plan.plain, plan.replays};
            write_pipe(launches.data(), sizeof(launches));
        }
        if (compact)
        {
            const auto plan = pipeline.compact_retry_plan();
            if (plan.sha256.size() != 64 || plan.precision != actual[1] || plan.sha256 == plans[1].sha256)
                return 17;
            // This activity is a subset of the Medium counters in RUN1.
            write_pipe("SCR2", 4);
            write_pipe(plan.sha256.data(), 64);
            const std::array<Size, 5> shape{static_cast<Size>(plan.precision), compact_retries::input_width,
                                            compact_retries::readout_width, compact_retries::valid_limit,
                                            compact_retries::batch};
            write_pipe(shape.data(), sizeof(shape));
            const auto stats = pipeline.compact_retry_stats();
            const std::array<std::uint64_t, 8> totals{plan.plain, plan.replays, stats.rows, stats.cache_hits,
                stats.rechecks, stats.setup_ns, stats.observed_bytes, stats.replay_reservation_bytes};
            write_pipe(totals.data(), sizeof(totals));
        }
        return 0;
    }
    catch (const std::exception &error)
    {
        std::fprintf(stderr, "snapshot_error=%u\n", okuread::native_decode::snapshot_error_code(error.what()));
        return static_cast<int>(stage);
    }
    catch (...)
    {
        // Keep filenames, model errors and user-supplied text out of logs.
        return static_cast<int>(stage);
    }
}
} // namespace okuread::bench

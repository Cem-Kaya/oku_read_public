#pragma once
#include "proposal_bound.hpp"
#include "recognition_words.hpp"
#include <array>
#include <cstdint>

namespace okuread::prototype {

struct PackPolicy {
    static constexpr int regular_gap=32, regular_columns=640;
    int gap{-1}, row_crops{}, row_columns{regular_columns}, dense_crops{dense_run_minimum};
    bool medium{}, small_runs{}, compact_labels{};
};
struct RoutePolicy {
    bool enabled{};
    ScaleRouteRule rule;
};

struct AnalyzeOptions {
    bool diagnostic_trace{};
    bool profile_oriented_ink{};
    bool seam_windows_enabled{true};
    bool pack_seam_windows{true};
    bool blank_veto{true};
    bool audit_blanks{};
    bool probability_evidence{};
    bool fast_detector_post{true};
    bool rec_unpadded{};
    bool buckets{};
    bool retry_parity{};
    bool test_bad_count{};
    bool bucket_trace{};
    unsigned diagnosis_limit{};
    unsigned retry_batch{gpu::recognition_batch};
    PackPolicy pack;
    RoutePolicy route;
    static AnalyzeOptions from_env();

    // Options that can change source results or the inference path. Timing and
    // logging are observers. Fault injection must hit an existing cache entry.
    constexpr auto cache_fields() const noexcept {
        using Field=std::uint64_t;
        const auto& rule=route.rule;
        return std::to_array<Field>({
            seam_windows_enabled,pack_seam_windows,blank_veto,fast_detector_post,
            buckets,retry_parity,diagnosis_limit,audit_blanks,probability_evidence,
            diagnostic_trace,retry_batch,rec_unpadded,
            Field(pack.gap+1),Field(pack.row_crops),Field(pack.row_columns),Field(pack.dense_crops),
            pack.medium,pack.small_runs,pack.compact_labels,
            route.enabled,Field(rule.height),Field(rule.halo),rule.tiles,rule.tall_tiles,rule.mixed,Field(rule.floor)
        });
    }
};

// A pass may use a different model, but it must see the same request options.
// The private parity run compares with a batch-one reference. Tracing alone
// still permits label sampling, but needs the original unshared call order.
struct RecognitionPass {
    bool routed{}, compact_medium{}, regional_reuse{}, ahead{}, testing{}, cache_enabled{};
};

struct RecognitionModes {
    bool routed{}, buckets{}, packed{}, fixed_batch{}, retry_batched{}, pad_retry{};
    bool pack_labels{}, reuse_regions{}, share_medium{}, compact_retries{}, packed_retries{};
    int retry_batch_limit{};
};

inline RecognitionModes recognition_modes(const AnalyzeOptions& opts, RecognitionPass pass) {
    RecognitionModes mode;
    mode.routed=pass.routed;
    mode.buckets=pass.testing && opts.buckets;
    if(mode.buckets && (pass.cache_enabled || pass.ahead))
        throw std::runtime_error("Bucket experiment requires fresh serial inference.");
    const bool regular=!mode.buckets && !pass.ahead;
    mode.packed=regular && opts.pack.gap>=0;
    mode.fixed_batch=regular && !opts.rec_unpadded;
    mode.retry_batched=opts.retry_batch>1;
    // Batch-one parity still runs a full comparison batch.
    mode.retry_batch_limit=mode.retry_batched?static_cast<int>(opts.retry_batch):gpu::recognition_batch;
    mode.pad_retry=mode.fixed_batch && !opts.diagnosis_limit && mode.retry_batch_limit==gpu::recognition_batch;
    const bool fixed_retries=mode.pad_retry && mode.retry_batched;
    const bool ordinary=pass.routed && !opts.retry_parity && !opts.audit_blanks && !opts.probability_evidence;
    mode.pack_labels=ordinary && fixed_retries && mode.packed && opts.pack.compact_labels && !pass.compact_medium;
    mode.reuse_regions=ordinary && mode.fixed_batch && pass.regional_reuse && !opts.diagnostic_trace;
    mode.share_medium=ordinary && fixed_retries && !opts.pack.medium && !pass.testing && !opts.diagnostic_trace;
    mode.compact_retries=fixed_retries && !opts.retry_parity && pass.compact_medium;
    mode.packed_retries=mode.packed && opts.pack.medium && mode.retry_batched && !opts.diagnosis_limit;
    return mode;
}
}

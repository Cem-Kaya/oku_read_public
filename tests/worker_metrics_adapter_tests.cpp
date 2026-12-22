// Window-free checks of the numeric OCR frame-adapter extension of worker
// metrics: no GPU, capture, windows, input, settings or Magnifier access.
// The adapter values are synthetic, never real LUIDs.
#include "protocol.hpp"
#include <cstdio>
#include <initializer_list>
#include <stdexcept>

namespace
{
using okuread::RequestToken;
using okuread::prototype::ipc::Reader;
using okuread::prototype::ipc::WorkerTiming;
using okuread::prototype::ipc::Writer;

unsigned failures{}, checks{};
void check(bool passed, const char *what, int line)
{
    ++checks;
    if (passed)
        return;
    ++failures;
    std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(condition) check((condition), #condition, __LINE__)

constexpr RequestToken token{21, 8};
// Token, every phase, then monitors, detector and recognizer calls.
constexpr size_t base_bytes = 16 + WorkerTiming::phase_count * 8 + 12;
constexpr size_t triple_bytes = 12;

WorkerTiming read(const Writer &packet)
{
    Reader reader{packet.bytes};
    if (reader.token() != token)
        throw std::runtime_error("Synthetic metrics token changed.");
    return WorkerTiming::decode(reader);
}
bool invalid(const Writer &packet)
{
    try
    {
        (void)read(packet);
    }
    catch (const std::runtime_error &)
    {
        return true;
    }
    return false;
}
// A packet with a hand-written adapter block after a zero capture triple.
Writer crafted(std::uint32_t monitors, std::uint32_t tag, std::uint32_t count, std::initializer_list<std::uint64_t> luids)
{
    WorkerTiming base;
    base.monitors = monitors;
    auto packet = base.encode_for(token);
    for (int i = 0; i < 3; ++i)
        packet.value(std::uint32_t{});
    packet.value(tag);
    packet.value(count);
    for (const auto luid : luids)
        packet.value(luid);
    return packet;
}

void legacy_encodings_stay_unchanged()
{
    WorkerTiming m;
    m.monitors = 2;
    m.detector_calls = 7;
    const auto plain = m.encode_for(token);
    CHECK(plain.bytes.size() == base_bytes);
    const auto decoded = read(plain);
    CHECK(decoded.frame_adapter_count == 0 && decoded.detector_calls == 7 && decoded.monitors == 2);
    m.hybrid_monitors = 1;
    const auto hybrid = m.encode_for(token);
    CHECK(hybrid.bytes.size() == base_bytes + triple_bytes);
    CHECK(read(hybrid).hybrid_monitors == 1 && read(hybrid).frame_adapter_count == 0);
    // A zero capture triple alone is still not a canonical encoding.
    WorkerTiming zero;
    zero.monitors = 1;
    auto padded = zero.encode_for(token);
    for (int i = 0; i < 3; ++i)
        padded.value(std::uint32_t{});
    CHECK(invalid(padded));
}

void unique_adapters_round_trip()
{
    WorkerTiming m;
    m.monitors = 4;
    m.add_frame_adapter(0); // No adapter: ignored.
    m.add_frame_adapter(0x0000000100002000ULL);
    m.add_frame_adapter(0xffffffff00000010ULL); // Negative LUID HighPart.
    m.add_frame_adapter(0x0000000100002000ULL); // A second monitor on the same GPU.
    CHECK(m.frame_adapter_count == 2);
    const auto packet = m.encode_for(token);
    CHECK(packet.bytes.size() == base_bytes + triple_bytes + 8 + 2 * 8);
    const auto decoded = read(packet);
    CHECK(decoded.frame_adapter_count == 2);
    CHECK(decoded.frame_adapters[0] == 0x0000000100002000ULL && decoded.frame_adapters[1] == 0xffffffff00000010ULL);
    CHECK(decoded.frame_adapters[2] == 0 && decoded.hybrid_monitors == 0 && decoded.capture_failure_stage == 0);

    // A capture failure keeps its stage and HRESULT next to the adapters.
    m.hybrid_monitors = 1;
    m.capture_failure_stage = 4;
    m.capture_hresult = 0x887a0026;
    const auto failure = read(m.encode_for(token));
    CHECK(failure.frame_adapter_count == 2 && failure.hybrid_monitors == 1);
    CHECK(failure.capture_failure_stage == 4 && failure.capture_hresult == 0x887a0026);

    // Bounded to the monitor limit, with later adapters dropped.
    WorkerTiming many;
    many.monitors = okuread::snapshot_limits::monitors;
    for (std::uint64_t i = 1; i <= okuread::snapshot_limits::monitors + 4; ++i)
        many.add_frame_adapter(i);
    CHECK(many.frame_adapter_count == okuread::snapshot_limits::monitors);
    CHECK(read(many.encode_for(token)).frame_adapters.back() == okuread::snapshot_limits::monitors);
}

void malformed_adapters_fail_closed()
{
    const auto tag = WorkerTiming::frame_adapter_tag;
    CHECK(!invalid(crafted(2, tag, 2, {5, 6})));
    CHECK(invalid(crafted(2, tag ^ 1, 2, {5, 6})));  // Unknown block.
    CHECK(invalid(crafted(2, tag, 0, {})));          // Empty block.
    CHECK(invalid(crafted(1, tag, 2, {5, 6})));      // More GPUs than monitors.
    CHECK(invalid(crafted(32, tag, 33, {})));        // Past the bound.
    CHECK(invalid(crafted(2, tag, 2, {5, 5})));      // Repeated adapter.
    CHECK(invalid(crafted(2, tag, 2, {5, 0})));      // No adapter.
    CHECK(invalid(crafted(2, tag, 2, {5})));         // Truncated list.
    auto extra = crafted(2, tag, 1, {5});
    extra.value(std::uint64_t{9});
    CHECK(invalid(extra)); // Trailing value.
    auto partial = crafted(2, tag, 1, {5});
    partial.bytes.pop_back();
    CHECK(invalid(partial));
    auto half_tag = crafted(2, tag, 1, {5});
    half_tag.bytes.resize(base_bytes + triple_bytes + 2);
    CHECK(invalid(half_tag));

    // The worker cannot send a malformed list either.
    WorkerTiming m;
    m.monitors = 2;
    m.frame_adapter_count = 2;
    m.frame_adapters[0] = m.frame_adapters[1] = 5;
    bool refused{};
    try
    {
        (void)m.encode_for(token);
    }
    catch (const std::invalid_argument &)
    {
        refused = true;
    }
    CHECK(refused);
    m.monitors = 1;
    m.frame_adapters[1] = 6;
    refused = false;
    try
    {
        (void)m.encode_for(token);
    }
    catch (const std::invalid_argument &)
    {
        refused = true;
    }
    CHECK(refused);
    m.frame_adapter_count = 1;
    m.frame_adapters[1] = 0;
    m.frame_adapters[2] = 7; // A value past the count.
    refused = false;
    try
    {
        (void)m.encode_for(token);
    }
    catch (const std::invalid_argument &)
    {
        refused = true;
    }
    CHECK(refused);
}
} // namespace

int main()
{
    legacy_encodings_stay_unchanged();
    unique_adapters_round_trip();
    malformed_adapters_fail_closed();
    if (failures)
    {
        std::printf("{\"event\":\"worker_metrics_adapters\",\"passed\":false,\"checks\":%u,\"failures\":%u}\n", checks,
                    failures);
        return 1;
    }
    std::printf("{\"event\":\"worker_metrics_adapters\",\"passed\":true,\"checks\":%u,\"capture_used\":false}\n", checks);
    return 0;
}

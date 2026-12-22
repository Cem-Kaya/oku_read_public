#pragma once
// Portable, CUDA-free, Vulkan-free ORP3 worker snapshot packet encoder and
// framing helper shared across Linux workers and cross-platform CPU tests.
#include "ocr_word.hpp"
#include "protocol.hpp"
#include "worker_word_wire.hpp"
#include <okuread/display/geometry.hpp>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace okuread::prototype {

struct WorkerSnapshotPage {
    Rect desktop;
    std::vector<Word> words;
};

struct WorkerSnapshotMetrics {
    double elapsed_ms{};
    std::uint64_t copy_bytes{};
    double gpu_copy_ms{};
    double copy_receipt_ms{};
    bool copy_timestamps{};
    unsigned masked_monitors{};
};

inline ipc::Writer encode_worker_snapshot_payload(RequestToken token,
                                                  std::span<const WorkerSnapshotPage> pages,
                                                  const WorkerSnapshotMetrics& metrics) {
    if (pages.empty() || pages.size() > snapshot_limits::monitors) {
        throw std::invalid_argument("Invalid snapshot monitor count.");
    }
    ipc::Writer w;
    w.token(token);
    w.value(static_cast<std::uint32_t>(pages.size()));
    std::size_t total_words = 0;
    for (const auto& page : pages) {
        const auto right64 = static_cast<std::int64_t>(page.desktop.x) + static_cast<std::int64_t>(page.desktop.width);
        const auto bottom64 = static_cast<std::int64_t>(page.desktop.y) + static_cast<std::int64_t>(page.desktop.height);
        if (!page.desktop.valid() ||
            page.desktop.width > snapshot_limits::display_extent ||
            page.desktop.height > snapshot_limits::display_extent ||
            right64 > std::numeric_limits<int>::max() ||
            bottom64 > std::numeric_limits<int>::max() ||
            page.desktop.x < std::numeric_limits<int>::min() + snapshot_limits::display_extent ||
            page.desktop.y < std::numeric_limits<int>::min() + snapshot_limits::display_extent) {
            throw std::invalid_argument("Invalid snapshot display bounds.");
        }
        if (page.words.size() > snapshot_limits::words_per_display ||
            total_words + page.words.size() > snapshot_limits::recognized_words) {
            throw std::length_error("Snapshot text exceeds the result bound.");
        }
        total_words += page.words.size();
        w.value(page.desktop.x);
        w.value(page.desktop.y);
        w.value(page.desktop.width);
        w.value(page.desktop.height);
        w.value(static_cast<std::uint32_t>(page.words.size()));
        for (const auto& word : page.words) {
            append_worker_word(w, word, page.desktop.width, page.desktop.height);
        }
    }
    w.value(metrics.elapsed_ms);
    w.value(metrics.copy_bytes);
    w.value(metrics.gpu_copy_ms);
    w.value(metrics.copy_receipt_ms);
    w.value(static_cast<std::uint32_t>(metrics.copy_timestamps ? 1u : 0u));
    w.value(metrics.masked_monitors);

    // Optional trailers in decoder-required order: word styles, then ink covers.
    bool any_style = false;
    for (const auto& page : pages) {
        for (const auto& word : page.words) {
            if (!worker_word_style(word).is_default()) {
                any_style = true;
                break;
            }
        }
        if (any_style) break;
    }
    if (any_style && w.bytes.size() + 4 + 4 * total_words <= ipc::maximum_payload) {
        w.value(worker_style_magic);
        for (const auto& page : pages) {
            for (const auto& word : page.words) {
                w.value(pack_word_style(worker_word_style(word)));
            }
        }
    }
    append_worker_cover_entries(w, total_words, [&](const auto& visit) {
        for (const auto& page : pages) {
            for (const auto& word : page.words) visit(word);
        }
    });
    return w;
}

inline std::vector<std::byte> encode_worker_snapshot_packet(RequestToken token,
                                                            std::span<const WorkerSnapshotPage> pages,
                                                            const WorkerSnapshotMetrics& metrics) {
    return ipc::packet(ipc::Kind::result, encode_worker_snapshot_payload(token, pages, metrics));
}

// UTF-8-safe byte truncation so failure messages never split a multi-byte scalar.
inline std::string truncate_utf8_bytes(std::string_view text, std::size_t max_bytes) {
    if (text.size() <= max_bytes) return std::string(text);
    std::size_t n = max_bytes;
    while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0u) == 0x80u) {
        --n;
    }
    return std::string(text.substr(0, n));
}

inline std::vector<std::byte> encode_worker_failure_packet(RequestToken token,
                                                           const std::string& message) {
    ipc::Writer w;
    w.token(token);
    w.text(truncate_utf8_bytes(message, 8192));
    return ipc::packet(ipc::Kind::failure, w);
}

struct FramedWorkerPacket {
    ipc::Kind kind{};
    std::span<const std::byte> payload;
};

inline FramedWorkerPacket parse_worker_packet(std::span<const std::byte> framed) {
    if (framed.size() < sizeof(ipc::Header)) {
        throw std::runtime_error("Truncated worker message.");
    }
    ipc::Header header{};
    std::memcpy(&header, framed.data(), sizeof(header));
    if (header.magic != ipc::magic || header.bytes > ipc::maximum_payload ||
        framed.size() != sizeof(ipc::Header) + header.bytes) {
        throw std::runtime_error("Invalid worker packet.");
    }
    return {static_cast<ipc::Kind>(header.kind), framed.subspan(sizeof(ipc::Header), header.bytes)};
}

} // namespace okuread::prototype

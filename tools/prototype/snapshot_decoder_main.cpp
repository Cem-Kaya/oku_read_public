// Pure-Win32 sacrificial snapshot decoder. Drop-in replacement for the
// broker's decoder process (baseline: oku_read_snapshot_check.exe, Qt):
// every broker-facing mode below is byte-identical to that qualified
// oracle, which stays in the tree as the independent test oracle.
// Recognized text exists only in memory and on the stdout pipe; --stdin
// emits numeric metadata only. No window is ever created.
//
//   --native-app-stdout          fresh one-shot (broker normal path)
//   --native-app-delayed-stdout  same + isolated-test-desktop gate + 300 ms
//                                stall (broker cancellation fixture)
//   --stdin                      numeric decode diagnostic
//   --self-test                  generated-payload self-check
//   --native-stdout              count + UTF-16 reading document
//   --native-source-line-stdout  one flat OLS1 line diagnostic
//   --native-source-lines-stdout [--retain-readable]
//                                OLS batch + stderr coverage counts
//   --native-app-resident        length-framed loop (see
//                                snapshot_decoder_protocol.hpp)
// --trace-play is oracle-only and returns 77 here, as does any unknown or
// duplicated argument, mirroring the oracle's argument rules.
#include "snapshot_native.hpp"
#include "snapshot_decoder_protocol.hpp"
#include "isolated_desktop.hpp"
#include <windows.h>
#include <cstdio>
#include <string>
#include <string_view>

namespace {
using namespace okuread::native_decode;
using namespace okuread::prototype;

bool write_all(const void* data, std::size_t size) {
    const auto* cursor = static_cast<const std::byte*>(data);
    while (size) {
        DWORD done{};
        if (!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), cursor,
                       static_cast<DWORD>(std::min<std::size_t>(size, 65536)), &done, nullptr) || !done)
            return false;
        cursor += done;
        size -= done;
    }
    return true;
}

// Reads exactly size bytes. Returns the count actually read so the resident
// loop can tell a clean frame-boundary EOF (0) from a torn frame.
std::size_t read_up_to(void* data, std::size_t size) {
    auto* cursor = static_cast<std::byte*>(data);
    std::size_t total{};
    while (total < size) {
        DWORD got{};
        if (!ReadFile(GetStdHandle(STD_INPUT_HANDLE), cursor + total,
                      static_cast<DWORD>(std::min<std::size_t>(size - total, 65536)), &got, nullptr) || !got)
            break;
        total += got;
    }
    return total;
}

// Mirrors the oracle's bounded stdin read: exit 2 as soon as the payload
// bound is exceeded, without draining the pipe.
std::optional<std::vector<std::byte>> read_stdin_bounded() {
    std::vector<std::byte> bytes;
    std::array<std::byte, 65536> chunk{};
    DWORD got{};
    while (ReadFile(GetStdHandle(STD_INPUT_HANDLE), chunk.data(), static_cast<DWORD>(chunk.size()), &got, nullptr) && got) {
        if (bytes.size() + got > ipc::maximum_payload) return std::nullopt;
        bytes.insert(bytes.end(), chunk.begin(), chunk.begin() + got);
    }
    return bytes;
}

ipc::Writer generated(float x = 10.F, std::string text = "Generated", float confidence = .99F) {
    ipc::Writer w;
    w.token({1, 1});
    w.value(1U);
    for (const int n : {0, 0, 640, 480}) w.value(n);
    w.value(1U);
    w.text(text);
    for (const float n : {x, 10.F, 120.F, 10.F, 120.F, 40.F, 10.F, 40.F}) w.value(n);
    w.value(confidence);
    w.value(8U);
    w.value(0U);
    w.value(0U);
    w.value(0xffffffU);
    w.value(1U);
    w.value(0.F);
    w.value(1.);
    w.value(std::uint64_t{});
    w.value(0.);
    w.value(0.);
    w.value(1U);
    w.value(0U);
    return w;
}
unsigned validate_generated(const ipc::Writer& w) {
    ipc::Reader reader{w.bytes};
    try {
        const auto value = decode_snapshot(reader);
        return value.pages.size() == 1 && value.pages[0].words.size() == 1 ? 0 : 99;
    } catch (const std::exception& error) {
        return snapshot_error_code(error.what());
    }
}

int resident() {
    for (;;) {
        std::uint32_t length{};
        const auto header_read = read_up_to(&length, sizeof(length));
        if (header_read == 0) return 0;                    // broker Close: clean EOF
        if (header_read != sizeof(length)) return 2;       // torn frame header
        if (length > ipc::maximum_payload) return 2;       // cannot resynchronize
        // Fresh allocation per request: no recognized text or payload bytes
        // survive into the next request, even in spare vector capacity.
        std::vector<std::byte> bytes(length);
        if (read_up_to(bytes.data(), length) != length) return 2;
        std::uint32_t failure{};
        std::vector<std::byte> response;
        try {
            ipc::Reader reader{bytes};
            const auto value = decode_snapshot(reader);
            auto out = encode_app_stdout(value);
            if (out.code != 0) failure = resident_document_too_large;
            else response = std::move(out.bytes);
        } catch (...) {
            failure = resident_decode_failure; // per-request; resident survives
        }
        if (failure) {
            if (!write_all(&failure, sizeof(failure))) return 1;
            continue;
        }
        const auto size = static_cast<std::uint32_t>(response.size());
        if (!write_all(&size, sizeof(size)) || !write_all(response.data(), response.size())) return 1;
    }
}
std::string format_coverage_line(const Coverage& c) {
    char buf[1024]{};
    const int n = std::snprintf(
        buf, sizeof(buf),
        "{\"event\":\"native_source_coverage\",\"monitors\":%u,\"recognized_words\":%u,\"displayed_words\":%u,"
        "\"displayed_lines\":%u,\"uncertain_words\":%u,\"geometry_words\":%u,\"ink_words\":%u,\"curved_words\":%u,"
        "\"rotated_words\":%u,\"unsupported_token_words\":%u,\"invalid_box_words\":%u,\"overlap_words\":%u,"
        "\"budget_words\":%u,\"omitted_words\":%u,\"reading_only_words\":%u,\"reading_only_ink_words\":%u,"
        "\"reading_only_curved_words\":%u,\"reading_only_rotated_words\":%u}\r\n",
        c.monitors, c.recognized_words, c.displayed_words, c.displayed_lines, c.uncertain_words,
        c.geometry_words, c.ink_words, c.curved_words, c.rotated_words, c.unsupported_token_words,
        c.invalid_box_words, c.overlap_words, c.budget_words, c.omitted_words(), c.reading_only_words,
        c.reading_only_ink_words, c.reading_only_curved_words, c.reading_only_rotated_words);
    return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string{};
}

struct BatchReply {
    std::uint32_t exit_code{};
    std::vector<std::byte> out;
    std::string err;
};

BatchReply run_mode_bytes(std::uint32_t mode_id, const std::vector<std::byte>& bytes) {
    BatchReply reply;
    const bool app_stdout = mode_id == 0;
    const bool stdin_mode = mode_id == 1;
    const bool native_stdout = mode_id == 2;
    const bool native_source = mode_id == 3;
    const bool native_batch = mode_id == 4 || mode_id == 5;
    const bool retain_readable = mode_id == 5;
    if (!app_stdout && !stdin_mode && !native_stdout && !native_source && !native_batch) {
        reply.exit_code = 77;
        return reply;
    }
    ipc::Reader reader{bytes};
    try {
        const auto value = decode_snapshot(reader);
        std::size_t words{}, characters{};
        for (const auto& page : value.pages)
            for (const auto& word : page.words) { ++words; characters += word.text.size(); }
        if (app_stdout) {
            auto out = encode_app_stdout(value);
            reply.exit_code = static_cast<std::uint32_t>(out.code);
            if (out.code == 0) reply.out = std::move(out.bytes);
            return reply;
        }
        if (native_source || native_batch) {
            if (native_batch) {
                const auto exported = export_source_lines(value, retain_readable);
                reply.err = format_coverage_line(exported.coverage);
                reply.out = okuread::reading_fixture::encode_source_lines(exported.batch);
            } else {
                reply.out = source_line(value);
            }
            reply.exit_code = 0;
            return reply;
        }
        if (native_stdout) {
            std::size_t accepted{};
            for (const auto& page : value.pages)
                for (const auto& word : page.words) accepted += word.can_read() ? 1 : 0;
            if (!accepted) { reply.exit_code = 2; return reply; }
            const auto document = std::wstring(L"Screen snapshot \u2014 capture and OCR are stopped\n") +
                                  reading_text(value, false);
            if (document.size() > maximum_document_characters) { reply.exit_code = 2; return reply; }
            const auto count = static_cast<std::uint32_t>(document.size());
            reply.out.resize(sizeof(count) + document.size() * sizeof(wchar_t));
            std::memcpy(reply.out.data(), &count, sizeof(count));
            std::memcpy(reply.out.data() + sizeof(count), document.data(), document.size() * sizeof(wchar_t));
            reply.exit_code = 0;
            return reply;
        }
        char buf[512]{};
        const int n = std::snprintf(
            buf, sizeof(buf),
            "{\"event\":\"native_snapshot_decode\",\"passed\":true,\"monitors\":%zu,\"words\":%zu,\"characters\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\r\n",
            value.pages.size(), words, characters, bytes.size());
        if (n > 0) {
            reply.out.resize(static_cast<std::size_t>(n));
            std::memcpy(reply.out.data(), buf, static_cast<std::size_t>(n));
        }
        reply.exit_code = 0;
        return reply;
    } catch (const std::exception& error) {
        reply.exit_code = 1;
        if (stdin_mode) {
            char buf[512]{};
            const int n = std::snprintf(
                buf, sizeof(buf),
                "{\"event\":\"native_snapshot_decode\",\"passed\":false,\"error_code\":%u,\"offset\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\r\n",
                snapshot_error_code(error.what()), reader.offset, bytes.size());
            if (n > 0) {
                reply.out.resize(static_cast<std::size_t>(n));
                std::memcpy(reply.out.data(), buf, static_cast<std::size_t>(n));
            }
        }
        return reply;
    }
}

int differential_batch() {
    for (;;) {
        std::uint32_t header[2]{};
        const auto got = read_up_to(header, sizeof(header));
        if (got == 0) return 0;
        if (got != sizeof(header)) return 2;
        const auto mode_id = header[0], length = header[1];
        if (length > ipc::maximum_payload) return 2;
        std::vector<std::byte> bytes(length);
        if (length && read_up_to(bytes.data(), length) != length) return 2;
        const auto reply = run_mode_bytes(mode_id, bytes);
        const std::uint32_t resp[3]{
            reply.exit_code,
            static_cast<std::uint32_t>(reply.out.size()),
            static_cast<std::uint32_t>(reply.err.size()),
        };
        if (!write_all(resp, sizeof(resp))) return 1;
        if (!reply.out.empty() && !write_all(reply.out.data(), reply.out.size())) return 1;
        if (!reply.err.empty() && !write_all(reply.err.data(), reply.err.size())) return 1;
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 4) return 77;
    bool retain_readable{};
    for (int i = 2; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--retain-readable" && !retain_readable) retain_readable = true;
        else return 77; // includes oracle-only --trace-play
    }
    if (argc > 2 && std::string_view(argv[1]) != "--native-source-lines-stdout") return 77;
    const std::string_view mode = argv[1];
    if (mode == "--self-test") {
        auto short_packet = generated();
        short_packet.bytes.pop_back();
        auto extra = generated();
        extra.bytes.push_back(std::byte{});
        const bool okay = validate_generated(generated()) == 0 &&
            validate_generated(generated(10.F, "Generated \xC5\x9E\xF0\x9F\x98\x80")) == 0 &&
            validate_generated(generated(-.25F)) == 5 && validate_generated(generated(10.F, "bad\nword")) == 4 &&
            validate_generated(generated(10.F, "Generated", 2.F)) == 6 &&
            validate_generated(short_packet) == 9 && validate_generated(extra) == 11;
        std::printf("{\"event\":\"native_snapshot_decoder_self_test\",\"passed\":%s,\"negative_cases\":5,\"windows_created\":false}\n",
                    okay ? "true" : "false");
        return okay ? 0 : 1;
    }
    if (mode == "--native-app-resident") return resident();
    if (mode == "--differential-batch") return differential_batch();
    const bool delayed = mode == "--native-app-delayed-stdout";
    if (delayed && !on_isolated_test_desktop()) return 77;
    const bool app_stdout = delayed || mode == "--native-app-stdout";
    const bool native_stdout = mode == "--native-stdout";
    const bool native_source = mode == "--native-source-line-stdout";
    const bool native_batch = mode == "--native-source-lines-stdout";
    if (!app_stdout && !native_stdout && !native_source && !native_batch && mode != "--stdin") return 77;
    const auto input = read_stdin_bounded();
    if (!input) return 2;
    const auto& bytes = *input;
    ipc::Reader reader{bytes};
    if (delayed) Sleep(300);
    try {
        const auto value = decode_snapshot(reader);
        std::size_t words{}, characters{};
        for (const auto& page : value.pages)
            for (const auto& word : page.words) { ++words; characters += word.text.size(); }
        if (app_stdout) {
            auto out = encode_app_stdout(value);
            if (out.code != 0) return out.code;
            return write_all(out.bytes.data(), out.bytes.size()) ? 0 : 1;
        }
        if (native_source || native_batch) {
            std::vector<std::byte> bytes_out;
            if (native_batch) {
                const auto exported = export_source_lines(value, retain_readable);
                const auto& c = exported.coverage;
                // Numeric side channel, byte-identical to the oracle's report.
                std::fprintf(stderr, "{\"event\":\"native_source_coverage\",");
                std::fprintf(stderr,
                    "\"monitors\":%u,\"recognized_words\":%u,\"displayed_words\":%u,\"displayed_lines\":%u,\"uncertain_words\":%u,\"geometry_words\":%u,\"ink_words\":%u,\"curved_words\":%u,\"rotated_words\":%u,\"unsupported_token_words\":%u,\"invalid_box_words\":%u,\"overlap_words\":%u,\"budget_words\":%u,\"omitted_words\":%u,\"reading_only_words\":%u,\"reading_only_ink_words\":%u,\"reading_only_curved_words\":%u,\"reading_only_rotated_words\":%u}\n",
                    c.monitors, c.recognized_words, c.displayed_words, c.displayed_lines, c.uncertain_words,
                    c.geometry_words, c.ink_words, c.curved_words, c.rotated_words, c.unsupported_token_words,
                    c.invalid_box_words, c.overlap_words, c.budget_words, c.omitted_words(), c.reading_only_words,
                    c.reading_only_ink_words, c.reading_only_curved_words, c.reading_only_rotated_words);
                bytes_out = okuread::reading_fixture::encode_source_lines(exported.batch);
            } else {
                bytes_out = source_line(value);
            }
            DWORD done{};
            return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), bytes_out.data(),
                             static_cast<DWORD>(bytes_out.size()), &done, nullptr) && done == bytes_out.size() ? 0 : 1;
        }
        if (native_stdout) {
            // Binary, bounded, in-memory IPC only, exactly as the oracle.
            std::size_t accepted{};
            for (const auto& page : value.pages)
                for (const auto& word : page.words) accepted += word.can_read() ? 1 : 0;
            if (!accepted) return 2;
            const auto document = std::wstring(L"Screen snapshot \u2014 capture and OCR are stopped\n") +
                                  reading_text(value, false);
            if (document.size() > maximum_document_characters) return 2;
            const auto count = static_cast<std::uint32_t>(document.size());
            return write_all(&count, sizeof(count)) &&
                   write_all(document.data(), document.size() * sizeof(wchar_t)) ? 0 : 1;
        }
        std::printf("{\"event\":\"native_snapshot_decode\",\"passed\":true,\"monitors\":%zu,\"words\":%zu,\"characters\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\n",
                    value.pages.size(), words, characters, bytes.size());
        return 0;
    } catch (const std::exception& error) {
        if (app_stdout || native_stdout || native_source || native_batch) return 1;
        std::printf("{\"event\":\"native_snapshot_decode\",\"passed\":false,\"error_code\":%u,\"offset\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\n",
                    snapshot_error_code(error.what()), reader.offset, bytes.size());
        return 1;
    }
}

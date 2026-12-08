#pragma once
// Broker-side client for the resident snapshot decoder
// (snapshot_decoder_protocol.hpp) over the job-owned Process pipe the broker
// already uses. One request in flight. The caller owns deadlines and
// cancellation exactly as in the fresh path: poll() never blocks, and giving
// up means stopping the process (Process::stop terminates the job), which is
// also the Close path together with close_input() EOF unload.
#include "process.hpp"
#include "protocol.hpp"
#include "snapshot_decoder_protocol.hpp"
#include "snapshot_wire.hpp"
#include <variant>

namespace okuread::native_app {
class ResidentDecoder {
public:
    struct Failure { bool too_large{}; };
    using Result = std::variant<std::vector<std::byte>, Failure>;

    explicit ResidentDecoder(const std::filesystem::path& directory)
        : process_(directory / L"oku_read_snapshot_decoder.exe", L"--native-app-resident") {}

    [[nodiscard]] DWORD pid() const noexcept { return process_.pid(); }
    [[nodiscard]] bool running() const noexcept { return process_.running(); }
    void close_input() noexcept { process_.close_input(); }
    void stop() noexcept { process_.stop(); }
    void wait_output(DWORD milliseconds) { process_.wait_output(milliseconds); }

    // Frames one worker result payload. Throws like Process::write.
    void send(std::span<const std::byte> payload) {
        require(!awaiting_, "A decoder request is already in flight.");
        require(payload.size() <= prototype::ipc::maximum_payload, "Decoder request exceeds its bound.");
        const auto length = static_cast<std::uint32_t>(payload.size());
        process_.write(std::as_bytes(std::span(&length, 1)));
        process_.write(payload);
        awaiting_ = true;
    }

    // Returns the completed response, or nothing while bytes are in flight.
    // Throws when the channel closes mid-response or exceeds the OAN1 bound;
    // the caller then stops the process and reports the read as failed.
    std::optional<Result> poll() {
        require(awaiting_, "No decoder request is in flight.");
        const bool open = process_.read_some(incoming_, maximum_native_snapshot + sizeof(std::uint32_t));
        if (incoming_.size() >= sizeof(std::uint32_t)) {
            std::uint32_t length{};
            std::memcpy(&length, incoming_.data(), sizeof(length));
            if (length == native_decode::resident_decode_failure ||
                length == native_decode::resident_document_too_large) {
                incoming_.erase(incoming_.begin(), incoming_.begin() + sizeof(length));
                require(incoming_.empty(), "Unexpected decoder bytes after a failure frame.");
                awaiting_ = false;
                return Result{Failure{length == native_decode::resident_document_too_large}};
            }
            require(length <= maximum_native_snapshot, "Decoder response exceeds its bound.");
            if (incoming_.size() >= sizeof(length) + length) {
                std::vector<std::byte> packet(incoming_.begin() + sizeof(length),
                                              incoming_.begin() + sizeof(length) + length);
                incoming_.erase(incoming_.begin(), incoming_.begin() + sizeof(length) + length);
                require(incoming_.empty(), "Unexpected decoder bytes after a response frame.");
                awaiting_ = false;
                return Result{std::move(packet)};
            }
        }
        require(open, "Decoder channel closed.");
        return {};
    }

private:
    Process process_;
    std::vector<std::byte> incoming_;
    bool awaiting_{};
};
} // namespace okuread::native_app

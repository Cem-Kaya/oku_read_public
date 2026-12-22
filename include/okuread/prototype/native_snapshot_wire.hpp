#pragma once
// Authoritative Qt/CUDA/Win32-free wire contract for the OAN1 native snapshot
// packet exchanged between the sacrificial snapshot decoder producer and the
// native Win32 UI consumer, plus the shared document character bound enforced
// across the UI and document reader processes.
// Each process boundary still validates received packets independently.
#include "snapshot_limits.hpp"
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace okuread::native_snapshot_wire {

inline constexpr std::uint32_t snapshot_magic = 0x314e414fU; // "OAN1" (little-endian)
inline constexpr std::size_t header_bytes = 48;
inline constexpr std::size_t document_character_bytes = 2; // UTF-16LE code unit
inline constexpr std::size_t maximum_document_characters = 524288;
inline constexpr std::size_t maximum_document_bytes = maximum_document_characters * document_character_bytes;
inline constexpr std::uint32_t maximum_recognized_words = snapshot_limits::recognized_words;

struct Header {
    std::uint32_t magic{snapshot_magic};
    std::uint32_t source_bytes{};
    std::uint32_t document_characters{};
    std::uint32_t recognized{};
    std::uint32_t uncertain{};
    std::uint32_t words{};
    std::uint32_t lines{};
    std::uint32_t reserved{};
    std::uint64_t session{};
    std::uint64_t request{};
};

[[nodiscard]] constexpr std::size_t payload_bytes(std::size_t source_bytes,
                                                  std::size_t document_characters) noexcept {
    return source_bytes + document_characters * document_character_bytes;
}

[[nodiscard]] constexpr std::size_t packet_bytes(std::size_t source_bytes,
                                                 std::size_t document_characters) noexcept {
    return sizeof(Header) + payload_bytes(source_bytes, document_characters);
}

static_assert(snapshot_magic ==
              (static_cast<std::uint32_t>('O') | (static_cast<std::uint32_t>('A') << 8) |
               (static_cast<std::uint32_t>('N') << 16) | (static_cast<std::uint32_t>('1') << 24)));
static_assert(sizeof(Header) == header_bytes);
static_assert(std::is_trivially_copyable_v<Header>);
static_assert(std::is_standard_layout_v<Header>);
static_assert(sizeof(char16_t) == document_character_bytes);
static_assert(offsetof(Header, magic) == 0);
static_assert(offsetof(Header, source_bytes) == 4);
static_assert(offsetof(Header, document_characters) == 8);
static_assert(offsetof(Header, recognized) == 12);
static_assert(offsetof(Header, uncertain) == 16);
static_assert(offsetof(Header, words) == 20);
static_assert(offsetof(Header, lines) == 24);
static_assert(offsetof(Header, reserved) == 28);
static_assert(offsetof(Header, session) == 32);
static_assert(offsetof(Header, request) == 40);
static_assert(Header{}.magic == snapshot_magic && Header{}.reserved == 0 && Header{}.session == 0 && Header{}.request == 0);
static_assert(maximum_document_characters <= 0xffffffffU);
static_assert(payload_bytes(0, 0) == 0 && packet_bytes(0, 0) == header_bytes);

} // namespace okuread::native_snapshot_wire

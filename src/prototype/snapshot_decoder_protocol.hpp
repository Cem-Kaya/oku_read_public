#pragma once
// Framing for the optional resident snapshot-decoder channel
// (oku_read_snapshot_decoder.exe --native-app-resident). The default broker
// path stays one fresh sacrificial process per read; this protocol exists so
// the broker may keep the same pure-Win32 helper resident without changing
// payload semantics. Request and response payloads are byte-identical to the
// fresh --native-app-stdout exchange in both directions.
//
// Request : uint32 LE length (<= ipc::maximum_payload) + worker result payload
// Response: uint32 LE length + OAN1 packet, or a single sentinel uint32:
//             resident_decode_failure  - payload refused (fresh exit 1)
//             resident_document_too_large - document bound hit (fresh exit 2)
// A zero-length request is a decode failure, not a framing error. An
// over-limit request length cannot be resynchronized: the helper exits 2
// without answering, and the broker must treat the channel as closed.
// Clean EOF at a frame boundary exits 0 (broker Close); EOF mid-frame exits 2.
#include <cstdint>

namespace okuread::native_decode {
inline constexpr std::uint32_t resident_decode_failure = 0xFFFFFFFFu;
inline constexpr std::uint32_t resident_document_too_large = 0xFFFFFFFEu;
} // namespace okuread::native_decode

#pragma once
#include <okuread/prototype/native_snapshot_wire.hpp>
#include "refresh_stream.hpp"
#include "text_validation.hpp"
#include <optional>
#include <string>

namespace okuread::native_app {
inline constexpr std::uint32_t snapshot_magic=native_snapshot_wire::snapshot_magic;
using SnapshotHeader=native_snapshot_wire::Header;
static_assert(sizeof(SnapshotHeader)==native_snapshot_wire::header_bytes);
static_assert(sizeof(text_unit)==native_snapshot_wire::document_character_bytes);
inline constexpr std::size_t maximum_document_characters=native_snapshot_wire::maximum_document_characters;
inline constexpr std::uint32_t maximum_recognized_words=native_snapshot_wire::maximum_recognized_words;
inline constexpr std::size_t maximum_native_snapshot=native_snapshot_wire::packet_bytes(
    reading_fixture::maximum_source_batch_wire_bytes,maximum_document_characters);
inline reading_fixture::RefreshUpdate native_snapshot(std::span<const std::byte> bytes){
    if(bytes.size()<sizeof(SnapshotHeader) || bytes.size()>maximum_native_snapshot)throw std::runtime_error("Invalid native snapshot size.");
    SnapshotHeader h{};std::memcpy(&h,bytes.data(),sizeof(h));bytes=bytes.subspan(sizeof(h));
    if(h.magic!=snapshot_magic || h.reserved || !h.session || !h.request || h.source_bytes>reading_fixture::maximum_source_batch_wire_bytes ||
       h.document_characters>maximum_document_characters || h.recognized>maximum_recognized_words || h.uncertain>h.recognized || h.words>h.recognized ||
       h.words+h.uncertain>h.recognized || h.lines>h.words || (!h.words)!=(h.lines==0) || (!h.words)!=(h.document_characters==0) ||
       bytes.size()!=native_snapshot_wire::payload_bytes(h.source_bytes,h.document_characters))throw std::runtime_error("Invalid native snapshot metadata.");
    reading_fixture::RefreshUpdate result;result.header={reading_fixture::refresh_magic,1,0,0,h.session,h.request};
    if(h.source_bytes)result.source=reading_fixture::decode_source_lines(bytes.first(h.source_bytes));
    unsigned shown{};for(const auto& line:result.source.lines)shown+=static_cast<unsigned>(line.words.size());
    if(shown>h.words)throw std::runtime_error("Invalid native placed-word count.");
    result.recognized=h.recognized;result.uncertain=h.uncertain;
    text_string document(h.document_characters,OKUREAD_TEXT('\0'));
    if(!document.empty())std::memcpy(document.data(),bytes.data()+h.source_bytes,document.size()*native_snapshot_wire::document_character_bytes);
    if(!valid_document_text(document))throw std::runtime_error("Invalid native reading text.");
    result.document=std::move(document);result.document_words=h.words;result.document_lines=h.lines;
    return result;
}
} // namespace okuread::native_app

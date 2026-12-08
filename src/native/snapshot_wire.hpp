#pragma once
#include "refresh_stream.hpp"
#include "text_validation.hpp"
#include <optional>
#include <string>

namespace okuread::native_app {
inline constexpr std::uint32_t snapshot_magic=0x314e414f; // OAN1
struct SnapshotHeader {
    std::uint32_t magic{snapshot_magic},source_bytes{},document_characters{},recognized{},uncertain{},words{},lines{},reserved{};
    std::uint64_t session{},request{};
};
static_assert(sizeof(SnapshotHeader)==48);
inline constexpr std::size_t maximum_document_characters=524288;
inline constexpr std::size_t maximum_native_snapshot=sizeof(SnapshotHeader)+reading_fixture::maximum_source_batch_wire_bytes+2*maximum_document_characters;
inline reading_fixture::RefreshUpdate native_snapshot(std::span<const std::byte> bytes){
    if(bytes.size()<sizeof(SnapshotHeader) || bytes.size()>maximum_native_snapshot)throw std::runtime_error("Invalid native snapshot size.");
    SnapshotHeader h{};std::memcpy(&h,bytes.data(),sizeof(h));bytes=bytes.subspan(sizeof(h));
    if(h.magic!=snapshot_magic || h.reserved || !h.session || !h.request || h.source_bytes>reading_fixture::maximum_source_batch_wire_bytes ||
       h.document_characters>maximum_document_characters || h.recognized>65536 || h.uncertain>h.recognized || h.words>h.recognized ||
       h.words+h.uncertain>h.recognized || h.lines>h.words || (!h.words)!=(h.lines==0) || (!h.words)!=(h.document_characters==0) ||
       bytes.size()!=h.source_bytes+std::size_t(h.document_characters)*2)throw std::runtime_error("Invalid native snapshot metadata.");
    reading_fixture::RefreshUpdate result;result.header={reading_fixture::refresh_magic,1,0,0,h.session,h.request};
    if(h.source_bytes)result.source=reading_fixture::decode_source_lines(bytes.first(h.source_bytes));
    unsigned shown{};for(const auto& line:result.source.lines)shown+=static_cast<unsigned>(line.words.size());
    if(shown>h.words)throw std::runtime_error("Invalid native placed-word count.");
    result.recognized=h.recognized;result.uncertain=h.uncertain;
    std::wstring document(h.document_characters,L'\0');std::memcpy(document.data(),bytes.data()+h.source_bytes,document.size()*2);
    if(!valid_document_text(document))throw std::runtime_error("Invalid native reading text.");
    result.document=std::move(document);result.document_words=h.words;result.document_lines=h.lines;
    return result;
}
} // namespace okuread::native_app

#include "snapshot_wire.hpp"
#include "snapshot_native.hpp"
#include <cstdio>
#include <cstring>
#include <type_traits>

namespace {
using namespace okuread::native_app;
static_assert(std::is_same_v<okuread::native_decode::Oan1Header, SnapshotHeader>);
static_assert(std::is_same_v<SnapshotHeader, okuread::native_snapshot_wire::Header>);
static_assert(okuread::native_decode::oan1_magic == snapshot_magic);
static_assert(okuread::native_decode::oan1_magic == okuread::native_snapshot_wire::snapshot_magic);
static_assert(okuread::native_decode::maximum_document_characters == maximum_document_characters);
static_assert(okuread::native_decode::maximum_document_characters == okuread::native_snapshot_wire::maximum_document_characters);
static_assert(okuread::native_decode::maximum_recognized_words == maximum_recognized_words);
static_assert(okuread::native_decode::maximum_recognized_words == okuread::native_snapshot_wire::maximum_recognized_words);
static_assert(maximum_native_snapshot ==
              okuread::native_snapshot_wire::packet_bytes(
                  okuread::reading_fixture::maximum_source_batch_wire_bytes,
                  okuread::native_snapshot_wire::maximum_document_characters));
unsigned checks{},failures{};
void check(bool ok){++checks;if(!ok)++failures;}
std::vector<std::byte> encode(SnapshotHeader h,okuread::text_view text,std::span<const std::byte> source={}){
    h.document_characters=static_cast<unsigned>(text.size());h.source_bytes=static_cast<unsigned>(source.size());
    std::vector<std::byte> bytes(okuread::native_snapshot_wire::packet_bytes(source.size(),text.size()));
    std::memcpy(bytes.data(),&h,sizeof(h));if(!source.empty())std::memcpy(bytes.data()+sizeof(h),source.data(),source.size());
    if(!text.empty())std::memcpy(bytes.data()+sizeof(h)+source.size(),text.data(),text.size()*okuread::native_snapshot_wire::document_character_bytes);return bytes;
}
bool accepts(std::span<const std::byte> bytes){try{(void)native_snapshot(bytes);return true;}catch(...){return false;}}
}
int main(){
    SnapshotHeader h;h.session=2;h.request=9;h.recognized=3;h.uncertain=1;h.words=2;h.lines=1;
    const okuread::text_string text=OKUREAD_TEXT("İstanbul \U0001f642\r\n");
    auto bytes=encode(h,text);const auto decoded=native_snapshot(bytes);
    check(decoded.document==text && decoded.document_words==2 && decoded.header.session==2 && decoded.header.request==9);
    for(std::size_t size=0;size<bytes.size();++size)check(!accepts(std::span(bytes).first(size)));
    auto bad=h;bad.magic=0;check(!accepts(encode(bad,text)));
    bad=h;bad.reserved=1;check(!accepts(encode(bad,text)));
    bad=h;bad.session=0;check(!accepts(encode(bad,text)));
    bad=h;bad.request=0;check(!accepts(encode(bad,text)));
    bad=h;bad.words=4;check(!accepts(encode(bad,text)));
    bad=h;bad.uncertain=2;check(!accepts(encode(bad,text)));
    bad=h;bad.lines=0;check(!accepts(encode(bad,text)));
    bad=h;bad.lines=3;check(!accepts(encode(bad,text)));
    bad=h;bad.recognized=maximum_recognized_words+1;check(!accepts(encode(bad,text)));
    check(!accepts(encode(h,OKUREAD_TEXT(""))));check(!accepts(encode(h,okuread::text_string(OKUREAD_TEXT("a\0b"),3))));
    for(const auto unit:{0x1f,0xd800,0xdc00})check(!accepts(encode(h,okuread::text_string(1,static_cast<okuread::text_unit>(unit)))));
    check(!accepts(encode(h,okuread::text_string{static_cast<okuread::text_unit>(0xd800),OKUREAD_TEXT('A')})));
    check(!accepts(encode(h,okuread::text_string(maximum_document_characters+1,OKUREAD_TEXT('a')))));
    auto extra=bytes;extra.push_back(std::byte{});check(!accepts(extra));
    SnapshotHeader empty;empty.session=2;empty.request=10;empty.recognized=4;empty.uncertain=4;
    check(accepts(encode(empty,OKUREAD_TEXT(""))));
    okuread::reading_fixture::SourceLines lines;
    okuread::reading_fixture::SourceLine line;line.monitor={-640,0,640,480};
    line.words={{{-600,10,60,20},OKUREAD_TEXT("Alpha")},{{-530,10,60,20},OKUREAD_TEXT("Beta")}};lines.lines.push_back(line);
    const auto source=okuread::reading_fixture::encode_source_lines(lines);
    check(accepts(encode(h,OKUREAD_TEXT("Alpha Beta"),source)));
    bad=h;bad.words=1;check(!accepts(encode(bad,OKUREAD_TEXT("Alpha"),source)));
    auto corrupt=source;corrupt[0]=std::byte{};check(!accepts(encode(h,OKUREAD_TEXT("Alpha Beta"),corrupt)));
    // Large source fonts keep the same line/batch pixel budgets. Height is
    // not an independent 256px reason to lose a readable, positioned label.
    line.monitor={0,0,2048,2048};line.words={{{100,100,900,300},OKUREAD_TEXT("Large")}};lines.lines={line};
    SnapshotHeader large;large.session=2;large.request=12;large.recognized=1;large.words=1;large.lines=1;
    check(accepts(encode(large,OKUREAD_TEXT("Large"),okuread::reading_fixture::encode_source_lines(lines))));
    auto too_large=lines;too_large.lines[0].words[0].box={0,0,1800,1000};bool rejected{};
    try{(void)okuread::reading_fixture::encode_source_lines(too_large);}catch(...){rejected=true;}check(rejected);
    using namespace okuread::reading_fixture;
    for(const auto policy:{SourceWord::Drawing::approximate,SourceWord::Drawing::approximate_separate}) {
        lines.lines[0].words[0].drawing=policy;
        const auto packet=encode_source_lines(lines);
        std::uint32_t magic{};std::memcpy(&magic,packet.data(),4);
        check(magic==readable_source_lines_magic);
        check(decode_source_lines(packet).lines[0].words[0].drawing==policy);
        check(accepts(encode(large,OKUREAD_TEXT("Large"),packet)));
        auto invalid=packet;const std::uint32_t unknown=6;std::memcpy(invalid.data()+invalid.size()-4,&unknown,4);
        bool denied{};try{(void)decode_source_lines(invalid);}catch(...){denied=true;}check(denied);
        auto forged=lines;auto& w=forged.lines[0].words[0];w.has_quad=true;w.quad={0,0,900,0,900,300,0,300};
        denied=false;try{(void)encode_source_lines(forged);}catch(...){denied=true;}check(denied);
    }
    {
        // Authoritative OAN1 wire round-trip between native producer (encode_app_stdout)
        // and independent UI consumer (native_snapshot), plus exact boundary checks.
        okuread::native_decode::Snapshot snapshot;
        snapshot.token = {7, 19};
        okuread::native_decode::Page page;
        page.desktop = {0, 0, 640, 480};
        okuread::native_decode::Word readable;
        readable.text = OKUREAD_TEXT("Hello");
        readable.quad = {10.F, 10.F, 110.F, 10.F, 110.F, 40.F, 10.F, 40.F};
        readable.confidence = .99F;
        readable.ink_fitted = true;
        readable.has_colors = true;
        readable.foreground = 0x112233U;
        readable.background = 0xffffffU;
        okuread::native_decode::Word uncertain_word = readable;
        uncertain_word.text = OKUREAD_TEXT("Maybe");
        uncertain_word.quad = {120.F, 10.F, 220.F, 10.F, 220.F, 40.F, 120.F, 40.F};
        uncertain_word.confidence = .5F;
        page.words = {readable, uncertain_word};
        snapshot.pages.push_back(std::move(page));

        const auto produced = okuread::native_decode::encode_app_stdout(snapshot);
        check(produced.code == 0 && produced.bytes.size() >= sizeof(SnapshotHeader));
        if (produced.code == 0 && produced.bytes.size() >= sizeof(SnapshotHeader)) {
            check(produced.bytes[0] == static_cast<std::byte>('O') && produced.bytes[1] == static_cast<std::byte>('A') &&
                  produced.bytes[2] == static_cast<std::byte>('N') && produced.bytes[3] == static_cast<std::byte>('1'));
            SnapshotHeader wire{};
            std::memcpy(&wire, produced.bytes.data(), sizeof(wire));
            check(wire.magic == snapshot_magic && wire.session == 7 && wire.request == 19 &&
                  wire.recognized == 2 && wire.uncertain == 1 && wire.words == 1 && wire.lines == 1 &&
                  wire.reserved == 0 &&
                  produced.bytes.size() == okuread::native_snapshot_wire::packet_bytes(wire.source_bytes, wire.document_characters));
            const auto consumed = native_snapshot(produced.bytes);
            check(consumed.header.session == 7 && consumed.header.request == 19 &&
                  consumed.recognized == 2 && consumed.uncertain == 1 &&
                  consumed.document_words == 1 && consumed.document_lines == 1 &&
                  consumed.document.has_value() && consumed.document->find(OKUREAD_TEXT("Hello")) != okuread::text_string::npos &&
                  consumed.source.lines.size() == 1 && consumed.source.lines[0].words.size() == 1 &&
                  consumed.source.lines[0].words[0].text == OKUREAD_TEXT("Hello"));
            // Independent trust-boundary check: consumer still rejects tampered producer bytes.
            auto tampered = produced.bytes;
            tampered[0] = static_cast<std::byte>('X');
            check(!accepts(tampered));
            tampered = produced.bytes;
            auto forged_header = wire;
            forged_header.words = 0;
            std::memcpy(tampered.data(), &forged_header, sizeof(forged_header));
            check(!accepts(tampered));
        }

        // Uncertain-only snapshot produces header-only OAN1 packet accepted by consumer.
        snapshot.pages[0].words.erase(snapshot.pages[0].words.begin());
        const auto empty_produced = okuread::native_decode::encode_app_stdout(snapshot);
        check(empty_produced.code == 0 && empty_produced.bytes.size() == okuread::native_snapshot_wire::header_bytes);
        if (empty_produced.code == 0 && empty_produced.bytes.size() == okuread::native_snapshot_wire::header_bytes) {
            const auto empty_consumed = native_snapshot(empty_produced.bytes);
            check(empty_consumed.recognized == 1 && empty_consumed.uncertain == 1 &&
                  empty_consumed.document_words == 0 && empty_consumed.document_lines == 0 &&
                  empty_consumed.document.has_value() && empty_consumed.document->empty() &&
                  empty_consumed.source.lines.empty());
        }

        // Exact upper-bound checks on shared limits.
        SnapshotHeader max_doc;
        max_doc.session = 2;
        max_doc.request = 13;
        max_doc.recognized = 1;
        max_doc.words = 1;
        max_doc.lines = 1;
        const auto max_doc_bytes = encode(max_doc, okuread::text_string(maximum_document_characters, OKUREAD_TEXT('a')));
        check(max_doc_bytes.size() == okuread::native_snapshot_wire::packet_bytes(0, maximum_document_characters));
        check(accepts(max_doc_bytes));

        SnapshotHeader max_rec;
        max_rec.session = 2;
        max_rec.request = 14;
        max_rec.recognized = maximum_recognized_words;
        max_rec.uncertain = maximum_recognized_words;
        check(accepts(encode(max_rec, OKUREAD_TEXT(""))));
        auto over_rec = max_rec;
        over_rec.recognized = maximum_recognized_words + 1;
        over_rec.uncertain = over_rec.recognized;
        check(!accepts(encode(over_rec, OKUREAD_TEXT(""))));

        SnapshotHeader over_source;
        over_source.session = 2;
        over_source.request = 15;
        over_source.source_bytes = static_cast<std::uint32_t>(okuread::reading_fixture::maximum_source_batch_wire_bytes + 1);
        std::vector<std::byte> forged_source(sizeof(over_source));
        std::memcpy(forged_source.data(), &over_source, sizeof(over_source));
        check(!accepts(forged_source));

        const std::vector<std::byte> oversize(maximum_native_snapshot + 1);
        check(!accepts(oversize));
    }
    std::printf("{\"event\":\"native_snapshot_wire\",\"passed\":%s,\"checks\":%u,\"failures\":%u}\n",failures?"false":"true",checks,failures);
    return failures?1:0;
}

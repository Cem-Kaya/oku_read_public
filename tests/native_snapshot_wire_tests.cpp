#include "snapshot_wire.hpp"
#include <cstdio>

namespace {
using namespace okuread::native_app;
unsigned checks{},failures{};
void check(bool ok){++checks;if(!ok)++failures;}
std::vector<std::byte> encode(SnapshotHeader h,std::wstring_view text,std::span<const std::byte> source={}){
    h.document_characters=static_cast<unsigned>(text.size());h.source_bytes=static_cast<unsigned>(source.size());
    std::vector<std::byte> bytes(sizeof(h)+source.size()+text.size()*2);
    std::memcpy(bytes.data(),&h,sizeof(h));if(!source.empty())std::memcpy(bytes.data()+sizeof(h),source.data(),source.size());
    if(!text.empty())std::memcpy(bytes.data()+sizeof(h)+source.size(),text.data(),text.size()*2);return bytes;
}
bool accepts(std::span<const std::byte> bytes){try{(void)native_snapshot(bytes);return true;}catch(...){return false;}}
}
int main(){
    SnapshotHeader h;h.session=2;h.request=9;h.recognized=3;h.uncertain=1;h.words=2;h.lines=1;
    const std::wstring text=L"İstanbul \U0001f642\r\n";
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
    bad=h;bad.recognized=65537;check(!accepts(encode(bad,text)));
    check(!accepts(encode(h,L"")));check(!accepts(encode(h,std::wstring(L"a\0b",3))));
    for(const auto unit:{0x1f,0xd800,0xdc00})check(!accepts(encode(h,std::wstring(1,static_cast<wchar_t>(unit)))));
    check(!accepts(encode(h,std::wstring{static_cast<wchar_t>(0xd800),L'A'})));
    check(!accepts(encode(h,std::wstring(maximum_document_characters+1,L'a'))));
    auto extra=bytes;extra.push_back(std::byte{});check(!accepts(extra));
    SnapshotHeader empty;empty.session=2;empty.request=10;empty.recognized=4;empty.uncertain=4;
    check(accepts(encode(empty,L"")));
    okuread::reading_fixture::SourceLines lines;
    okuread::reading_fixture::SourceLine line;line.monitor={-640,0,640,480};
    line.words={{{-600,10,60,20},L"Alpha"},{{-530,10,60,20},L"Beta"}};lines.lines.push_back(line);
    const auto source=okuread::reading_fixture::encode_source_lines(lines);
    check(accepts(encode(h,L"Alpha Beta",source)));
    bad=h;bad.words=1;check(!accepts(encode(bad,L"Alpha",source)));
    auto corrupt=source;corrupt[0]=std::byte{};check(!accepts(encode(h,L"Alpha Beta",corrupt)));
    // Large source fonts keep the same line/batch pixel budgets. Height is
    // not an independent 256px reason to lose a readable, positioned label.
    line.monitor={0,0,2048,2048};line.words={{{100,100,900,300},L"Large"}};lines.lines={line};
    SnapshotHeader large;large.session=2;large.request=12;large.recognized=1;large.words=1;large.lines=1;
    check(accepts(encode(large,L"Large",okuread::reading_fixture::encode_source_lines(lines))));
    auto too_large=lines;too_large.lines[0].words[0].box={0,0,1800,1000};bool rejected{};
    try{(void)okuread::reading_fixture::encode_source_lines(too_large);}catch(...){rejected=true;}check(rejected);
    using namespace okuread::reading_fixture;
    for(const auto policy:{SourceWord::Drawing::approximate,SourceWord::Drawing::approximate_separate}) {
        lines.lines[0].words[0].drawing=policy;
        const auto packet=encode_source_lines(lines);
        std::uint32_t magic{};std::memcpy(&magic,packet.data(),4);
        check(magic==readable_source_lines_magic);
        check(decode_source_lines(packet).lines[0].words[0].drawing==policy);
        check(accepts(encode(large,L"Large",packet)));
        auto invalid=packet;const std::uint32_t unknown=6;std::memcpy(invalid.data()+invalid.size()-4,&unknown,4);
        bool denied{};try{(void)decode_source_lines(invalid);}catch(...){denied=true;}check(denied);
        auto forged=lines;auto& w=forged.lines[0].words[0];w.has_quad=true;w.quad={0,0,900,0,900,300,0,300};
        denied=false;try{(void)encode_source_lines(forged);}catch(...){denied=true;}check(denied);
    }
    std::printf("{\"event\":\"native_snapshot_wire\",\"passed\":%s,\"checks\":%u,\"failures\":%u}\n",failures?"false":"true",checks,failures);
    return failures?1:0;
}

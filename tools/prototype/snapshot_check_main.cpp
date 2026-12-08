// Bounded, window-free oracle for the exact decoder used by the UI process.
// Stdin mode keeps recognized strings in memory and emits numeric metadata only.
#include "snapshot.hpp"
#include "isolated_desktop.hpp"
#include "minimal_reading/source_line.hpp"
#include "minimal_reading/source_lines.hpp"
#include "minimal_reading/source_export.hpp"
#include "minimal_reading/reading_document.hpp"
#include "../../src/native/snapshot_wire.hpp"
#include <windows.h>
#include <cstdio>
#include <string_view>

namespace {
using namespace okuread::prototype;
ipc::Writer generated(float x=10.F,std::string text="Generated",float confidence=.99F) {
    ipc::Writer w;w.token({1,1});w.value(1U);for(const int n:{0,0,640,480})w.value(n);w.value(1U);w.text(text);
    for(const float n:{x,10.F,120.F,10.F,120.F,40.F,10.F,40.F})w.value(n);
    w.value(confidence);w.value(8U);w.value(0U);w.value(0U);w.value(0xffffffU);w.value(1U);w.value(0.F);
    w.value(1.);w.value(std::uint64_t{});w.value(0.);w.value(0.);w.value(1U);w.value(0U);return w;
}
unsigned validate(const ipc::Writer& w) {
    ipc::Reader reader{w.bytes};try { const auto value=decode_snapshot(reader);return value.pages.size()==1 && value.pages[0].words.size()==1?0:99; }
    catch(const std::exception& error) { return snapshot_error_code(error.what()); }
}
std::vector<okuread::reading_fixture::SourceLine> source_candidates(const Snapshot& snapshot) {
    using namespace okuread::reading_fixture;
    // A deliberately narrow diagnostic: keep one flat source line. The
    // complete accepted transcript remains a separate, unchanged IPC mode.
    std::vector<SourceLine> candidates;
    for(const auto& page:snapshot.pages) {
        std::vector<unsigned> lines;for(const auto& word:page.words)if(word.can_draw() && !word.from_curve && std::find(lines.begin(),lines.end(),word.line)==lines.end())lines.push_back(word.line);
        for(const auto id:lines) {
            SourceLine line;line.monitor={page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height};
            for(const auto& word:page.words)if(word.line==id && word.can_draw() && !word.from_curve && !std::any_of(word.text.begin(),word.text.end(),[](QChar c){return c.isSpace();})) {
                const auto b=word.bounds();
                const auto x=static_cast<int>(std::floor(b.left())),y=static_cast<int>(std::floor(b.top()));
                const auto right=static_cast<int>(std::ceil(b.right())),bottom=static_cast<int>(std::ceil(b.bottom()));
                // Rotated/curved text needs a spatial provider beyond this
                // ordinary horizontal native control; do not misplace it.
                if(std::abs(word.quad[3]-word.quad[1])>2 || std::abs(word.quad[7]-word.quad[5])>2)continue;
                line.words.push_back({{page.desktop.x+x,page.desktop.y+y,right-x,bottom-y},word.text.toStdWString()});
            }
            std::stable_sort(line.words.begin(),line.words.end(),[](const auto& a,const auto& b){return a.box.x<b.box.x;});
            try { line.validate();candidates.push_back(std::move(line)); }catch(const std::exception&) { }
        }
    }
    return candidates;
}
std::vector<std::byte> source_line(const Snapshot& snapshot) {
    using namespace okuread::reading_fixture;const auto candidates=source_candidates(snapshot);
    if(candidates.empty())throw std::runtime_error("No eligible native source line.");
    // Prefer a multiword line so the next owner trial exercises scaling.
    const auto selected=std::find_if(candidates.begin(),candidates.end(),[](const auto& line){return line.words.size()>1;});
    return encode_source_line(selected==candidates.end()?candidates.front():*selected);
}
std::vector<std::byte> source_lines(const Snapshot& snapshot,bool trace_play,bool retain_readable) {
    using namespace okuread::reading_fixture;
    SourceCoverage traced;
    const auto result=export_source_lines(snapshot,trace_play?&traced:nullptr,trace_play?QStringLiteral("Play"):QString{},retain_readable);const auto& c=result.coverage;
    // This numeric side channel is captured only by the opt-in test broker.
    // OLS3 stays byte-compatible for fully drawable batches; OLS4 carries the
    // drawing policy when readable targets survive a refused replacement.
    const auto report=[](const SourceCoverage& c,bool target) {
        std::fprintf(stderr,target?"{\"event\":\"native_target_coverage\",\"target_id\":1,":"{\"event\":\"native_source_coverage\",");
        std::fprintf(stderr,"\"monitors\":%u,\"recognized_words\":%u,\"displayed_words\":%u,\"displayed_lines\":%u,\"uncertain_words\":%u,\"geometry_words\":%u,\"ink_words\":%u,\"curved_words\":%u,\"rotated_words\":%u,\"unsupported_token_words\":%u,\"invalid_box_words\":%u,\"overlap_words\":%u,\"budget_words\":%u,\"omitted_words\":%u,\"reading_only_words\":%u,\"reading_only_ink_words\":%u,\"reading_only_curved_words\":%u,\"reading_only_rotated_words\":%u}\n",
            c.monitors,c.recognized_words,c.displayed_words,c.displayed_lines,c.uncertain_words,c.geometry_words,c.ink_words,c.curved_words,c.rotated_words,c.unsupported_token_words,c.invalid_box_words,c.overlap_words,c.budget_words,c.omitted_words(),c.reading_only_words,c.reading_only_ink_words,c.reading_only_curved_words,c.reading_only_rotated_words);
    };
    report(c,false);if(trace_play)report(traced,true);
    return encode_source_lines(result.batch);
}
}
int main(int argc,char** argv) {
    if(argc<2 || argc>4)return 77;
    bool trace_play{},retain_readable{};
    for(int i=2;i<argc;++i) {
        if(std::string_view(argv[i])=="--trace-play" && !trace_play)trace_play=true;
        else if(std::string_view(argv[i])=="--retain-readable" && !retain_readable)retain_readable=true;
        else return 77;
    }
    if(argc>2 && std::string_view(argv[1])!="--native-source-lines-stdout")return 77;
    if(std::string_view(argv[1])=="--self-test") {
        auto short_packet=generated();short_packet.bytes.pop_back();auto extra=generated();extra.bytes.push_back(std::byte{});
        const bool okay=validate(generated())==0 && validate(generated(10.F,"Generated \xC5\x9E\xF0\x9F\x98\x80"))==0 &&
            validate(generated(-.25F))==5 && validate(generated(10.F,"bad\nword"))==4 && validate(generated(10.F,"Generated",2.F))==6 &&
            validate(short_packet)==9 && validate(extra)==11;
        std::printf("{\"event\":\"native_snapshot_decoder_self_test\",\"passed\":%s,\"negative_cases\":5,\"windows_created\":false}\n",okay?"true":"false");return okay?0:1;
    }
    const bool delayed=std::string_view(argv[1])=="--native-app-delayed-stdout";
    if(delayed && !on_isolated_test_desktop())return 77;
    const bool app_stdout=delayed || std::string_view(argv[1])=="--native-app-stdout";
    const bool native_stdout=std::string_view(argv[1])=="--native-stdout",native_source=std::string_view(argv[1])=="--native-source-line-stdout",native_batch=std::string_view(argv[1])=="--native-source-lines-stdout";
    if(!app_stdout && !native_stdout && !native_source && !native_batch && std::string_view(argv[1])!="--stdin")return 77;
    std::vector<std::byte> bytes;std::array<std::byte,65536> chunk{};DWORD got{};
    while(ReadFile(GetStdHandle(STD_INPUT_HANDLE),chunk.data(),static_cast<DWORD>(chunk.size()),&got,nullptr) && got) {
        if(bytes.size()+got>ipc::maximum_payload)return 2;bytes.insert(bytes.end(),chunk.begin(),chunk.begin()+got);
    }
    ipc::Reader reader{bytes};
    if(delayed)Sleep(300);
    try {
        const auto value=decode_snapshot(reader);size_t words{},characters{};
        for(const auto& page:value.pages)for(const auto& word:page.words) { ++words;characters+=word.text.size(); }
        if(app_stdout) {
            using namespace okuread::native_app;using namespace okuread::reading_fixture;
            const auto exported=export_source_lines(value,nullptr,QString{},true,true);
            std::vector<std::byte> source;if(!exported.batch.lines.empty())source=encode_source_lines(exported.batch);
            unsigned accepted{},line_count{};
            for(const auto& page:value.pages) {
                std::optional<unsigned> line;
                for(const auto& word:page.words)if(word.can_read()) { ++accepted;if(!line || *line!=word.line){++line_count;line=word.line;} }
            }
            // Same reading groups as the native accessibility view (round 7).
            std::vector<DocumentPage> document_pages;std::uint32_t origin{};
            for(const auto& page:value.pages){
                auto& target=document_pages.emplace_back();target.monitor={page.desktop.x,page.desktop.y,page.desktop.width,page.desktop.height};
                for(const auto& word:page.words){if(word.can_read())target.words.push_back({origin,word.line,word.text.toStdWString()});++origin;}
            }
            const auto document=accepted?block_reading_text(exported.batch,document_pages):std::wstring{};
            if(document.size()>maximum_document_characters)return 2;
            SnapshotHeader header;header.source_bytes=static_cast<unsigned>(source.size());header.document_characters=static_cast<unsigned>(document.size());
            header.recognized=static_cast<unsigned>(words);header.uncertain=static_cast<unsigned>(words)-accepted;
            header.words=accepted;header.lines=line_count;header.session=value.token.session;header.request=value.token.request;
            const auto write=[](const void* data,std::size_t size){auto* cursor=static_cast<const std::byte*>(data);while(size){DWORD done{};if(!WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),cursor,static_cast<DWORD>(std::min<std::size_t>(size,65536)),&done,nullptr) || !done)return false;cursor+=done;size-=done;}return true;};
            return write(&header,sizeof(header)) && write(source.data(),source.size()) && write(document.data(),document.size()*2)?0:1;
        }
        if(native_source || native_batch) {
            const auto bytes_out=native_batch?source_lines(value,trace_play,retain_readable):source_line(value);DWORD done{};
            return WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),bytes_out.data(),static_cast<DWORD>(bytes_out.size()),&done,nullptr) && done==bytes_out.size()?0:1;
        }
        if(native_stdout) {
            // Binary, bounded, in-memory IPC only. Do not mix text or numeric
            // logs into this stream or persist it in an evidence file.
            size_t accepted{};for(const auto& page:value.pages)for(const auto& word:page.words)accepted+=word.can_read();if(!accepted)return 2;
            const auto document=QStringLiteral("Screen snapshot — capture and OCR are stopped\n")+reading_text(value,false);
            const auto count=static_cast<std::uint32_t>(document.size());if(count>524288)return 2;
            const auto output=GetStdHandle(STD_OUTPUT_HANDLE);
            const auto write=[&](const void* source,DWORD size) { auto cursor=static_cast<const std::byte*>(source);while(size) { DWORD done{};if(!WriteFile(output,cursor,size,&done,nullptr) || !done)return false;cursor+=done;size-=done; }return true; };
            return write(&count,sizeof(count)) && write(document.utf16(),static_cast<DWORD>(count*sizeof(char16_t)))?0:1;
        }
        std::printf("{\"event\":\"native_snapshot_decode\",\"passed\":true,\"monitors\":%zu,\"words\":%zu,\"characters\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\n",value.pages.size(),words,characters,bytes.size());return 0;
    }catch(const std::exception& error) {
        if(app_stdout || native_stdout || native_source || native_batch)return 1;
        std::printf("{\"event\":\"native_snapshot_decode\",\"passed\":false,\"error_code\":%u,\"offset\":%zu,\"payload_bytes\":%zu,\"text_saved\":false,\"windows_created\":false}\n",snapshot_error_code(error.what()),reader.offset,bytes.size());return 1;
    }
}

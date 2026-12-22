#pragma once
#include "protocol.hpp"
#include "reading_geometry.hpp"
#include "worker_word_flags.hpp"
#include <okuread/prototype/text_style.hpp>
#include "paper_cover.hpp"
#include <okuread/prototype/ink_cover.hpp>

namespace okuread::prototype {
template<class Word>inline void append_worker_word(ipc::Writer& output,const Word& word,int width,int height) {
    const auto geometry=bounded_reading_geometry(word.quad,width,height);
    if(!geometry)throw std::runtime_error("Recognized text has no usable source coordinates.");
    output.text(word.text);for(const auto coordinate:geometry->quad)output.value(coordinate);
    output.value(std::clamp(word.confidence,0.F,1.F));
    const bool geometry_valid=word.geometry_valid && !geometry->approximate;
    const bool ink_fitted=word.ink_fitted && !geometry->approximate;
    const auto flags=worker_word_flags::encode({
        .needs_verification=word.needs_verification,
        .geometry_valid=geometry_valid,
        .from_curve=word.from_curve,
        .ink_fitted=ink_fitted,
        .letter_bands=word.letters.count!=0,
        .seeded_bands=word.seeded_core,
    });
    output.value(flags);
    output.value(word.line);
    const auto rgb=[](const int* p){return (static_cast<unsigned>(p[0])<<16)|(static_cast<unsigned>(p[1])<<8)|static_cast<unsigned>(p[2]);};
    output.value(rgb(word.colors.foreground));output.value(rgb(word.colors.background));
    output.value(encode_color_flags(word.colors.valid,word.paper_spread));output.value(word.curve_error);
    if(worker_word_flags::has(flags,worker_word_flags::letter_bands))
        for(unsigned i=0;i<word.letters.count;++i)output.value(word.letters.values[i]);
}
template<class Word>inline WordStyle worker_word_style(const Word& word) noexcept {
    WordStyle style;
    style.weight_tier=word.weight_tier<=maximum_weight_tier?word.weight_tier:0;
    if constexpr (requires { word.colors.has_outline; word.colors.outline; word.colors.outline_width; }) {
        if(word.colors.valid==1 && word.colors.has_outline==1 &&
           word.colors.outline_width>=1 && word.colors.outline_width<=maximum_outline_width) {
            style.has_outline=true;
            style.outline_width=static_cast<std::uint8_t>(word.colors.outline_width);
            style.outline=(static_cast<std::uint32_t>(word.colors.outline[0]&255)<<16)|
                          (static_cast<std::uint32_t>(word.colors.outline[1]&255)<<8)|
                          static_cast<std::uint32_t>(word.colors.outline[2]&255);
        }
    }
    return style;
}
template<class Pages>inline void append_worker_style_trailer(ipc::Writer& output,const Pages& pages) {
    bool any{};
    std::size_t total{};
    for(const auto& page:pages)for(const auto& word:page.result.words){
        ++total;any=any || !worker_word_style(word).is_default();
    }
    if(!any || output.bytes.size()+4+4*total>ipc::maximum_payload)return;
    output.value(worker_style_magic);
    for(const auto& page:pages)for(const auto& word:page.result.words)
        output.value(pack_word_style(worker_word_style(word)));
}
// Round 8 (decision 0026 amended): the seeded ink masks follow the style
// trailer: InkCover::magic, then one entry per word in message order. Bounded
// by maximum_ink_cover_trailer and the message bound; a word past them travels
// without its mask and the cover falls back to the round 7 fill for it.
template<class Visit>inline void append_worker_cover_entries(ipc::Writer& output,std::size_t total,const Visit& visit) {
    bool any{};
    visit([&](const auto& word){any=any || bool(word.ink_cover);});
    if(!any || output.bytes.size()>=ipc::maximum_payload)return;
    const std::size_t room=std::min(maximum_ink_cover_trailer,ipc::maximum_payload-output.bytes.size());
    if(room<4+4*total)return;
    std::size_t budget=room-4-4*total;
    std::vector<std::byte> trailer;
    const auto magic=InkCover::magic;const auto* p=reinterpret_cast<const std::byte*>(&magic);
    trailer.insert(trailer.end(),p,p+sizeof magic);
    visit([&](const auto& word){
        const bool fits=word.ink_cover && word.ink_cover->encoded_bytes()<=budget;
        if(fits)budget-=word.ink_cover->encoded_bytes();
        append_ink_cover_entry(trailer,fits?word.ink_cover.get():nullptr);
    });
    output.bytes.insert(output.bytes.end(),trailer.begin(),trailer.end());
}
template<class Pages>inline void append_worker_cover_trailer(ipc::Writer& output,const Pages& pages) {
    std::size_t total{};for(const auto& page:pages)total+=page.result.words.size();
    append_worker_cover_entries(output,total,[&](const auto& f){for(const auto& page:pages)for(const auto& word:page.result.words)f(word);});
}
template<class Words>inline void append_worker_words_cover_trailer(ipc::Writer& output,const Words& words) {
    append_worker_cover_entries(output,words.size(),[&](const auto& f){for(const auto& word:words)f(word);});
}
template<class Words>inline void append_worker_words_style_trailer(ipc::Writer& output,const Words& words) {
    bool any{};
    for(const auto& word:words)any=any || !worker_word_style(word).is_default();
    if(!any || output.bytes.size()+4+4*words.size()>ipc::maximum_payload)return;
    output.value(worker_style_magic);
    for(const auto& word:words)output.value(pack_word_style(worker_word_style(word)));
}
}

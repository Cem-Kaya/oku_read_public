#pragma once
#include <okuread/prototype/letter_bands.hpp>
#include <okuread/prototype/ink_cover.hpp>
// Test-only, memory-only handoff for one flat OCR line. Coordinates are
// physical desktop pixels; no aspect ratio, zoom or Magnifier state is used.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>
#include "source_projection.hpp"

namespace okuread::reading_fixture {
struct SourceBox {
    std::int32_t x{},y{},width{},height{};
    std::int64_t right() const { return std::int64_t(x)+width; }
    std::int64_t bottom() const { return std::int64_t(y)+height; }
};
struct SourceWord {
    SourceBox box;std::wstring text;
    std::uint32_t foreground{},background{0xffffff};bool has_colors{};
    // Decision 0026: the paper around this box was measured flat in `background`.
    // Only the opt-in fill behind drawn text reads it.
    bool flat_paper{};
    // Reading survives unsupported visual replacement. These are drawing
    // reasons only, never a claim that the recognized text was uncertain.
    enum class Drawing : std::uint32_t { replace, unfitted_ink, curved, tilted, approximate, approximate_separate };
    Drawing drawing{Drawing::replace};
    // The reading box stays axis aligned. Only the drawing path consumes
    // these qualified, fractional source corners relative to that box.
    bool has_quad{};
    std::array<float,8> quad{};
    std::uint8_t weight_tier{};
    bool has_outline{};
    std::uint8_t outline_width{};
    std::uint32_t outline{};
    bool has_style() const { return weight_tier!=0 || has_outline; }
    bool is_approximate() const { return drawing==Drawing::approximate || drawing==Drawing::approximate_separate; }
    bool can_draw() const { return drawing==Drawing::replace || is_approximate() || (has_quad && drawing!=Drawing::unfitted_ink); }
    // Export-local provenance, not a serialized text/geometry authority.
    std::uint32_t origin{0xffffffffU};
    bool approximate{},displaced{};
    // Reading position of a displaced best-effort drawing: the source box it
    // was recognized at. Grouping uses it; drawing keeps `box`. Zero = none.
    SourceBox reading_box{};
    LetterBands letters;
    bool seeded_bands{};
    // Round 8, decision 0026 amended: the seeded ink mask and the background
    // around it. Round 9: its rectangle is the measured place padded by a few
    // pixels, attached to this box by an offset (cover_rectangle). Drawing only,
    // and only with the opt-in cover.
    SharedInkCover ink_cover;
};
static_assert(sizeof(SourceBox)==16 && sizeof(wchar_t)==2);
// Round 9: the desktop pixels a word's cover paints: where its original
// letters were measured, which may differ from where it is drawn now.
inline SourceBox cover_rectangle(const SourceWord& word) {
    if(!word.ink_cover)return {};
    return {word.box.x+word.ink_cover->dx,word.box.y+word.ink_cover->dy,word.ink_cover->width,word.ink_cover->height};
}
// A cover belongs to its word's box and the place it was recognized at: within
// the measured padding plus half the box of either one.
inline bool cover_near_word(const SourceWord& word) {
    if(!word.ink_cover)return true;
    const auto& c=*word.ink_cover;
    if(c.box_width!=word.box.width || c.box_height!=word.box.height)return false;
    const auto r=cover_rectangle(word);
    auto anchor=word.box;
    if(word.reading_box.width>0 && word.reading_box.height>0) {
        const auto x=std::min(anchor.x,word.reading_box.x),y=std::min(anchor.y,word.reading_box.y);
        anchor={x,y,static_cast<std::int32_t>(std::max(anchor.right(),word.reading_box.right())-x),
                static_cast<std::int32_t>(std::max(anchor.bottom(),word.reading_box.bottom())-y)};
    }
    const std::int64_t reach=InkCover::maximum_padding+std::max(anchor.width,anchor.height)/2;
    return r.x>=anchor.x-reach && r.y>=anchor.y-reach && r.right()<=anchor.right()+reach && r.bottom()<=anchor.bottom()+reach;
}
// ... and inside its monitor.
inline bool cover_within_reach(const SourceWord& word,SourceBox monitor) {
    if(!word.ink_cover)return true;
    const auto r=cover_rectangle(word);
    return cover_near_word(word) && r.x>=monitor.x && r.y>=monitor.y && r.right()<=monitor.right() && r.bottom()<=monitor.bottom();
}
// Use the same validation for a proposed range and a published line.
// The view only borrows words for the duration of a bounds/validation call.
struct SourceLineView {
    SourceBox monitor;
    std::span<const SourceWord> words;
    static constexpr size_t max_words=32;
    SourceBox bounds() const {
        if(words.empty())return {};
        auto result=words.front().box;
        for(const auto& word:words) {
            const auto right=std::max(result.right(),word.box.right()),bottom=std::max(result.bottom(),word.box.bottom());
            result.x=std::min(result.x,word.box.x);result.y=std::min(result.y,word.box.y);
            result.width=static_cast<std::int32_t>(right-result.x);result.height=static_cast<std::int32_t>(bottom-result.y);
        }
        return result;
    }
    void validate() const {
        const auto demand=[](bool condition) { if(!condition)throw std::runtime_error("Invalid native source-line geometry."); };
        demand(monitor.width>0 && monitor.width<=30720 && monitor.height>0 && monitor.height<=30720);
        demand(monitor.x>=-1048576 && monitor.y>=-1048576 && monitor.right()<=1048576 && monitor.bottom()<=1048576);
        demand(!words.empty() && words.size()<=max_words);
        std::int64_t last_right=monitor.x;size_t characters{};
        std::int64_t common_top=monitor.y,common_bottom=monitor.bottom();
        for(const auto& word:words) {
            const auto& b=word.box;
            demand(!word.letters.count || ((word.has_quad || word.drawing==SourceWord::Drawing::approximate) &&
                   word.letters.count==word.text.size() && simple_letter_run(word.text)));
            demand(cover_within_reach(word,monitor));
            demand(word.foreground<=0xffffff && word.background<=0xffffff);
            demand(word.weight_tier<=3 && word.outline<=0xffffff);
            demand(word.has_outline ? (word.outline_width>=1 && word.outline_width<=4) : (word.outline_width==0 && word.outline==0));
            demand(static_cast<std::uint32_t>(word.drawing)<=5);
            demand(!word.is_approximate() || !word.has_quad);
            demand(word.has_quad ? source_projection(word.quad,b.width,b.height).has_value()
                                 : std::all_of(word.quad.begin(),word.quad.end(),[](float value) { return value==0; }));
            demand(b.width>0 && b.height>0 && b.x>=monitor.x && b.y>=monitor.y && b.right()<=monitor.right() && b.bottom()<=monitor.bottom());
            demand(b.x>=last_right && !word.text.empty() && word.text.size()<=2048);
            for(size_t i=0;i<word.text.size();++i) {
                const auto ch=static_cast<unsigned>(word.text[i]);demand(ch>32 && ch!=127 && ch!=0x2028 && ch!=0x2029);
                if(ch>=0xd800 && ch<=0xdbff) { demand(i+1<word.text.size() && word.text[i+1]>=0xdc00 && word.text[i+1]<=0xdfff);++i; }
                else demand(ch<0xdc00 || ch>0xdfff);
            }
            last_right=b.right();common_top=std::max<std::int64_t>(common_top,b.y);common_bottom=std::min(common_bottom,b.bottom());characters+=word.text.size();
        }
        const auto b=bounds();demand(b.width<=8192 && b.height<=8192 && std::int64_t(b.width)*b.height<=1048576);
        demand(common_bottom-common_top>=4 && characters+words.size()-1<=2048);
    }
};
struct SourceLine {
    SourceBox monitor;
    std::vector<SourceWord> words;
    SourceBox bounds() const { return SourceLineView{monitor,words}.bounds(); }
    std::wstring text() const { std::wstring result;for(const auto& word:words) { if(!result.empty())result+=L'\t';result+=word.text; }return result; }
    void validate() const { SourceLineView{monitor,words}.validate(); }
};
constexpr std::uint32_t source_line_magic=0x31534c4f; // OLS1
namespace detail {
// Both encoders validate their complete input before appending any bytes.
inline void append_valid_source_line(std::vector<std::byte>& bytes,const SourceLine& line) {
    const auto append=[&](const auto& value) { const auto* p=reinterpret_cast<const std::byte*>(&value);bytes.insert(bytes.end(),p,p+sizeof(value)); };
    append(source_line_magic);append(line.monitor);append(static_cast<std::uint32_t>(line.words.size()));
    for(const auto& word:line.words) {
        append(word.box);append(static_cast<std::uint32_t>(word.text.size()));
        const auto* p=reinterpret_cast<const std::byte*>(word.text.data());bytes.insert(bytes.end(),p,p+word.text.size()*sizeof(wchar_t));
    }
}
} // namespace detail
inline std::vector<std::byte> encode_source_line(const SourceLine& line) {
    line.validate();
    std::vector<std::byte> bytes;
    detail::append_valid_source_line(bytes,line);
    return bytes;
}
inline SourceLine decode_source_line(std::span<const std::byte> bytes) {
    const auto read=[&]<class T>() { if(bytes.size()<sizeof(T))throw std::runtime_error("Truncated native source line.");T value;std::memcpy(&value,bytes.data(),sizeof(T));bytes=bytes.subspan(sizeof(T));return value; };
    if(read.operator()<std::uint32_t>()!=source_line_magic)throw std::runtime_error("Invalid native source-line header.");
    SourceLine result;result.monitor=read.operator()<SourceBox>();const auto count=read.operator()<std::uint32_t>();
    if(!count || count>32)throw std::runtime_error("Invalid native source-line count.");
    for(unsigned i=0;i<count;++i) {
        SourceWord word;word.box=read.operator()<SourceBox>();const auto characters=read.operator()<std::uint32_t>();
        if(!characters || characters>2048 || bytes.size()<characters*sizeof(wchar_t))throw std::runtime_error("Invalid native source-line text.");
        word.text.resize(characters);std::memcpy(word.text.data(),bytes.data(),characters*sizeof(wchar_t));bytes=bytes.subspan(characters*sizeof(wchar_t));result.words.push_back(std::move(word));
    }
    if(!bytes.empty())throw std::runtime_error("Unexpected native source-line bytes.");result.validate();return result;
}
}

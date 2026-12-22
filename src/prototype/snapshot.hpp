#pragma once
#include "../../include/okuread/prototype/letter_bands.hpp"
#include "protocol.hpp"
#include "reading_confidence.hpp"
#include "paper_cover.hpp"
#include "worker_word_flags.hpp"
#include "text_policy.hpp"
#include "render_colors.hpp"
#include <okuread/prototype/text_style.hpp>
#include <okuread/prototype/ink_cover.hpp>
#include <okuread/display/geometry.hpp>
#include <QRectF>
#include <QString>
#include <algorithm>
#include <string_view>

namespace okuread::prototype {
// Stable numeric diagnostics only. Never record exception strings or OCR text.
inline unsigned snapshot_error_code(std::string_view message) noexcept {
    constexpr std::string_view errors[]{"Invalid snapshot monitor count.","Invalid snapshot display bounds.",
        "Snapshot text exceeds the result bound.","Invalid recognized text encoding.",
        "Invalid recognized text coordinates.","Invalid recognized text metadata.",
        "Unqualified curved word geometry.","Invalid snapshot measurement.",
        "Truncated worker message.","Invalid worker text size.","Unexpected worker payload.",
        "Invalid worker packet.","Unknown worker event."};
    for(unsigned i=0;i<std::size(errors);++i)if(errors[i]==message)return i+1;return 99;
}
struct SnapshotWord {
    QString text;std::array<float,8> quad{};float confidence{},curve_error{};bool verification{},from_curve{},geometry_valid{true},ink_fitted{},has_colors{};unsigned line{};
    bool flat_paper{}; // Decision 0026.
    LineColors colors{Qt::black,Qt::white};
    std::uint8_t weight_tier{};
    bool has_outline{};
    std::uint8_t outline_width{};
    std::uint32_t outline{};
    LetterBands letters;
    bool seeded_bands{};
    SharedInkCover ink_cover; // Round 8, decision 0026 amended.
    QRectF bounds() const {
        float x=quad[0],y=quad[1],r=x,b=y;
        for(int i=1;i<4;++i) { x=std::min(x,quad[i*2]);y=std::min(y,quad[i*2+1]);r=std::max(r,quad[i*2]);b=std::max(b,quad[i*2+1]); }
        return {x,y,r-x,b-y};
    }
    bool can_read(bool include_uncertain=false) const { return include_uncertain || verified_reading(confidence,verification); }
    bool can_draw() const { return can_read() && geometry_valid && ink_fitted; }
};
struct SnapshotPage { Rect desktop;std::vector<SnapshotWord> words; };
struct Snapshot {
    RequestToken token;std::vector<SnapshotPage> pages;
    double elapsed_ms{},gpu_copy_ms{},copy_receipt_ms{};std::uint64_t copy_bytes{};unsigned masked_monitors{};bool copy_timestamps{};
    void revoke(const Rect& sensitive) {
        for(auto& page:pages)page.words.erase(std::remove_if(page.words.begin(),page.words.end(),[&](const SnapshotWord& word) {
            const auto b=word.bounds().translated(page.desktop.x,page.desktop.y);
            return b.intersects(QRectF(sensitive.x,sensitive.y,sensitive.width,sensitive.height));
        }),page.words.end());
    }
};
inline Snapshot decode_snapshot(ipc::Reader& r) {
    Snapshot result;result.token=r.token();const auto count=r.value<std::uint32_t>();
    if(!count || count>snapshot_limits::monitors)throw std::runtime_error("Invalid snapshot monitor count.");
    size_t words{};
    for(unsigned i=0;i<count;++i) {
        SnapshotPage page;page.desktop={r.value<int>(),r.value<int>(),r.value<int>(),r.value<int>()};
        if(!page.desktop.valid() || page.desktop.width>snapshot_limits::display_extent || page.desktop.height>snapshot_limits::display_extent)throw std::runtime_error("Invalid snapshot display bounds.");
        const auto n=r.value<std::uint32_t>();if(n>snapshot_limits::words_per_display || words+n>snapshot_limits::recognized_words)throw std::runtime_error("Snapshot text exceeds the result bound.");words+=n;
        page.words.reserve(n);
        for(unsigned j=0;j<n;++j) {
            SnapshotWord word;const auto utf8=r.text();word.text=QString::fromUtf8(utf8);
            if(word.text.isEmpty() || word.text.toUtf8().toStdString()!=utf8 || std::any_of(word.text.begin(),word.text.end(),[](QChar c) { return c.unicode()<32 || c.unicode()==127; }))
                throw std::runtime_error("Invalid recognized text encoding.");
            for(size_t k=0;k<word.quad.size();++k) {
                word.quad[k]=r.value<float>();const auto maximum=k%2?page.desktop.height:page.desktop.width;
                if(!std::isfinite(word.quad[k]) || word.quad[k]<0 || word.quad[k]>maximum)throw std::runtime_error("Invalid recognized text coordinates.");
            }
            word.confidence=r.value<float>();const auto flags=r.value<std::uint32_t>();word.line=r.value<unsigned>();
            const auto foreground=r.value<std::uint32_t>(),background=r.value<std::uint32_t>(),has_colors=r.value<std::uint32_t>();word.curve_error=r.value<float>();
            if(!std::isfinite(word.confidence) || word.confidence<0 || word.confidence>1 || !worker_word_flags::valid(flags) || word.line>snapshot_limits::words_per_display || word.bounds().isEmpty() ||
                foreground>0xffffff || background>0xffffff || !decode_color_flags(has_colors) || !std::isfinite(word.curve_error) || word.curve_error< -1 || word.curve_error>snapshot_limits::display_extent)
                throw std::runtime_error("Invalid recognized text metadata.");
            word.geometry_valid=!worker_word_flags::has(flags,worker_word_flags::geometry_invalid);
            word.from_curve=worker_word_flags::has(flags,worker_word_flags::from_curve);
            word.ink_fitted=worker_word_flags::has(flags,worker_word_flags::ink_fitted);
            word.verification=worker_word_flags::has(flags,worker_word_flags::needs_verification) || high_risk_token(word.text);
            word.has_colors=decode_color_flags(has_colors)->has_colors;word.flat_paper=decode_color_flags(has_colors)->flat_paper;word.colors={QColor::fromRgb(0xff000000|foreground),QColor::fromRgb(0xff000000|background)};
            if(word.from_curve && word.geometry_valid && (word.curve_error<0 || word.curve_error>1))throw std::runtime_error("Unqualified curved word geometry.");
            if (worker_word_flags::has(flags,worker_word_flags::letter_bands)) {
                if (!worker_word_flags::valid_letter_bands_geometry(flags) || !simple_letter_run(utf8))
                    throw std::runtime_error("Invalid recognized text metadata.");
                word.seeded_bands=worker_word_flags::has(flags,worker_word_flags::seeded_bands);
                word.letters=read_letter_bands(static_cast<unsigned>(word.text.size()),[&]{ return r.value<LetterBand>(); });
            }
            page.words.push_back(std::move(word));
        }
        result.pages.push_back(std::move(page));
    }
    result.elapsed_ms=r.value<double>();result.copy_bytes=r.value<std::uint64_t>();result.gpu_copy_ms=r.value<double>();result.copy_receipt_ms=r.value<double>();
    result.copy_timestamps=r.value<std::uint32_t>()!=0;result.masked_monitors=r.value<unsigned>();
    // Optional trailers, in this order: word styles, then (round 8) ink covers.
    bool styled{},covered{};
    while(r.offset<r.bytes.size()) {
        if(r.bytes.size()-r.offset<4)r.end();
        std::uint32_t ext_magic{};std::memcpy(&ext_magic,r.bytes.data()+r.offset,4);
        if(ext_magic==worker_style_magic && !styled && !covered) {
            r.offset+=4;styled=true;
            for(auto& page:result.pages)for(auto& word:page.words) {
                WordStyle style;
                if(!unpack_word_style(r.value<std::uint32_t>(),style))throw std::runtime_error("Invalid recognized text metadata.");
                word.weight_tier=style.weight_tier;
                word.has_outline=style.has_outline;
                word.outline_width=style.outline_width;
                word.outline=style.outline;
            }
        } else if(ext_magic==InkCover::magic && !covered) {
            r.offset+=4;covered=true;
            for(auto& page:result.pages)for(auto& word:page.words) {
                try{word.ink_cover=read_ink_cover_entry(r.bytes,r.offset);}
                catch(const std::runtime_error&){throw std::runtime_error("Invalid recognized text metadata.");}
                if(word.ink_cover && (word.ink_cover->width>page.desktop.width || word.ink_cover->height>page.desktop.height ||
                                      std::abs(word.ink_cover->dx)>InkCover::maximum_padding || std::abs(word.ink_cover->dy)>InkCover::maximum_padding))
                    throw std::runtime_error("Invalid recognized text metadata.");
            }
        } else r.end();
    }
    r.end();
    if(!std::isfinite(result.elapsed_ms) || result.elapsed_ms<0 || !std::isfinite(result.gpu_copy_ms) || result.gpu_copy_ms<0 ||
        !std::isfinite(result.copy_receipt_ms) || result.copy_receipt_ms<0 || result.masked_monitors>count)throw std::runtime_error("Invalid snapshot measurement.");
    return result;
}
inline QString reading_text(const Snapshot& snapshot,bool uncertain) {
    QString text;
    for(size_t i=0;i<snapshot.pages.size();++i) {
        const auto& page=snapshot.pages[i];text+=QStringLiteral("Monitor %1\n").arg(i+1);std::optional<unsigned> line;
        for(const auto& word:page.words)if(word.can_read(uncertain)) {
            if(line && *line!=word.line)text+='\n';else if(line)text+=' ';
            text+=word.text;line=word.line;
        }
        text+=QStringLiteral("\n\n");
    }
    return text;
}
}

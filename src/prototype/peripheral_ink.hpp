#pragma once
#include "pipeline.hpp"
#include <algorithm>
#include <string_view>

namespace okuread::prototype {
// Only exclude detached components when the literal proves it cannot have
// dots/accents. Unicode, punctuation and dotted ASCII letters keep them.
inline bool source_detached_marks(std::string_view text) noexcept {
    if(text.empty())return true;
    for(const unsigned char c:text)
        if(c=='i' || c=='j' || !((c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9')))return true;
    return false;
}
// A fallback retains its independently recognized rectangular crop, but the
// fallback flag itself never supplies geometry authority. All retries keep the
// same original pixels, palette, confidence and complete-fit requirements.
// The word-only part of the retry authority, known before any source colour
// is measured; speculative retry fits are launched only for these words.
inline bool unwarped_ink_retry_word(const Word& word) noexcept {
    return (word.geometry_valid || word.independently_qualified_rectangle) &&
        (!word.reading_fallback || word.independently_qualified_rectangle) &&
        !word.from_curve && !word.needs_verification && std::isfinite(word.confidence) && word.confidence>=.8F;
}
inline bool unwarped_ink_retry_authority(const Word& word,const gpu::Colors& colors) noexcept {
    return unwarped_ink_retry_word(word) && colors.valid==1;
}
// Both preceding searches must have completed and diagnosed the same refusal.
inline bool can_retry_peripheral_ink(const Word& word,const gpu::Colors& colors,
        const gpu::OrientedFit& original,const gpu::OrientedFit& band) noexcept {
    const auto complete_refusal=[](const gpu::OrientedFit& fit) {
        return fit.propagationComplete==1 && fit.fitted==0 && fit.reason==gpu::OrientedFitReason::UnanchoredInk;
    };
    return unwarped_ink_retry_authority(word,colors) &&
        complete_refusal(original) && complete_refusal(band);
}
// Outlined display text (white letters in a dark outline). Each outlined
// letter encloses its own tall fill; plain dark text encloses tall light only
// in counters (O, D, 0). The tall fills (gpu::OutlineFills) a recognized word
// must show before its colours are swapped: at least two fewer than its
// letters and three more than its characters that may have a tall counter:
// every ASCII letter or digit not known to be counterless, @ % & # and every
// non-ASCII character.
inline int outline_fills_required(std::string_view text) noexcept {
    constexpr std::string_view counterless="CEFGHIJKLMNSTUVWXYZcfhijklmnrstuvwxyz12357";
    int letters=0,counters=0;
    for(const unsigned char c:text) {
        if(c>=0x80){if((c&0xC0)!=0x80){++letters;++counters;}continue;}
        const bool alnum=(c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9');
        if(alnum)++letters;
        if((alnum && counterless.find(static_cast<char>(c))==std::string_view::npos) || c=='@' || c=='%' || c=='&' || c=='#')++counters;
    }
    return std::max({letters-2,counters+3,3});
}
}

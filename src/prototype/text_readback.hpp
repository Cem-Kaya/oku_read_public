#pragma once
#include <cstddef>
#include <span>
#include <string_view>

namespace okuread::prototype {
// Compare a native text control's readback with its source without allocating
// another whole document. RichEdit uses CR paragraph separators; CR/LF and LF
// are equivalent here. Every other UTF-16 code unit must match exactly.
template<class Character> class TextReadback final {
public:
    explicit TextReadback(std::basic_string_view<Character> expected):expected_(expected) { }
    bool consume(std::span<const Character> characters) noexcept {
        if(!valid_)return false;
        for(const auto character:characters) {
            if(previous_cr_ && character==Character('\n')) { previous_cr_=false;continue; }
            previous_cr_=character==Character('\r');
            const auto actual=previous_cr_?Character('\n'):character;
            if(position_==expected_.size())return valid_=false;
            auto wanted=expected_[position_++];
            if(wanted==Character('\r')) {
                wanted=Character('\n');
                if(position_<expected_.size() && expected_[position_]==Character('\n'))++position_;
            }
            if(actual!=wanted)return valid_=false;
            ++characters_;
        }
        return true;
    }
    [[nodiscard]] bool complete() const noexcept { return valid_ && position_==expected_.size(); }
    [[nodiscard]] std::size_t characters() const noexcept { return characters_; }
private:
    std::basic_string_view<Character> expected_;
    std::size_t position_{},characters_{};
    bool valid_{true},previous_cr_{};
};
}

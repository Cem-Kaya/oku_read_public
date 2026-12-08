#pragma once
#include <cstdint>
#include <stdexcept>

namespace okuread {
// Endpoints in the fitted quad's local 0..255 coordinate system.
struct LetterBand { std::uint8_t left, right, top, bottom; };
struct LetterBands {
    static constexpr unsigned capacity = 16;
    std::uint32_t count{};
    LetterBand values[capacity]{};
};
static_assert(sizeof(LetterBand)==4 && sizeof(LetterBands)==68);

template<class Text> bool simple_letter_run(const Text& text) {
    if (text.size()<2 || text.size()>LetterBands::capacity) return false;
    // One interior apostrophe or one final exclamation mark may occupy a
    // band in a mixed-capital run. Keep ordinary punctuation on the shaped path.
    bool mark=false;
    for (unsigned i=0; i<text.size(); ++i) {
        const auto c=text[i];
        if ((c>='A' && c<='Z') || (c>='a' && c<='z')) continue;
        if (mark || text.size()<4 ||
            !((c==0x27 && i>0 && i+1<text.size()) || (c=='!' && i+1==text.size()))) return false;
        mark=true;
    }
    return true;
}
template<class Read> LetterBands read_letter_bands(unsigned length, Read read) {
    LetterBands result;
    if (length<2 || length>LetterBands::capacity)
        throw std::runtime_error("Invalid recognized text metadata.");
    result.count=length;
    for(unsigned i=0; i<length; ++i) {
        const auto b=read();
        if(b.left>=b.right || b.top>=b.bottom || (i && result.values[i-1].right>=b.left))
            throw std::runtime_error("Invalid recognized text metadata.");
        result.values[i]=b;
    }
    return result;
}
}

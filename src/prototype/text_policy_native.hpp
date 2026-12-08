#pragma once
// Qt-free equivalents of the two QString/QChar behaviors the qualified
// decoder (src/prototype/snapshot.hpp + text_policy.hpp) depends on:
//   * QString::fromUtf8 + toUtf8 round-trip acceptance, and
//   * QChar classification inside high_risk_token (trimmed/isSpace plus the
//     per-unit accept decision with fileToken==false and supplementary letters).
// Equivalence is not assumed from Unicode tables. The classification bits in
// unicode_tables.hpp were measured exhaustively against the qualified oracle
// binary (every BMP unit, both probe shapes, plus a full supplementary-plane
// sweep), and the differential test suite re-checks byte equality against
// that oracle. Regenerate the tables when the oracle or Qt changes; never
// "fix" them from a Unicode database, which would change OCR acceptance.
#include "unicode_tables.hpp"
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

namespace okuread::native_decode {

// Strict UTF-8 -> UTF-16 with the oracle's acceptance set. Throws
// std::runtime_error("Invalid recognized text encoding.") exactly where the
// oracle's fromUtf8/toUtf8 round trip or control-unit check rejects.
// Measured oracle quirks reproduced here:
//   * overlong forms, CESU-8 surrogate encodings (even a well-formed pair),
//     scalars above U+10FFFF, F5/FE/FF leads, lone continuations and
//     truncated sequences reject;
//   * C1 controls and the U+FDD0/U+FFFE/U+FFFF noncharacters accept;
//   * a word-initial EF BB BF rejects, because QString::fromUtf8 strips it
//     as a BOM and the round trip then mismatches (middle/trailing BOMs are
//     ordinary U+FEFF units and stay);
//   * empty input rejects (the oracle's isEmpty check).
inline std::wstring decode_utf8_strict(const std::string& text) {
    const auto* p = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t n = text.size();
    if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF)
        throw std::runtime_error("Invalid recognized text encoding.");
    std::wstring out;
    out.reserve(n);
    std::size_t i = 0;
    const auto cont = [&](std::size_t k, unsigned lo, unsigned hi) {
        if (k >= n || p[k] < lo || p[k] > hi)
            throw std::runtime_error("Invalid recognized text encoding.");
        return static_cast<unsigned>(p[k] & 0x3F);
    };
    while (i < n) {
        const unsigned c = p[i];
        std::uint32_t cp{};
        if (c < 0x80) { cp = c; i += 1; }
        else if (c >= 0xC2 && c <= 0xDF) { cp = ((c & 0x1F) << 6) | cont(i + 1, 0x80, 0xBF); i += 2; }
        else if (c == 0xE0) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0xA0, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c >= 0xE1 && c <= 0xEC) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c == 0xED) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0x9F) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c >= 0xEE && c <= 0xEF) { cp = ((c & 0x0F) << 12) | (cont(i + 1, 0x80, 0xBF) << 6) | cont(i + 2, 0x80, 0xBF); i += 3; }
        else if (c == 0xF0) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x90, 0xBF) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else if (c >= 0xF1 && c <= 0xF3) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x80, 0xBF) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else if (c == 0xF4) { cp = ((c & 0x07) << 18) | (cont(i + 1, 0x80, 0x8F) << 12) | (cont(i + 2, 0x80, 0xBF) << 6) | cont(i + 3, 0x80, 0xBF); i += 4; }
        else throw std::runtime_error("Invalid recognized text encoding.");
        // The oracle rejects decoded units below 32 and unit 127. Only the
        // one-byte range can produce them, so this check is exact.
        if (cp < 32 || cp == 127)
            throw std::runtime_error("Invalid recognized text encoding.");
        if (cp < 0x10000) {
            out.push_back(static_cast<wchar_t>(cp));
        } else {
            cp -= 0x10000;
            out.push_back(static_cast<wchar_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<wchar_t>(0xDC00 + (cp & 0x3FF)));
        }
    }
    if (out.empty()) throw std::runtime_error("Invalid recognized text encoding.");
    return out;
}

// Port of okuread::prototype::high_risk_token (text_policy.hpp) onto UTF-16
// units. The trim, file-extension probe and '\\' exception are algorithmic
// and copied; the per-unit classification is the measured table. The table
// already encodes the oracle's '|' special case, its Symbol_Math /
// Number_Other / currency / ASCII-digit / letter rules and its literal
// punctuation set, for fileToken==false. Valid surrogate pairs are classified
// separately using scalar ranges measured against the independent Qt oracle.
inline bool high_risk_token(const std::wstring& text) {
    std::size_t first = 0, last = text.size();
    while (first < last && unit_is_space(static_cast<std::uint16_t>(text[first]))) ++first;
    while (last > first && unit_is_space(static_cast<std::uint16_t>(text[last - 1]))) --last;
    if (first == last) return true;
    const std::wstring_view token(text.data() + first, last - first);
    long long extension_at = -1;
    for (std::size_t k = token.size(); k-- > 0;) {
        if (token[k] == L'.') { extension_at = static_cast<long long>(k); break; }
    }
    bool file_token = extension_at > 0 &&
                      token.size() - static_cast<std::size_t>(extension_at) >= 2 &&
                      token.size() - static_cast<std::size_t>(extension_at) <= 17;
    for (std::size_t k = static_cast<std::size_t>(extension_at + 1); file_token && k < token.size(); ++k)
        file_token = (token[k] >= L'a' && token[k] <= L'z') || (token[k] >= L'A' && token[k] <= L'Z');
    for (std::size_t i = 0; i < token.size(); ++i) {
        const wchar_t ch = token[i];
        if (ch >= 0xd800 && ch <= 0xdbff) {
            if (i + 1 >= token.size() || token[i + 1] < 0xdc00 || token[i + 1] > 0xdfff) return true;
            const auto low = token[++i];
            const auto scalar = 0x10000U + ((static_cast<std::uint32_t>(ch) - 0xd800U) << 10) +
                                (static_cast<std::uint32_t>(low) - 0xdc00U);
            if (!scalar_accepted(scalar)) return true;
            continue;
        }
        if (unit_accepted(static_cast<std::uint16_t>(ch))) continue;
        if (file_token && ch == L'\\') continue;
        return true;
    }
    return false;
}

} // namespace okuread::native_decode

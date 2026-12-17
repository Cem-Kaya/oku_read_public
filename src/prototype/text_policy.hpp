// Extracted from OkuFlow src/common/ultra_clear_text.cpp at c0e33a22bcdd9e711a114d3c155134b36242534d.
// See third_party/okuflow/excerpts/provenance.json and LICENSE.
#pragma once
#include <QString>
#include "printed_alternatives.hpp"
namespace okuread::prototype {
inline bool high_risk_token(const QString& text)
{
    const QString token = text.trimmed();
    if (token.isEmpty()) {
        return true;
    }
    // Ordinary letters and ASCII digits, including isolated lookalikes, use
    // the same confidence, source-size and independent pixel-proof gates as
    // other printed text. Character shape alone is not a rejection rule.
    // The literal set also contains non-punctuation currency/math symbols.
    static const QString kPlainPunctuation =
        QStringLiteral(".,;:!?'\"()[]-/&%$+=*#@’‘“”–—€£");
    // A Windows separator keeps its conventional file-token exception.
    // Underscores are ordinary literal print (identifiers, not inferred
    // subscript layout), with the same confidence gate as neighbouring text.
    const auto extensionAt = token.lastIndexOf('.');
    bool fileToken = extensionAt > 0 && token.size() - extensionAt >= 2 &&
                     token.size() - extensionAt <= 17;
    for (qsizetype i = extensionAt + 1; fileToken && i < token.size(); ++i)
        fileToken = (token[i] >= QChar('a') && token[i] <= QChar('z')) ||
                    (token[i] >= QChar('A') && token[i] <= QChar('Z'));
    for (qsizetype i = 0; i < token.size(); ++i) {
        const QChar ch = token[i];
        // Classify a supplementary letter as one scalar, never as two
        // unsupported surrogate units. Emoji, unassigned scalars and lone
        // surrogates retain their previous rejection.
        if (ch.isHighSurrogate()) {
            if (i + 1 >= token.size() || !token[i + 1].isLowSurrogate()) return true;
            const auto scalar = QChar::surrogateToUcs4(ch, token[++i]);
            if (!QChar::isLetter(scalar) || QChar::category(scalar) == QChar::Letter_Modifier) return true;
            continue;
        }
        // A bare vertical stroke remains ambiguous with I/l/1 in notation.
        if (ch == QChar('|')) {
            if (!printed_alternation(static_cast<std::size_t>(token.size()), static_cast<std::size_t>(i),
                    [&](auto k) { return token[static_cast<qsizetype>(k)].unicode(); })) return true;
            continue;
        }
        // A recognized mathematical glyph is not a layout reconstruction.
        // Keep its literal character; source geometry, font support and pixel
        // proof still decide whether it can be shown. In particular, Unicode
        // superscripts and fractions already carry their own glyph shape.
        if (ch.category() == QChar::Symbol_Math ||
            ch.category() == QChar::Number_Other || ch.category() == QChar::Symbol_Currency ||
            ch == QChar(0x25b3) || ch == QChar(0x00b0) ||
            ch == QChar(0x00a9) || ch == QChar(0x00ae) || ch == QChar(0x2122) ||
            ch == QChar(0x2103) || ch == QChar(0x2109))
            continue;
        if (ch.isDigit()) {
            // Full-width decimal glyphs are ordinary printed digits too.
            // Preserve their literal spelling; other scripts keep their gate.
            if (ch.unicode() > 0x7f && !(ch.unicode() >= 0xff10 && ch.unicode() <= 0xff19)) {
                return true;
            }
            continue;
        }
        if (ch.isLetter()) {
            // These dictionary-supported Japanese spelling marks are letters,
            // not superscript notation. Preserve the literal spelling.
            const auto u = ch.unicode();
            const bool japanese_mark = u == 0x3005 || u == 0x3035 || u == 0x309d || u == 0x309e ||
                                       u == 0x30fc || u == 0x30fd || u == 0x30fe || u == 0xff9e || u == 0xff9f;
            if (ch.category() == QChar::Letter_Modifier && !japanese_mark) {
                return true;
            }
            continue;
        }
        // Normal Unicode punctuation is printed text, including middle dots,
        // bullets and language-specific commas/quotes. A recognizer may join
        // it to several words; the separator must not make that whole chunk
        // uncertain. Other connector notation keeps its previous restriction.
        if (ch == QChar('_') ||
            (ch.isPunct() && ch.category() != QChar::Punctuation_Connector && ch != QChar('\\')))
            continue;
        if (!kPlainPunctuation.contains(ch) &&
            !(fileToken && ch == QChar('\\'))) {
            return true; // Unsupported/control characters keep their original pixels.
        }
    }
    return false;
}
}

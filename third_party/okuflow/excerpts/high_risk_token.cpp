bool IsHighRiskToken(const QString& text)
{
    const QString token = text.trimmed();
    if (token.isEmpty()) {
        return true;
    }
    // Ordinary letters and ASCII digits, including isolated lookalikes, use
    // the same confidence, source-size and independent pixel-proof gates as
    // other printed text. Character shape alone is not a rejection rule.
    static const QString kPlainPunctuation =
        QStringLiteral(".,;:!?'\"()[]-/&%$+=*#@’‘“”–—€£");
    // Underscores and Windows separators in a conventional file token are
    // ordinary print, not subscript notation. Require a letter-only extension
    // so this exception cannot turn x_2 or a_b into accepted mathematics.
    const auto extensionAt = token.lastIndexOf('.');
    bool fileToken = extensionAt > 0 && token.size() - extensionAt >= 2 &&
                     token.size() - extensionAt <= 17;
    for (qsizetype i = extensionAt + 1; fileToken && i < token.size(); ++i)
        fileToken = (token[i] >= QChar('a') && token[i] <= QChar('z')) ||
                    (token[i] >= QChar('A') && token[i] <= QChar('Z'));
    for (const QChar ch : token) {
        // A bare vertical stroke remains ambiguous with I/l/1 in notation.
        if (ch == QChar('|')) return true;
        // A recognized mathematical glyph is not a layout reconstruction.
        // Keep its literal character; source geometry, font support and pixel
        // proof still decide whether it can be shown. In particular, Unicode
        // superscripts and fractions already carry their own glyph shape.
        if (ch.category() == QChar::Symbol_Math ||
            ch.category() == QChar::Number_Other || ch == QChar(0x25b3) || ch == QChar(0x00b0))
            continue;
        if (ch.isDigit()) {
            // Other decimal digit scripts retain the existing policy.
            if (ch.unicode() > 0x7f) {
                return true;
            }
            continue;
        }
        if (ch.isLetter()) {
            if (ch.category() == QChar::Letter_Modifier) {
                return true;
            }
            continue;
        }
        if (!kPlainPunctuation.contains(ch) &&
            !(fileToken && (ch == QChar('_') || ch == QChar('\\')))) {
            return true; // Unsupported/control characters keep their original pixels.
        }
    }
    return false;
}

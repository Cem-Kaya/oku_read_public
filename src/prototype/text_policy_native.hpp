#pragma once
// Qt-free equivalents of the two QString/QChar behaviors the qualified
// decoder (src/prototype/snapshot.hpp + text_policy.hpp) depends on:
//   * QString::fromUtf8 + toUtf8 round-trip acceptance, and
//   * QChar classification inside high_risk_token (trimmed/isSpace plus the
//     per-unit accept decision with fileToken==false and supplementary letters).
// Implemented in src/prototype/snapshot_native.cpp against the measured
// unicode_tables.hpp so only that translation unit parses the tables.
#include <okuread/prototype/text_unit.hpp>
#include <string>

namespace okuread::native_decode {

text_string decode_utf8_strict(const std::string& text);
bool high_risk_token(const text_string& text);

} // namespace okuread::native_decode

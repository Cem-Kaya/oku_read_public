#pragma once
// One UTF-16 code unit of recognized text, as the reading, snapshot, drawing
// and control-placement code store it. Windows keeps wchar_t, so its types,
// Win32 calls and wire bytes stay exactly as they were. On Linux wchar_t holds
// four bytes, so char16_t takes its place. Both are two bytes, and the wire
// formats match. See docs/decisions/0028-linux-build.md.
#include <string>
#include <string_view>
#ifdef _WIN32
#include <cwctype>
#else
#include <locale.h>
#include <stdexcept>
#include <wctype.h>
#endif

#ifdef _WIN32
#define OKUREAD_TEXT(literal) L##literal
#else
#define OKUREAD_TEXT(literal) u##literal
#endif

namespace okuread {
#ifdef _WIN32
using text_unit = wchar_t;
#else
using text_unit = char16_t;
#endif
using text_string = std::basic_string<text_unit>;
using text_view = std::basic_string_view<text_unit>;
static_assert(sizeof(text_unit) == 2);

template <class Integer> text_string text_number(Integer value)
{
#ifdef _WIN32
    return std::to_wstring(value);
#else
    const auto digits = std::to_string(value);
    return text_string(digits.begin(), digits.end());
#endif
}

// Character classes as the Windows build sees them in the C locale, which it
// never changes: letters and digits of every script, lower case of every
// script, but lower-casing of A-Z only.
#ifdef _WIN32
inline bool text_is_alnum(text_unit c) { return std::iswalnum(c) != 0; }
inline bool text_is_lower(text_unit c) { return std::iswlower(c) != 0; }
inline text_unit text_lower(text_unit c) { return static_cast<text_unit>(std::towlower(c)); }
#else
namespace detail {
// glibc's C locale classifies ASCII only; its built-in C.UTF-8 locale covers
// Unicode. The process locale is never changed.
inline locale_t unicode_classes()
{
    static const locale_t classes = newlocale(LC_CTYPE_MASK, "C.UTF-8", locale_t{});
    if (!classes)
        throw std::runtime_error("The C.UTF-8 locale is missing.");
    return classes;
}
} // namespace detail
inline bool text_is_alnum(text_unit c) { return iswalnum_l(c, detail::unicode_classes()) != 0; }
inline bool text_is_lower(text_unit c) { return iswlower_l(c, detail::unicode_classes()) != 0; }
inline text_unit text_lower(text_unit c) { return c >= u'A' && c <= u'Z' ? static_cast<text_unit>(c - u'A' + u'a') : c; }
#endif
} // namespace okuread

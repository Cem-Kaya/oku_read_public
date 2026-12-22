#pragma once
// Report an issue (decision 0027): the question, its choices, the lines the
// strip says afterwards and the checks that decide whether pictures may be
// taken. Window-free: nothing here captures, touches the clipboard, opens a
// browser or creates a window.
#include <cstddef>
#include <string_view>

namespace okuread::native_ui
{
// Also the private test property OkuRead.Test.ReportChoice.
enum class ReportChoice : unsigned
{
    none = 0,
    with_screenshots = 1,
    without_screenshots = 2,
    cancel = 3
};

// The question. Cancel is the default and has the keyboard first.
inline constexpr wchar_t report_title[] = L"Report an issue \u00b7 OkuRead";
inline constexpr wchar_t report_heading[] = L"Open a new GitHub issue?";
inline constexpr wchar_t report_body[] =
    L"Opening the draft sends GitHub details about Windows, your GPUs, displays and OkuRead settings. Your browser "
    L"may save them in its history. OkuRead submits nothing. You decide whether to post a public issue.\r\n\r\n"
    L"Check every monitor for private information. Screenshots replace your clipboard with one image of all monitors "
    L"without and with OkuRead text, which may be from an earlier read. Other apps can read the clipboard.\r\n\r\n"
    L"A link cannot attach files. Press Ctrl+V in the draft only if you want to upload the image. Anyone with its "
    L"link can see it immediately, even if you never submit the issue.";
inline constexpr wchar_t report_with_label[] = L"Open GitHub with &screenshots copied";
inline constexpr wchar_t report_without_label[] = L"Open &without screenshots";
inline constexpr wchar_t report_cancel_label[] = L"Cancel";
inline constexpr wchar_t report_with_help[] =
    L"Replaces the clipboard with one picture of every monitor, without and with OkuRead's text, then opens GitHub.";
inline constexpr wchar_t report_without_help[] = L"Opens GitHub. Nothing is copied.";
inline constexpr wchar_t report_cancel_help[] = L"Closes this question. Nothing is copied or opened.";

// What may stop the pictures, checked before the question and again after
// the choice. A test run is decided separately: it never captures.
struct ReportFacts
{
    bool reading{};             // A read is requested or running.
    bool unsettled{};           // Publication, setup, Settings, closing, quitting or a desktop change.
    bool document_capturable{}; // Read document is shown without capture exclusion.
};
enum class ReportRefusal
{
    none,
    reading,
    unsettled,
    document
};
[[nodiscard]] constexpr ReportRefusal report_screenshots_refusal(const ReportFacts &facts) noexcept
{
    if (facts.unsettled)
        return ReportRefusal::unsettled;
    if (facts.reading)
        return ReportRefusal::reading;
    if (facts.document_capturable)
        return ReportRefusal::document;
    return ReportRefusal::none;
}

// What the strip says. Each line says what did and did not happen.
inline constexpr wchar_t report_cancelled_line[] = L"Report cancelled \u00b7 Nothing copied or opened";
inline constexpr wchar_t report_opened_with_line[] =
    L"GitHub opened \u00b7 Press Ctrl+V in the issue to paste the screenshots \u00b7 Remove private details before you submit";
inline constexpr wchar_t report_opened_without_line[] =
    L"GitHub opened \u00b7 Remove private details before you submit";
inline constexpr wchar_t report_test_line[] =
    L"Report an issue is off in this test run \u00b7 Nothing captured, copied or opened";
inline constexpr wchar_t report_wait_line[] = L"Reading the screen \u00b7 Report an issue when it finishes";
inline constexpr wchar_t report_link_failed_line[] = L"Report not opened \u00b7 The GitHub link could not be made";
inline constexpr wchar_t report_link_failed_copied_line[] =
    L"Screenshots copied, but the GitHub link could not be made \u00b7 Nothing opened";
inline constexpr wchar_t report_browser_failed_line[] = L"The browser did not open \u00b7 Nothing was sent";
inline constexpr wchar_t report_browser_failed_copied_line[] =
    L"Screenshots copied, but the browser did not open \u00b7 Nothing was sent";
inline constexpr wchar_t report_exclusion_failed_line[] =
    L"Screenshots not taken \u00b7 OkuRead could not keep its own windows out of them \u00b7 Nothing copied or opened";
inline constexpr wchar_t report_capture_failed_line[] =
    L"Screenshots not copied \u00b7 GitHub not opened \u00b7 Try again, or choose Open without screenshots";
[[nodiscard]] constexpr const wchar_t *report_refusal_line(ReportRefusal refusal) noexcept
{
    switch (refusal)
    {
    case ReportRefusal::reading:
        return L"Screenshots not taken \u00b7 A read is running \u00b7 Nothing copied or opened. Try again when it finishes";
    case ReportRefusal::unsettled:
        return L"Screenshots not taken \u00b7 OkuRead is busy \u00b7 Nothing copied or opened. Try again in a moment";
    case ReportRefusal::document:
        return L"Screenshots not taken \u00b7 Read document would appear in them \u00b7 Close it or turn off screenshots "
               L"in Settings, then try again";
    case ReportRefusal::none:
        break;
    }
    return L"";
}

// The only addresses handed to the browser: the public repository's new
// issue form (decision 0027), optionally with a query, in URL characters only.
inline constexpr std::wstring_view report_url_prefix = L"https://github.com/Cem-Kaya/oku_read_public/issues/new";
inline constexpr std::size_t report_url_limit = 8000;
[[nodiscard]] constexpr bool report_url_acceptable(std::wstring_view url) noexcept
{
    if (url.size() > report_url_limit || !url.starts_with(report_url_prefix))
        return false;
    const auto rest = url.substr(report_url_prefix.size());
    if (!rest.empty() && rest.front() != L'?')
        return false;
    constexpr std::wstring_view marks = L"-._~:/?#[]@!$&'()*+,;=%";
    const auto hex = [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    };
    for (std::size_t i = 0; i < rest.size(); ++i)
    {
        const auto c = rest[i];
        const bool plain = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
                           marks.find(c) != std::wstring_view::npos;
        if (!plain)
            return false;
        if (c == L'%' && (i + 2 >= rest.size() || !hex(rest[i + 1]) || !hex(rest[i + 2])))
            return false;
    }
    return true;
}
} // namespace okuread::native_ui

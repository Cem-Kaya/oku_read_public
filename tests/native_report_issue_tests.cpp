#include "report_issue.hpp"
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Window-free checks of the Report an issue draft: generated values only. No
// windows, capture, clipboard, browser, network, registry or display queries.
namespace
{
using namespace okuread::native_ui::issue_report;
using okuread::prototype::WorkflowFailure;

unsigned failures{}, checks{};
void check(bool passed, const char *what, int line)
{
    ++checks;
    if (passed)
        return;
    ++failures;
    std::printf("FAILED line %d: %s\n", line, what);
}
#define CHECK(condition) check((condition), #condition, __LINE__)
bool contains(std::wstring_view text, std::wstring_view part) { return text.find(part) != std::wstring_view::npos; }
std::size_t count(std::wstring_view text, std::wstring_view part)
{
    std::size_t n{};
    for (auto at = text.find(part); at != std::wstring_view::npos; at = text.find(part, at + part.size()))
        ++n;
    return n;
}

// Independent strict decoder: %XX bytes, then UTF-8 to UTF-16. Any literal
// character outside the unreserved set, bad escape or bad UTF-8 fails.
std::optional<std::wstring> decode(std::wstring_view encoded)
{
    std::string bytes;
    const auto hex = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9')
            return c - L'0';
        if (c >= L'A' && c <= L'F')
            return c - L'A' + 10;
        return -1; // Lowercase is not produced.
    };
    for (std::size_t i = 0; i < encoded.size(); ++i)
    {
        const auto c = encoded[i];
        if (c == L'%')
        {
            if (i + 2 >= encoded.size())
                return std::nullopt;
            const int high = hex(encoded[i + 1]), low = hex(encoded[i + 2]);
            if (high < 0 || low < 0)
                return std::nullopt;
            bytes += static_cast<char>(high * 16 + low);
            i += 2;
        }
        else if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'-' ||
                 c == L'.' || c == L'_' || c == L'~')
            bytes += static_cast<char>(c);
        else
            return std::nullopt;
    }
    std::wstring out;
    for (std::size_t i = 0; i < bytes.size();)
    {
        const auto b = static_cast<unsigned char>(bytes[i]);
        const std::size_t length = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
        if (!length || i + length > bytes.size())
            return std::nullopt;
        char32_t value = length == 1 ? b : length == 2 ? (b & 0x1F) : length == 3 ? (b & 0x0F) : (b & 0x07);
        for (std::size_t k = 1; k < length; ++k)
        {
            const auto next = static_cast<unsigned char>(bytes[i + k]);
            if ((next & 0xC0) != 0x80)
                return std::nullopt;
            value = (value << 6) | (next & 0x3F);
        }
        const char32_t minimum[]{0, 0, 0x80, 0x800, 0x10000};
        if (value < minimum[length] || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF))
            return std::nullopt;
        if (value < 0x10000)
            out += static_cast<wchar_t>(value);
        else
        {
            out += static_cast<wchar_t>(0xD800 + ((value - 0x10000) >> 10));
            out += static_cast<wchar_t>(0xDC00 + ((value - 0x10000) & 0x3FF));
        }
        i += length;
    }
    return out;
}

struct Parts
{
    std::wstring title, body;
};
// Splits a draft link at its fixed prefix and decodes both parameters.
std::optional<Parts> parse(std::wstring_view url)
{
    const auto prefix = std::wstring(new_issue_url) + L"?title=";
    if (!url.starts_with(prefix))
        return std::nullopt;
    url.remove_prefix(prefix.size());
    const auto split = url.find(L"&body=");
    if (split == std::wstring_view::npos)
        return std::nullopt;
    auto title_text = decode(url.substr(0, split));
    auto body_text = decode(url.substr(split + 6));
    if (!title_text || !body_text)
        return std::nullopt;
    return Parts{std::move(*title_text), std::move(*body_text)};
}

constexpr std::uint64_t intel_luid = 0x0000000100001234ULL, nvidia_luid = 0x0000000200005678ULL,
                        second_nvidia_luid = 0x000000030000ABCDULL;

GpuInfo gpu(std::uint64_t luid, std::uint32_t vendor, std::wstring name, std::array<std::uint16_t, 4> driver)
{
    GpuInfo value;
    value.adapter = luid;
    value.vendor = vendor;
    value.name = std::move(name);
    value.dedicated_bytes = vendor == nvidia_vendor ? 8ULL << 30 : 128ULL << 20;
    value.driver = driver;
    return value;
}
DisplayInfo display(long x, long y, unsigned width, unsigned height, unsigned dpi, std::uint64_t adapter, bool primary = false)
{
    DisplayInfo value;
    value.x = x;
    value.y = y;
    value.width = width;
    value.height = height;
    value.dpi = dpi;
    value.refresh_hz = 60;
    value.rotation = width < height ? 90U : 0U;
    value.hdr = false;
    value.primary = primary;
    value.source_adapters = {adapter};
    return value;
}
// A hybrid laptop with an external portrait display.
Diagnostics hybrid_laptop()
{
    Diagnostics d;
    d.app_version = L"0.2.34";
    d.installed_build = true;
    d.windows_major = 10;
    d.windows_build = 26100;
    d.windows_revision = 2605;
    d.windows_release = L"24H2";
    d.architecture = L"x64";
    d.gpus = {gpu(intel_luid, 0x8086, L"Intel(R) UHD Graphics", {31, 0, 101, 5186}),
              gpu(nvidia_luid, nvidia_vendor, L"NVIDIA GeForce RTX 4070 Laptop GPU", {32, 0, 15, 6614})};
    d.displays = {display(0, 0, 2560, 1440, 144, intel_luid, true), display(2560, -240, 1080, 1920, 96, nvidia_luid)};
    d.text_scale_percent = 125;
    d.models_place = 2;
    d.raster_workers = 2;
    return d;
}

void encoding()
{
    CHECK(percent_encode(L"AZaz09-._~") == L"AZaz09-._~");
    CHECK(percent_encode(L"a b\n") == L"a%20b%0A");
    CHECK(percent_encode(L"&=?#+/%") == L"%26%3D%3F%23%2B%2F%25");
    CHECK(percent_encode(L"\u00e9") == L"%C3%A9");
    CHECK(percent_encode(L"\u20ac") == L"%E2%82%AC");
    CHECK(percent_encode(L"\xD83D\xDE00") == L"%F0%9F%98%80"); // U+1F600 as a surrogate pair.
    CHECK(percent_encode(std::wstring(1, static_cast<wchar_t>(0xD800))) == L"%EF%BF%BD");
    CHECK(percent_encode(std::wstring(1, static_cast<wchar_t>(0xDC00)) + L"a") == L"%EF%BF%BDa");
    const std::wstring mixed = L"Caf\u00e9 \xD83D\xDE00 & 100% <b>";
    CHECK(decode(percent_encode(mixed)) == mixed);
}

void values()
{
    CHECK(clean_value(L"  NVIDIA\t GeForce\r\n RTX  ") == L"NVIDIA GeForce RTX");
    CHECK(clean_value(L"Intel(R) UHD Graphics") == L"Intel(R) UHD Graphics");
    CHECK(clean_value(L"a`b") == L"a'b");
    CHECK(clean_value(L"evil\u202egnp.exe") == L"evilgnp.exe");
    CHECK(clean_value(L"zero\u200bwidth\ufeff") == L"zerowidth");
    CHECK(clean_value(std::wstring(L"nul") + L'\0' + L"byte\x7f") == L"nulbyte");
    CHECK(clean_value(L"\u00c7ift GPU") == L"\u00c7ift GPU");
    CHECK(clean_value(L"") == L"unknown");
    CHECK(clean_value(L" \u200b ") == L"unknown");
    CHECK(clean_value(std::wstring(1, static_cast<wchar_t>(0xD800))) == L"unknown");
    // Nothing is cut short.
    const std::wstring long_name(300, L'x');
    CHECK(clean_value(long_name) == long_name);
}

void shapes()
{
    CHECK(aspect_ratio(2560, 1440) == L"16:9 (1.78:1)");
    CHECK(aspect_ratio(1920, 1200) == L"8:5 (1.60:1)");
    CHECK(aspect_ratio(1366, 768) == L"683:384 (1.78:1)");
    CHECK(aspect_ratio(3440, 1440) == L"43:18 (2.39:1)");
    CHECK(aspect_ratio(5120, 1440) == L"32:9 (3.56:1)");
    CHECK(aspect_ratio(1024, 768) == L"4:3 (1.33:1)");
    CHECK(aspect_ratio(1080, 1920) == L"9:16 (0.56:1)");
    CHECK(aspect_ratio(1920, 1920) == L"1:1 (1.00:1)");
    CHECK(aspect_ratio(11520, 2160) == L"16:3 (5.33:1)");
    CHECK(aspect_ratio(0, 1080) == L"ratio unknown");
    CHECK(memory_size(8ULL << 30) == L"8 GB");
    CHECK(memory_size((8ULL << 30) - (200ULL << 20)) == L"7.8 GB");
    CHECK(memory_size(128ULL << 20) == L"128 MB");
    CHECK(driver_version(gpu(nvidia_luid, nvidia_vendor, L"RTX", {32, 0, 15, 6614})) == L"driver 32.0.15.6614 (NVIDIA 566.14)");
    CHECK(driver_version(gpu(nvidia_luid, nvidia_vendor, L"RTX", {31, 0, 15, 612})) == L"driver 31.0.15.612 (NVIDIA 506.12)");
    CHECK(driver_version(gpu(intel_luid, 0x8086, L"UHD", {31, 0, 101, 5186})) == L"driver 31.0.101.5186");
    GpuInfo unknown_driver;
    CHECK(driver_version(unknown_driver) == L"driver unknown");
    CHECK(hresult_text(0x887A0005U) == L"0x887A0005");
}

void reader_gpu()
{
    auto d = hybrid_laptop();
    CHECK(reader_gpus(d) == L"unknown");
    d.last_read.emplace();
    d.last_read->monitors = 2;
    d.gpus.push_back(gpu(second_nvidia_luid, nvidia_vendor, L"NVIDIA RTX A2000", {32, 0, 15, 6614}));
    // Neither display is on GPU 3. The worker explicitly chose it.
    d.last_read->adapters = {second_nvidia_luid};
    CHECK(reader_gpus(d) == L"GPU 3 (NVIDIA RTX A2000)");
    d.last_read->adapters.push_back(nvidia_luid);
    const auto text = body(d, false, d.gpus.size(), d.displays.size());
    CHECK(contains(text, L"GPU 3 (NVIDIA RTX A2000), GPU 2 (NVIDIA GeForce RTX 4070 Laptop GPU)"));
    CHECK(!contains(text, std::to_wstring(second_nvidia_luid)));
    d.gpus.pop_back();
    CHECK(reader_gpus(d) == L"unknown, GPU 2 (NVIDIA GeForce RTX 4070 Laptop GPU)");
    d.last_read->adapters.clear();
    CHECK(reader_gpus(d) == L"unknown");
}

void draft_shape()
{
    const auto d = hybrid_laptop();
    const auto url = draft_url(d, false);
    CHECK(!url.empty() && url.size() <= maximum_url_length);
    CHECK(url.starts_with(L"https://github.com/Cem-Kaya/oku_read_public/issues/new?title="));
    CHECK(count(url, L"?") == 1 && count(url, L"&") == 1 && count(url, L"=") == 2);
    const auto parts = parse(url);
    CHECK(parts.has_value());
    if (!parts)
        return;
    CHECK(parts->title == title(d));
    CHECK(parts->title == L"OkuRead 0.2.34: describe the problem in a few words");
    CHECK(parts->body == body(d, false, d.gpus.size(), d.displays.size()));
    const auto &text = parts->body;
    CHECK(text.starts_with(L"**Delete this line while editing to show you have reviewed this draft."));
    CHECK(contains(text, L"GitHub creates the issue only when you submit it"));
    for (const auto *heading : {L"### What happened?", L"### What did you expect to happen?", L"### Steps to reproduce",
                                L"### How often does it happen?", L"### Zoom level (optional)", L"### Technical details"})
        CHECK(contains(text, heading));
    CHECK(contains(text, L"OkuRead does not detect it.\n"));
    CHECK(!contains(text, L"### Screenshot"));
    CHECK(!contains(text, L"Ctrl+V"));
    CHECK(!contains(text, L"\r"));
    CHECK(count(text, L"```") == 2);
    CHECK(text.ends_with(L"\n```\n"));
    CHECK(contains(text, L"OkuRead 0.2.34, installed build\n"));
    CHECK(contains(text, L"Windows 11 24H2, build 26100.2605, x64\n"));
    CHECK(contains(text, L"GPU 1: Intel(R) UHD Graphics, 128 MB dedicated, driver 31.0.101.5186\n"));
    CHECK(contains(text, L"GPU 2: NVIDIA GeForce RTX 4070 Laptop GPU, 8 GB dedicated, driver 32.0.15.6614 (NVIDIA 566.14)\n"));
    CHECK(contains(text, L"Display 1, primary: 2560x1440, 16:9 (1.78:1), landscape, scale 150%, 60 Hz, HDR off, at 0,0; "
                         L"shown by GPU 1\n"));
    CHECK(contains(text, L"Display 2: 1080x1920, 9:16 (0.56:1), portrait, rotated 90, scale 100%, 60 Hz, HDR off, at "
                         L"2560,-240; shown by GPU 2\n"));
    CHECK(contains(text, L"Desktop span: 3640x1920, 91:48 (1.90:1)\n"));
    CHECK(contains(text, L"Windows text size 125%; high contrast off\n"));
    CHECK(contains(text, L"auto refresh off, every 3 seconds"));
    CHECK(contains(text, L"Models now in GPU"));
    CHECK(contains(text, L"OCR GPU selection: unknown"));
    CHECK(contains(text, L"OCR path: no backend selected"));
    auto selected = d;
    selected.backend = okuread::prototype::accelerator::Backend::tensorrt;
    CHECK(contains(body(selected, false, 2, 2), L"Windows Graphics Capture, D3D11, CUDA, TensorRT"));
    selected.backend = okuread::prototype::accelerator::Backend::directml;
    CHECK(contains(body(selected, false, 2, 2), L"Windows Graphics Capture, D3D11, D3D12, DirectML"));
    CHECK(!contains(text, L"not listed"));
    CHECK(!contains(text, L"Last read"));
}

void screenshot_section()
{
    const auto d = hybrid_laptop();
    const auto parts = parse(draft_url(d, true));
    CHECK(parts.has_value());
    if (!parts)
        return;
    const auto &text = parts->body;
    CHECK(count(text, L"### Screenshot\n") == 1);
    CHECK(contains(text, L"one image of all your monitors"));
    CHECK(contains(text, L"original screen is at the top"));
    CHECK(contains(text, L"OkuRead's text, which can come from an earlier read, is below it"));
    CHECK(contains(text, L"press Ctrl+V"));
    CHECK(contains(text, L"GitHub uploads a pasted image immediately"));
    CHECK(contains(text, L"even if you never submit this issue"));
    // The paste goes before the technical details.
    CHECK(text.find(L"### Screenshot") < text.find(L"### Technical details"));
}

void status_and_failures()
{
    auto d = hybrid_laptop();
    d.state = okuread::prototype::WorkflowState::error;
    d.failure = WorkflowFailure::hybrid_capture;
    d.reader_lost = true;
    d.last_read = LastRead{2, 1, 3, 0x887A0005U, 412400, 530000, {}};
    const auto parts = parse(draft_url(d, false));
    CHECK(parts.has_value());
    if (!parts)
        return;
    CHECK(parts->title == L"OkuRead 0.2.34: " + std::wstring(okuread::prototype::failure_brief(WorkflowFailure::hybrid_capture)));
    CHECK(contains(parts->body, L"Status: error; last problem: "));
    CHECK(contains(parts->body, L"(hybrid_capture)"));
    CHECK(contains(parts->body, L"link to the reader lost"));
    CHECK(contains(parts->body, L"Last read with timing: 2 monitors, 1 read across GPUs, OCR 412 ms, total 530 ms; capture "
                                L"failed at session, 0x887A0005\n"));
    // Every failure category has a name and a fixed brief.
    for (unsigned i = 0; i < okuread::prototype::workflow_failure_count; ++i)
    {
        auto each = hybrid_laptop();
        each.failure = static_cast<WorkflowFailure>(i);
        const auto text = status_lines(each);
        CHECK(contains(text, L"(" + std::wstring(failure_codes[i]) + L")"));
        CHECK(!contains(text, L"(unknown)"));
    }
}

void settings_wording()
{
    auto d = hybrid_laptop();
    d.settings.interval_ms = 1234; // Not a listed choice.
    d.settings.extra_models = false;
    d.settings.shortcuts[0].key ^= 1;
    d.shortcuts_unavailable = 2;
    d.windows_build = 19045;
    d.windows_release = L"22H2";
    d.windows_revision = 0;
    const auto text = diagnostics_text(d, d.gpus.size(), d.displays.size());
    CHECK(contains(text, L"every 1234 ms"));
    CHECK(contains(text, L"extra models off (Medium detector and recognizer)"));
    CHECK(contains(text, L"shortcuts changed, 2 unavailable"));
    CHECK(contains(text, L"Windows 10 22H2, build 19045, x64\n"));
    Diagnostics empty;
    const auto bare = diagnostics_text(empty, 0, 0);
    CHECK(contains(bare, L"OkuRead version unknown, development build\n"));
    CHECK(contains(bare, L"Windows version unknown"));
    CHECK(contains(bare, L"GPUs: none reported by Windows\n"));
    CHECK(!contains(bare, L"Desktop span"));
}

void privacy()
{
    auto d = hybrid_laptop();
    // Hostile driver text: a fence break, a mention, an issue link and a bidi override.
    d.gpus[0].name = L"GPU```\n@someone #1 \u202eevil";
    const auto parts = parse(draft_url(d, true));
    CHECK(parts.has_value());
    if (!parts)
        return;
    const auto &text = parts->body;
    CHECK(count(text, L"```") == 2);                         // Still one closed code block.
    CHECK(contains(text, L"GPU 1: GPU''' @someone #1 evil,")); // On one line, inside the block.
    CHECK(text.find(L"@someone") > text.find(L"```text\n") && text.find(L"@someone") < text.rfind(L"```"));
    CHECK(!contains(text, L"\u202e"));
    // Adapter LUIDs match displays only and are never written.
    for (const auto luid : {intel_luid, nvidia_luid})
    {
        CHECK(!contains(text, std::to_wstring(luid)));
        CHECK(!contains(text, std::to_wstring(luid & 0xFFFFFFFFULL)));
    }
    CHECK(!contains(text, L"1234") && !contains(text, L"5678"));
    // No value is guessed for the zoom field; the person types it.
    constexpr std::wstring_view field = L"OkuRead does not detect it.";
    const auto zoom = text.find(L"### Zoom level (optional)\n");
    const auto blank = zoom == std::wstring::npos ? zoom : text.find(field, zoom);
    CHECK(blank != std::wstring::npos && text.compare(blank + field.size(), 2, L"\n\n") == 0);
    for (const auto *absent : {L"C:\\", L"Users", L"\\\\", L"http", L"OCR text", L"window title:"})
        CHECK(!contains(text.substr(text.find(L"```text")), absent));
}

void length_bound()
{
    auto d = hybrid_laptop();
    d.gpus.clear();
    d.displays.clear();
    for (unsigned i = 0; i < maximum_gpus; ++i)
        d.gpus.push_back(gpu(0x100 + i, i ? 0x8086 : nvidia_vendor, std::wstring(120, L'\u00e7'), {31, 0, 101, 5186}));
    for (unsigned i = 0; i < maximum_displays; ++i)
        d.displays.push_back(display(static_cast<long>(i) * 7680, 0, 7680, 4320, 192, 0x100 + i % maximum_gpus, i == 0));
    for (const bool copied : {false, true})
    {
        const auto url = draft_url(d, copied);
        CHECK(!url.empty() && url.size() <= maximum_url_length);
        const auto parts = parse(url);
        CHECK(parts.has_value());
        if (!parts)
            continue;
        const auto &text = parts->body;
        // Whole lines are left out and counted; the end of the block is intact.
        CHECK(contains(text, L"Displays not listed to fit the link: "));
        CHECK(contains(text, L"GPUs not listed to fit the link: "));
        CHECK(text.ends_with(L"OCR GPU selection: unknown\n```\n"));
        CHECK(count(text, L"```") == 2);
        CHECK(contains(text, L"**Delete this line") && contains(text, L"### Technical details"));
        CHECK(contains(text, L"### Screenshot") == copied);
        // Every listed display line is complete.
        for (std::size_t at = text.find(L"\nDisplay "); at != std::wstring::npos; at = text.find(L"\nDisplay ", at + 1))
        {
            const auto end = text.find(L'\n', at + 1);
            const auto line = std::wstring_view(text).substr(at + 1, end - at - 1);
            CHECK(contains(line, L"7680x4320, 16:9 (1.78:1)") && contains(line, L"; shown by GPU"));
        }
        // The listed count plus the note accounts for every display.
        const auto listed = count(text, L"\nDisplay ");
        constexpr std::wstring_view note_text = L"Displays not listed to fit the link: ";
        const auto note = text.find(note_text);
        CHECK(note != std::wstring::npos && std::stoul(text.substr(note + note_text.size())) + listed == maximum_displays);
    }
    // A link that cannot fit even without displays or GPUs is refused, not cut.
    CHECK(draft_url(d, false, 200).empty());
    CHECK(draft_url(hybrid_laptop(), false, 60).empty());
    // Displays beyond the collection bound are counted too.
    auto many = hybrid_laptop();
    many.displays_not_collected = 3;
    CHECK(contains(diagnostics_text(many, 2, 2), L"Displays not listed to fit the link: 3\n"));
}
} // namespace

int main()
{
    encoding();
    values();
    shapes();
    reader_gpu();
    draft_shape();
    screenshot_section();
    status_and_failures();
    settings_wording();
    privacy();
    length_bound();
    if (failures)
    {
        std::printf("{\"event\":\"native_report_issue\",\"passed\":false,\"checks\":%u,\"failures\":%u}\n", checks, failures);
        return 1;
    }
    std::printf("{\"event\":\"native_report_issue\",\"passed\":true,\"checks\":%u,\"windows_created\":false}\n", checks);
    return 0;
}

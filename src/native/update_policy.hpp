#pragma once

#include <array>
#include <charconv>
#include <optional>
#include <string>
#include <string_view>

namespace okuread::native_ui::updates
{
using Version = std::array<unsigned, 3>;

// Only accept canonical three-part MSI versions. Never pass catalog text
// through to the command line. The upgrade uses the parsed numbers.
inline std::optional<Version> parse(std::string_view input)
{
    Version result{};
    for (std::size_t i = 0; i < result.size(); ++i)
    {
        const bool last = i == result.size() - 1;
        auto &part = result[i];
        const auto dot = input.find('.');
        const auto token = input.substr(0, dot);
        if (token.empty() || (token.size() > 1 && token.front() == '0'))
            return {};
        const auto end = token.data() + token.size();
        const auto [next, error] = std::from_chars(token.data(), end, part);
        if (error != std::errc{} || next != end || part > (last ? 65535U : 255U))
            return {};
        if (last)
            return dot == input.npos ? std::optional{result} : std::nullopt;
        if (dot == input.npos)
            return {};
        input.remove_prefix(dot + 1);
    }
    return {};
}

inline std::wstring display(Version version)
{
    return std::to_wstring(version[0]) + L"." + std::to_wstring(version[1]) + L"." + std::to_wstring(version[2]);
}

#if defined(_M_ARM64)
inline constexpr std::string_view architecture = "arm64";
#else
inline constexpr std::string_view architecture = "x64";
#endif

inline std::wstring package()
{
    return L" --id OkuFlow.OkuRead --exact --source winget --disable-interactivity --scope user --architecture " +
           std::wstring(architecture.begin(), architecture.end());
}

inline std::wstring upgrade(Version version)
{
    return L"upgrade" + package() + L" --silent --version " + display(version);
}

// WinGet can exit successfully with no applicable installer. Match the
// package's canonical MSI URL, independent of localized headings. Only the
// three parsed numbers leave this function. WinGet owns the download.
inline std::optional<Version> offer(std::string_view output, Version current, std::string_view arch = architecture)
{
    constexpr std::string_view prefix = "https://github.com/Cem-Kaya/oku_read_public/releases/download/v";
    const auto start = output.find(prefix);
    if (start == output.npos)
        return {};
    output.remove_prefix(start + prefix.size());
    if (output.find(prefix) != output.npos)
        return {};
    const auto slash = output.find('/');
    if (slash == output.npos)
        return {};
    const auto tag = output.substr(0, slash);
    const auto version = parse(tag);
    if (!version || *version <= current)
        return {};
    const auto filename = output.substr(slash + 1);
    if (filename.substr(0, filename.find_first_of(" \t\r\n")) != "OkuRead-" + std::string(tag) + "-" + std::string(arch) + ".msi")
        return {};
    return version;
}
} // namespace okuread::native_ui::updates

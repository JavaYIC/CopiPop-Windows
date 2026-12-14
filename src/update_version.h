#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

// The network client and the replacement helper must accept the same
// canonical release tags. File resources use a fourth, always zero, part.
namespace clipnest::updates {

inline constexpr uint64_t maxUpdateBytes = 16 * 1024 * 1024;
using Version = std::array<unsigned, 3>;

inline std::optional<Version> parseVersion(std::wstring_view text)
{
    Version result{};
    for (size_t i = 0; i < result.size(); ++i) {
        const auto dot = text.find(L'.');
        const auto part = text.substr(0, dot);
        if (part.empty() || part.size() > 5 || (part.size() > 1 && part.front() == L'0'))
            return {};
        for (const wchar_t ch : part) {
            if (ch < L'0' || ch > L'9')
                return {};
            result[i] = result[i] * 10 + static_cast<unsigned>(ch - L'0');
        }
        if (result[i] > 65535)
            return {};
        if (dot == std::wstring_view::npos)
            return i > 0 ? std::optional<Version>{result} : std::nullopt;
        text.remove_prefix(dot + 1);
    }
    return {};
}

} // namespace clipnest::updates

#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace clipnest {

enum class Kind : uint8_t { Text, Link, Image, Files, RichText, Email, Color };
enum class Format : uint8_t { Unicode, Html, Rtf, Dib, DibV5, Png, Files };

struct Part {
    Format format;
    std::vector<uint8_t> bytes;
};

using Payload = std::vector<Part>;

struct Clip {
    uint64_t id = 0;
    Kind kind = Kind::Text;
    int64_t copied = 0;
    std::wstring title;
    std::wstring text;
    std::wstring source;
    std::wstring group;
    std::wstring tags;
    std::wstring keyword;
    bool pinned = false;
};

}  // namespace clipnest

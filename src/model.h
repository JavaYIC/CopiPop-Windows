#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace clipnest {

inline constexpr wchar_t manualSource[] = L"手动创建";

// Persisted in SQLite and library backups. Append new values only.
enum class Kind : uint8_t { Text, Link, Image, Files, RichText, Email, Color, Markdown };
enum class Format : uint8_t { Unicode, Html, Rtf, Dib, DibV5, Png, Files, NoCloud, NoHistory };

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
    bool abbreviated = false; // List holds only the prefix, never write it back as the body.
    uint64_t revision = 0; // Local display cache generation. Never serialized.
};

}  // namespace clipnest

#pragma once

#include "model.h"
#include <windows.h>
#include <string_view>

namespace clipnest::sea {

struct Badge {
    COLORREF background, foreground;
    const wchar_t* glyph;
    bool icon; // Segoe MDL2 Assets; otherwise use the regular text face.
};

inline Badge noteBadge(const Clip& clip) {
    // Classify the title and first heading only. Mentions in a table often
    // refer to other apps, not the subject of this note.
    auto label = clip.title.substr(0, 96);
    if (!clip.text.empty() && clip.text.front() == L'#') {
        label += L' ';
        const auto head = std::wstring_view(clip.text).substr(0, 96);
        label += head.substr(0, head.find_first_of(L"\r\n"));
    }
    CharLowerBuffW(label.data(), static_cast<DWORD>(label.size()));
    const auto has = [&](std::wstring_view s) { return label.find(s) != label.npos; };
    constexpr auto blue = RGB(228,238,255), ink = RGB(45,97,221);
    constexpr auto mint = RGB(221,244,238), teal = RGB(5,136,112);
    constexpr auto lilac = RGB(240,234,255), purple = RGB(116,72,221);
    if (has(L"轨迹球") || has(L"鼠标")) return {blue, ink, L"\uE962", true};
    if (has(L"输入法") || has(L"字根") || has(L"翻译"))
        return {RGB(255,240,218), RGB(186,100,12), L"\uE8C1", true};
    if (has(L"windows")) return {blue, ink, L"\uE737", true};
    if (has(L"tourbox") || has(L"手柄")) return {lilac, purple, L"\uE7FC", true};
    if (has(L"premiere")) return {lilac, purple, L"Pr", false};
    if (has(L"after effects")) return {RGB(232,234,255), RGB(74,84,218), L"Ae", false};
    if (has(L"切层")) return {mint, teal, L"\uE8CB", true};
    if (has(L"快捷键") || has(L"键盘") || has(L"vial")) return {mint, teal, L"\uE765", true};
    return {blue, ink, L"\uE8A5", true};
}

inline std::wstring subtitle(const Clip& clip) {
    // Work only on a short prefix of the in-memory preview on list rebuild.
    using View = std::wstring_view;
    const bool md = clip.kind == Kind::Markdown;
    const auto trim = [](View s) -> View {
        constexpr auto edges = L" \t\r\n\uFEFF";
        const auto first = s.find_first_not_of(edges);
        return first == View::npos ? View{} : s.substr(first, s.find_last_not_of(edges) - first + 1);
    };
    const auto lineOf = [&](View s) { return trim(s.substr(0, s.find_first_of(L"\r\n"))); };
    auto remaining = trim(View(clip.text).substr(0, 1024));
    if (md && lineOf(remaining) == L"---") {
        // A lone horizontal rule should not hide the rest of the note.
        auto meta = trim(remaining.substr(3));
        while (!meta.empty()) {
            const auto line = lineOf(meta);
            meta = trim(meta.substr(line.size()));
            if (line == L"---" || line == L"...") { remaining = meta; break; }
        }
    }
    while (!remaining.empty()) {
        auto line = lineOf(remaining);
        remaining = trim(remaining.substr(line.size()));
        if (md) {
            if (line.substr(0, 3) == L"```" || line.substr(0, 3) == L"~~~" ||
                line.find_first_not_of(L" |:-\t*_") == View::npos) continue;
            const auto next = lineOf(remaining);
            if (line.find(L'|') != View::npos && next.find(L'-') != View::npos &&
                next.find_first_not_of(L" |:-\t") == View::npos) continue; // table header
            const auto start = line.find_first_not_of(L"#> \t");
            if (start == View::npos) continue;
            line.remove_prefix(start);
            if (line.substr(0, 2) == L"- " || line.substr(0, 2) == L"+ ") line.remove_prefix(2);
        }
        if (line == clip.title) continue;
        std::wstring text;
        bool separator = false;
        for (const auto ch : line) {
            if (md && (ch == L'`' || ch == L'*')) continue;
            if (md && ch == L'|') { separator = true; continue; }
            if ((ch == L' ' || ch == L'\t') && (separator || text.empty() || text.back() == L' ')) continue;
            if (separator && !text.empty()) {
                if (text.back() == L' ') text.pop_back();
                text += L" · ";
            }
            separator = false;
            text += ch == L'\t' ? L' ' : ch;
            if (text.size() >= 96 && !IS_HIGH_SURROGATE(ch)) break;
        }
        if (!text.empty() && text.back() == L' ') text.pop_back();
        if (!text.empty() && text != clip.title) return text;
    }
    if (!clip.keyword.empty()) return L"缩写 · " + clip.keyword;
    if (!clip.tags.empty()) return clip.tags;
    return clip.text.empty() ? L"空白笔记" : std::to_wstring(clip.text.size()) + L" 个字符";
}

} // namespace clipnest::sea

#pragma once

#include "model.h"
#include "dusk_icons.h"
#include <windows.h>
#include <string_view>

namespace clipnest::sea {

enum class BadgeMark : unsigned char { Glyph, CopiPop, Edge, Windows, Vector };

struct Badge {
    COLORREF background, foreground;
    const wchar_t* glyph;
    bool icon; // Segoe MDL2 Assets; otherwise use the regular text face.
    BadgeMark mark = BadgeMark::Glyph;
    ui::Icon symbol = ui::Icon::Markdown;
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
    // A Latin app name can touch Chinese text, but "knowledge" isn't Edge.
    const auto app = [&](std::wstring_view name) {
        const auto letter = [](wchar_t c) { return c >= L'a' && c <= L'z'; };
        for (auto pos = label.find(name); pos != label.npos; pos = label.find(name, pos + 1)) {
            const auto end = pos + name.size();
            if ((!pos || !letter(label[pos - 1])) && (end == label.size() || !letter(label[end])))
                return true;
        }
        return false;
    };
    using brand::hex;
    constexpr auto blue = brand::blueKey, mint = brand::mintKey, lilac = brand::violetKey;
    if (app(L"copipop")) return {brand::fieldSurface, brand::iconInk, L"P", false, BadgeMark::CopiPop};
    if (app(L"edge")) return {blue, hex(0x6EBFFF), L"\uE774", true, BadgeMark::Edge};
    if (has(L"轨迹球") || has(L"鼠标")) return {hex(0x493841), brand::gold, L"\uE962", true};
    if (has(L"墨奇码") || has(L"输入法") || has(L"字根") || has(L"翻译"))
        return {lilac, brand::violetKeyInk, L"\uE8C1", true};
    if (app(L"windows")) return {blue, hex(0x8AC9FF), L"\uE737", true, BadgeMark::Windows};
    if (has(L"tourbox") || has(L"手柄")) return {lilac, brand::iconDetail, L"\uE7FC", true};
    if (has(L"premiere")) return {lilac, brand::violetKeyInk, L"Pr", false};
    if (has(L"after effects")) return {brand::bayGroup, brand::iconDetail, L"Ae", false};
    if (has(L"photoshop")) return {blue, brand::blueKeyInk, L"Ps", false};
    if (app(L"vscode") || app(L"vs code")) return {blue, brand::blueKeyInk, L"<>", false};
    if (app(L"vial") || has(L"切层")) return {mint, brand::mintKeyInk, L"\uE8CB", true};
    if (has(L"快捷键") || has(L"键盘"))
        return {mint, brand::mintKeyInk, L"", true, BadgeMark::Vector, ui::Icon::Keyboard};
    return {brand::bayGroup, brand::iconInk, L"", true, BadgeMark::Vector, ui::Icon::Markdown};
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
    if (clip.abbreviated) return L"打开查看完整内容";
    return clip.text.empty() ? L"空白笔记" : std::to_wstring(clip.text.size()) + L" 个字符";
}

} // namespace clipnest::sea

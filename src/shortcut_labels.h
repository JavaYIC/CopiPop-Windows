#pragma once

#include <string_view>

namespace clipnest::keys {

inline constexpr std::wstring_view spaces = L" \t\r\n\u00a0\u3000";

// Match complete column labels, not incidental mentions in descriptions.
inline bool isKeyHeader(std::wstring_view text) {
    wchar_t label[40];
    size_t length = 0;
    for (auto ch : text) {
        if (spaces.find(ch) != spaces.npos) continue;
        if (length == sizeof(label) / sizeof(*label)) return false;
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        if (ch == L'／') ch = L'/';
        label[length++] = ch;
    }
    const std::wstring_view name(label, length);
    return name == L"快捷键" || name == L"快捷键或操作" || name == L"快捷键/操作" ||
           name == L"搜索简写" || name == L"搜索快捷键" ||
           name == L"按键" || name == L"按键/模式" || name == L"模式/按键" ||
           name == L"模式或按键" || name == L"按键或模式" || name == L"键位" ||
           name == L"热键" || name == L"组合键" || name == L"笔画键" ||
           name == L"windows快捷键" || name == L"mac快捷键" || name == L"macos快捷键" ||
           name == L"key" || name == L"keys" || name == L"shortcut" || name == L"shortcuts" ||
           name == L"keyboardshortcut" || name == L"keyboardshortcuts" ||
           name == L"hotkey" || name == L"hotkeys" || name == L"keybinding" || name == L"keybindings";
}

// The returned spans concatenate to the exact input. A slash inside Ctrl+/,
// a slash command or a standalone division key is part of the key label.
template<class Emit>
void splitLabels(std::wstring_view text, Emit emit) {
    using View = std::wstring_view;
    if (text.empty()) return;
    const auto first = text.find_first_not_of(spaces);
    const auto last = text.find_last_not_of(spaces);
    constexpr View slashes = L"/／";
    // md4c sends the separator between two inline code spans on its own.
    if (first == View::npos || (first == last && first > 0 && last + 1 < text.size() &&
        slashes.find(text[first]) != View::npos)) {
        emit(text, false);
        return;
    }
    if (first) emit(text.substr(0, first), false);
    auto from = first;
    for (auto pos = first + 1; pos < last; ++pos) {
        if (slashes.find(text[pos]) == View::npos || spaces.find(text[pos - 1]) == View::npos ||
            spaces.find(text[pos + 1]) == View::npos) continue;
        const auto end = text.find_last_not_of(spaces, pos - 1);
        const auto next = text.find_first_not_of(spaces, pos + 1);
        // In "Ctrl + / / Ctrl + K" the first slash is the key.
        if (text[end] == L'+' && slashes.find(text[next]) != View::npos) continue;
        emit(text.substr(from, end + 1 - from), true);
        emit(text.substr(end + 1, next - end - 1), false);
        from = pos = next;
    }
    emit(text.substr(from, last + 1 - from), true);
    if (last + 1 < text.size()) emit(text.substr(last + 1), false);
}

} // namespace clipnest::keys

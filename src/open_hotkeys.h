#pragma once

#include <windows.h>
#include <array>
#include <string>

namespace clipnest {

struct OpenHotkey {
    UINT modifiers, key;

    constexpr UINT value() const { return (modifiers << 8) | key; }
    // One registration per chord, independent of which page currently owns it.
    constexpr int id() const { return 0x1000 + static_cast<int>(value()); }
};

using OpenHotkeys = std::array<OpenHotkey, 2>; // History, favorites.
inline constexpr OpenHotkeys defaultOpenKeys{{
    {MOD_CONTROL | MOD_ALT, 'V'}, {MOD_CONTROL | MOD_ALT, 'F'}
}};
inline constexpr UINT modifierChoices[] = {
    MOD_CONTROL | MOD_ALT, MOD_CONTROL | MOD_SHIFT, MOD_ALT | MOD_SHIFT,
    MOD_CONTROL | MOD_ALT | MOD_SHIFT, MOD_CONTROL, MOD_ALT, MOD_SHIFT, MOD_WIN,
    MOD_WIN | MOD_CONTROL, MOD_WIN | MOD_ALT, MOD_WIN | MOD_SHIFT,
    MOD_WIN | MOD_CONTROL | MOD_SHIFT, MOD_WIN | MOD_ALT | MOD_SHIFT,
    MOD_WIN | MOD_CONTROL | MOD_ALT, MOD_WIN | MOD_CONTROL | MOD_ALT | MOD_SHIFT, 0
};

inline std::wstring modifierName(UINT mods) {
    std::wstring name;
    if (mods & MOD_WIN) name += L"Win+";
    if (mods & MOD_CONTROL) name += L"Ctrl+";
    if (mods & MOD_ALT) name += L"Alt+";
    if (mods & MOD_SHIFT) name += L"Shift+";
    if (!name.empty()) name.pop_back();
    return name;
}

inline std::wstring mainKeyName(UINT key) {
    if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9'))
        return std::wstring(1, static_cast<wchar_t>(key));
    if (key >= VK_F1 && key <= VK_F24 && key != VK_F12)
        return L"F" + std::to_wstring(key - VK_F1 + 1);
    if (key >= VK_NUMPAD0 && key <= VK_NUMPAD9)
        return L"Num " + std::to_wstring(key - VK_NUMPAD0);
    switch (key) {
    case VK_SPACE: return L"Space";
    case VK_INSERT: return L"Insert";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    case VK_OEM_3: return L"~";
    case VK_OEM_1: case VK_OEM_2: case VK_OEM_4: case VK_OEM_5:
    case VK_OEM_6: case VK_OEM_7: case VK_OEM_COMMA: case VK_OEM_PERIOD:
    case VK_OEM_MINUS: case VK_OEM_PLUS: {
        const auto c = MapVirtualKeyW(key, MAPVK_VK_TO_CHAR) & 0xffff;
        if (c >= 32) return std::wstring(1, static_cast<wchar_t>(c));
        return {};
    }
    default: return {};
    }
}

inline std::wstring hotkeyName(OpenHotkey hotkey) {
    auto name = modifierName(hotkey.modifiers);
    if (!name.empty()) name += L"+";
    return name + mainKeyName(hotkey.key);
}

inline const wchar_t* hotkeyError(const OpenHotkeys& keys) {
    if (keys[0].value() == keys[1].value()) return L"历史和收藏需要使用不同的快捷键。";
    for (auto [mods, key] : keys) {
        if (mods > 15 || mainKeyName(key).empty()) return L"请选择有效的快捷键。";
        if (!(mods & (MOD_CONTROL | MOD_ALT | MOD_WIN)) && !(key >= VK_F1 && key <= VK_F24))
            return L"单键或只加 Shift 时，请选择 F 功能键，避免影响输入。";
        if (mods == MOD_CONTROL && (key == 'C' || key == 'V' || key == 'X'))
            return L"请保留系统的复制、粘贴和剪切快捷键。";
        if (mods == MOD_ALT && key == VK_F4) return L"Alt+F4 用于关闭窗口，请换一个组合。";
        if (mods == (MOD_CONTROL | MOD_ALT) && key == 'B')
            return L"Ctrl+Alt+B 已用于顺序粘贴，请换一个组合。";
        if (mods == (MOD_CONTROL | MOD_ALT | MOD_SHIFT) &&
            ((key >= '1' && key <= '9') || (key >= VK_F1 && key <= VK_F9)))
            return L"此组合已用于快捷槽位，请换一个组合。";
    }
    return nullptr;
}

} // namespace clipnest

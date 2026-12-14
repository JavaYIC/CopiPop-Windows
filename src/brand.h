#pragma once

#include <windows.h>

namespace clipnest::brand {

// Roles follow the Radix Slate/Indigo light scales. Adjusted interaction and
// secondary text tones keep small Chinese labels readable on selected rows.
inline constexpr COLORREF panel = RGB(255, 255, 255);
inline constexpr COLORREF background = RGB(244, 247, 251);
inline constexpr COLORREF tabTrack = RGB(228, 236, 249);
inline constexpr COLORREF hoverSurface = RGB(237, 239, 243);
inline constexpr COLORREF line = RGB(220, 223, 229);
inline constexpr COLORREF outline = RGB(192, 198, 209);
inline constexpr COLORREF ink = RGB(29, 41, 60);
inline constexpr COLORREF muted = RGB(85, 100, 124);
inline constexpr COLORREF accent = RGB(49, 91, 213);
inline constexpr COLORREF accentHover = RGB(39, 78, 191);
inline constexpr COLORREF selected = RGB(227, 236, 254);
inline constexpr COLORREF selectedInk = RGB(31, 70, 161);
inline constexpr COLORREF selectedMuted = RGB(63, 87, 139);
inline constexpr COLORREF gold = RGB(181, 112, 9);
inline constexpr COLORREF apricot = RGB(255, 178, 105);
inline constexpr COLORREF apricotPressed = RGB(243, 151, 68);
inline constexpr COLORREF danger = RGB(181, 46, 53);

inline constexpr wchar_t textFace[] = L"Microsoft YaHei UI";
inline constexpr wchar_t iconFace[] = L"Segoe MDL2 Assets";
inline constexpr int labelSize = 13;
inline constexpr int textSize = 14;
inline constexpr int readingSize = 16;
inline constexpr int headingSize = 21;
inline constexpr int buttonDiameter = 16;
inline constexpr int fieldDiameter = 16;
inline constexpr int paneDiameter = 24;

} // namespace clipnest::brand

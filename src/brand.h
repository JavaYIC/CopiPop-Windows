#pragma once

#include <windows.h>

namespace clipnest::brand {

// 晴湾: subtle cool surfaces keep the three native panes visually distinct.
inline constexpr COLORREF bayRail = RGB(237, 244, 253);
inline constexpr COLORREF bayWorkspace = RGB(243, 246, 251);
inline constexpr COLORREF bayEdge = RGB(223, 230, 240);
inline constexpr COLORREF bayRule = RGB(216, 227, 242);
inline constexpr COLORREF bayGroup = RGB(217, 232, 255);
inline constexpr COLORREF bayNavigation = RGB(41, 95, 198);
inline constexpr COLORREF panel = RGB(255, 255, 255);
inline constexpr COLORREF background = RGB(244, 247, 251);
inline constexpr COLORREF tabTrack = RGB(228, 236, 249);
inline constexpr COLORREF hoverSurface = RGB(237, 239, 243);
inline constexpr COLORREF line = RGB(220, 223, 229);
inline constexpr COLORREF outline = RGB(192, 198, 209);
inline constexpr COLORREF ink = RGB(27, 40, 62);
inline constexpr COLORREF muted = RGB(88, 106, 129);
inline constexpr COLORREF accent = RGB(32, 95, 197);
inline constexpr COLORREF accentHover = RGB(39, 78, 191);
inline constexpr COLORREF selected = RGB(229, 239, 255);
inline constexpr COLORREF selectedInk = RGB(24, 79, 158);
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

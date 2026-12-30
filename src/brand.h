#pragma once

#include <windows.h>

namespace clipnest::brand {

// 暮光紫 · 05. The preview, settings and navigation share the same roles.
// Keep the foreground for a solid action separate from a selected row.
constexpr COLORREF hex(DWORD rgb) { return RGB(rgb >> 16, rgb >> 8, rgb); }
inline constexpr COLORREF bayRail = hex(0x1C1D2B);
inline constexpr COLORREF bayWorkspace = hex(0x191A26);
inline constexpr COLORREF bayEdge = hex(0x414154);
inline constexpr COLORREF bayRule = bayEdge;
inline constexpr COLORREF bayGroup = hex(0x38314F);
inline constexpr COLORREF bayNavigation = hex(0x433863);
inline constexpr COLORREF panel = hex(0x222331);
inline constexpr COLORREF captionBar = hex(0x292A39);
inline constexpr COLORREF background = hex(0x343447);
inline constexpr COLORREF fieldSurface = hex(0x2C2D40);
inline constexpr COLORREF tabTrack = hex(0x544871);
inline constexpr COLORREF hoverSurface = hex(0x43435C);
inline constexpr COLORREF line = hex(0x424259);
inline constexpr COLORREF outline = hex(0x74738F);
inline constexpr COLORREF ink = hex(0xF3F1FE);
inline constexpr COLORREF muted = hex(0xB8B7D0);
inline constexpr COLORREF iconInk = hex(0xD9D4FC);
inline constexpr COLORREF iconDetail = hex(0xD1B3FF);
inline constexpr COLORREF accent = hex(0xC1ACFF);
inline constexpr COLORREF accentHover = hex(0xD4C5FF);
inline constexpr COLORREF accentPressed = hex(0xAE94F3);
inline constexpr COLORREF onAccent = hex(0x241C3D);
inline constexpr COLORREF selected = bayNavigation;
inline constexpr COLORREF selectedInk = hex(0xE8DEFF);
inline constexpr COLORREF selectedMuted = hex(0xD5C9F3);
inline constexpr COLORREF gold = hex(0xFBD6A2);
inline constexpr COLORREF apricot = gold;
inline constexpr COLORREF apricotPressed = hex(0xEFBF8E);
inline constexpr COLORREF danger = hex(0xFFABBE);
inline constexpr COLORREF searchHit = hex(0x73512E);

// Shared with the RichEdit color table and shortcut capsule compositor.
inline constexpr COLORREF stripe = hex(0x282939);
inline constexpr COLORREF mintKey = hex(0x254543), mintKeyInk = hex(0xADF3DD);
inline constexpr COLORREF blueKey = hex(0x304460), blueKeyInk = hex(0xC4E2FF);
inline constexpr COLORREF violetKey = hex(0x483C67), violetKeyInk = hex(0xE3D5FF);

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

#pragma once

#include <windows.h>

namespace clipnest::brand {

// 蜂蜜布丁 · 05. The selector and native controls share these color roles.
constexpr COLORREF hex(DWORD rgb) { return RGB(rgb >> 16, rgb >> 8, rgb); }
inline constexpr COLORREF bayRail = hex(0xFFF1C6);
inline constexpr COLORREF bayWorkspace = hex(0xFFF8E4);
inline constexpr COLORREF bayEdge = hex(0xF0DCAD);
inline constexpr COLORREF bayRule = bayEdge;
inline constexpr COLORREF bayGroup = hex(0xFFE6AC);
inline constexpr COLORREF bayNavigation = hex(0xFFDB89);
inline constexpr COLORREF panel = hex(0xFFFDF5);
inline constexpr COLORREF captionBar = hex(0xFFEDBA);
inline constexpr COLORREF background = hex(0xFFF0D0);
inline constexpr COLORREF fieldSurface = hex(0xFFF9E7);
inline constexpr COLORREF tabTrack = hex(0xFFDA83);
inline constexpr COLORREF hoverSurface = hex(0xFFE8B0);
inline constexpr COLORREF line = hex(0xF3D9A6);
inline constexpr COLORREF outline = hex(0xAD814F);
inline constexpr COLORREF ink = hex(0x553522);
inline constexpr COLORREF muted = hex(0x795732);
inline constexpr COLORREF iconInk = hex(0x93511D);
inline constexpr COLORREF iconDetail = hex(0x188572);
// Use accent on solid fills only. Labels, links and focus rings need darker ink.
inline constexpr COLORREF accentInk = hex(0x904015);
inline constexpr COLORREF accent = hex(0xFFB75C);
inline constexpr COLORREF accentHover = hex(0xFFAA48);
inline constexpr COLORREF accentPressed = hex(0xFF9F3B);
inline constexpr COLORREF onAccent = hex(0x57290B);
inline constexpr COLORREF selected = bayNavigation;
inline constexpr COLORREF selectedInk = hex(0x76400D);
inline constexpr COLORREF selectedMuted = hex(0x7A4719);
inline constexpr COLORREF gold = hex(0x08715E);
inline constexpr COLORREF apricot = hex(0xFFAFA5);
inline constexpr COLORREF apricotPressed = hex(0xFF9287);
inline constexpr COLORREF danger = hex(0xB12744);
inline constexpr COLORREF searchHit = hex(0xFFDF99);

// Shared with the RichEdit color table and shortcut capsule compositor.
inline constexpr COLORREF stripe = hex(0xFFF7DE);
inline constexpr COLORREF mintKey = hex(0xFFE0CE), mintKeyInk = hex(0x8F4426);
inline constexpr COLORREF blueKey = hex(0xD3F2E8), blueKeyInk = hex(0x1E6155);
inline constexpr COLORREF violetKey = hex(0xF9E6BF), violetKeyInk = hex(0x7B4B19);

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

#pragma once

#include "brand.h"
#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace clipnest::keys {

// RichEdit owns the glyphs, selection, hit testing, wrapping and scroll offsets.
// Only round the dedicated RTF highlight on the visible surface. No extra spaces
// or inline objects are needed in the text the user can select or copy.
// DIB RGB values for colors 5, 7, 9, 12, and 14 in the RTF palette.
constexpr DWORD dibColor(COLORREF color) {
    return (GetRValue(color) << 16) | (GetGValue(color) << 8) | GetBValue(color);
}
constexpr DWORD stripe = dibColor(brand::stripe);
constexpr DWORD paper = dibColor(brand::panel);
constexpr DWORD mint = dibColor(brand::mintKey);
constexpr DWORD blue = dibColor(brand::blueKey);
constexpr DWORD lavender = dibColor(brand::violetKey);
constexpr DWORD rgbMask = 0xffffff;

inline bool isPaper(DWORD pixel) {
    const auto color = pixel & rgbMask;
    return color == paper || color == stripe;
}

inline DWORD blend(DWORD bg, DWORD fg, double opacity) {
    const auto channel = [&](unsigned shift) {
        const int from = (bg >> shift) & 255, to = (fg >> shift) & 255;
        return DWORD(from + (to - from) * opacity + .5) << shift;
    };
    return channel(16) | channel(8) | channel(0);
}

inline void roundHighlights(DWORD* pixels, int width, int height, int dpi) {
    const auto scale = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
    const int pad = scale(10), capHeight = scale(23), bleed = scale(2);
    // The highlighted run is opaque, even under antialiased glyphs. Match its
    // outside edges, not the shape of the text (which can be any Unicode).
    struct Highlight { RECT area; DWORD fill, background; };
    std::vector<Highlight> runs;
    for (int y = 0; y < height; ++y) {
        const DWORD* row = pixels + y * width;
        for (int x = 0; x < width;) {
            while (x < width && isPaper(row[x])) ++x;
            const int left = x;
            DWORD fill = 0;
            while (x < width && !isPaper(row[x])) {
                const DWORD c = row[x] & rgbMask;
                if (c == mint || c == blue || c == lavender) fill = c;
                ++x;
            }
            if (!fill) continue;
            // ClearType may extend one pixel beyond a glyph's advance, e.g.
            // at the upper-right tip of V. That does not start a new label.
            const auto sameEdges = [&](const DWORD* line) {
                return !isPaper(line[left]) && !isPaper(line[x-1]) &&
                    (left <= bleed || isPaper(line[left-1-bleed])) &&
                    (x + bleed >= width || isPaper(line[x+bleed]));
            };
            if (y && sameEdges(row - width)) continue;
            int bottom = y + 1;
            while (bottom < height && sameEdges(pixels + bottom * width)) ++bottom;
            const auto bg = left ? row[left-1] & rgbMask : x < width ? row[x] & rgbMask : paper;
            if (bottom - y > 1) runs.push_back({{left, y, x, bottom}, fill, bg});
        }
    }
    for (const auto& [run, fill, bg] : runs) {
        // Font fallback (arrows, minus, CJK) changes the native line metrics.
        // Centre the capsule on the ink rather than the original highlight.
        int first = run.bottom, last = run.top;
        for (int y = run.top; y < run.bottom; ++y) {
            const auto* row = pixels + y * width;
            for (int x = run.left; x < run.right; ++x) {
                if ((row[x] & rgbMask) != fill) {
                    first = (std::min)(first, y);
                    last = y + 1;
                    break;
                }
            }
        }
        if (first >= last) continue;
        int h = (std::max)(capHeight, last - first + scale(5));
        const int radius = h / 2;
        int top = (first + last - h) / 2;
        if (run.top == 0 && first < scale(4)) top = run.bottom - h;
        if (run.bottom == height && last > height - scale(4)) top = run.top;
        const int bottom = top + h;
        const int left = run.left - pad, right = run.right + pad;
        for (int y = (std::min)(top, int(run.top)); y < (std::max)(bottom, int(run.bottom)); ++y) {
            if (y < 0 || y >= height) continue;
            DWORD* row = pixels + y * width;
            const int dy = (std::max)(0, radius - (std::min)(y-top, bottom-y-1));
            for (int x = (std::max)(0, left); x < (std::min)(right, width); ++x) {
                const DWORD c = row[x] & rgbMask;
                if (c != fill && c != bg) continue;
                if (y < top || y >= bottom) {
                    if (x >= run.left && x < run.right && y >= run.top && y < run.bottom)
                        row[x] = bg;
                    continue;
                }
                const int dx = (std::max)(0, radius - (std::min)(x-left, right-x-1));
                if (dx && dy) {
                    const double distance = std::hypot(dx - .5, dy - .5);
                    const double alpha = std::clamp(radius + .5 - distance, 0., 1.);
                    row[x] = blend(bg, fill, alpha);
                } else row[x] = fill;
            }
        }
    }
}

inline LRESULT CALLBACK paintKeycaps(HWND view, UINT message, WPARAM wParam, LPARAM lParam,
                                     UINT_PTR id, DWORD_PTR enabled) {
    if (message == WM_NCDESTROY) RemoveWindowSubclass(view, paintKeycaps, id);
    if (!enabled || (message != WM_PAINT && message != WM_PRINTCLIENT))
        return DefSubclassProc(view, message, wParam, lParam);

    RECT box{};
    GetClientRect(view, &box);
    const int w = box.right, h = box.bottom;
    if (w < 1 || h < 1 || w > (8 * 1024 * 1024) / h ||
        (message == WM_PAINT && !GetUpdateRect(view, nullptr, FALSE)))
        return DefSubclassProc(view, message, wParam, lParam);

    BITMAPINFO info{};
    auto& head = info.bmiHeader;
    head.biSize = sizeof(head);
    head.biWidth = w;
    head.biHeight = -h;
    head.biPlanes = 1;
    head.biBitCount = 32;
    void* bits = nullptr;
    auto dc = CreateCompatibleDC(nullptr);
    auto image = dc ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!image) {
        if (dc) DeleteDC(dc);
        return DefSubclassProc(view, message, wParam, lParam);
    }
    const auto old = SelectObject(dc, image);
    PAINTSTRUCT ps{};
    HDC dest = message == WM_PAINT ? BeginPaint(view, &ps) : reinterpret_cast<HDC>(wParam);
    DefSubclassProc(view, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_ERASEBKGND);
    GdiFlush();
    roundHighlights(static_cast<DWORD*>(bits), w, h, static_cast<int>(GetDpiForWindow(view)));
    BitBlt(dest, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    if (message == WM_PAINT) EndPaint(view, &ps);
    SelectObject(dc, old);
    DeleteObject(image);
    DeleteDC(dc);
    return 0;
}

} // namespace clipnest::keys

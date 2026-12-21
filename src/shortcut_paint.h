#pragma once

#include <windows.h>
#include <commctrl.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace clipnest::keys {

// RichEdit owns the glyphs, selection, hit testing, wrapping and scroll offsets.
// Only round the dedicated RTF highlight on the visible surface. No extra spaces
// or inline objects are needed in the text the user can select or copy.
constexpr DWORD keyFill = 0xf4f2f9;  // DIB RGB, color 9 in the RTF palette
constexpr DWORD paper = 0xffffff;
constexpr DWORD rgbMask = 0xffffff;

inline void roundHighlights(DWORD* pixels, int width, int height, int dpi) {
    const auto scale = [dpi](int dip) { return MulDiv(dip, dpi, 96); };
    const int pad = scale(9), radius = scale(6), capHeight = scale(24), bleed = scale(2);
    // The highlighted run is opaque, even under antialiased glyphs. Match its
    // outside edges, not the shape of the text (which can be any Unicode).
    std::vector<RECT> runs;
    for (int y = 0; y < height; ++y) {
        const DWORD* row = pixels + y * width;
        for (int x = 0; x < width;) {
            while (x < width && (row[x] & rgbMask) == paper) ++x;
            const int left = x;
            bool key = false;
            while (x < width && (row[x] & rgbMask) != paper) {
                key |= (row[x] & rgbMask) == keyFill;
                ++x;
            }
            if (!key) continue;
            // ClearType may extend one pixel beyond a glyph's advance, e.g.
            // at the upper-right tip of V. That does not start a new label.
            const auto sameEdges = [&](const DWORD* line) {
                return (line[left] & rgbMask) != paper && (line[x-1] & rgbMask) != paper &&
                    (left <= bleed || (line[left-1-bleed] & rgbMask) == paper) &&
                    (x + bleed >= width || (line[x+bleed] & rgbMask) == paper);
            };
            if (y && sameEdges(row - width)) continue;
            int bottom = y + 1;
            while (bottom < height && sameEdges(pixels + bottom * width)) ++bottom;
            if (bottom - y > 1) runs.push_back(RECT{left, y, x, bottom});
        }
    }
    for (const auto& run : runs) {
        // Font fallback (arrows, minus, CJK) changes the native line metrics.
        // Centre the capsule on the ink rather than the original highlight.
        int first = run.bottom, last = run.top;
        for (int y = run.top; y < run.bottom; ++y) {
            const auto* row = pixels + y * width;
            for (int x = run.left; x < run.right; ++x) {
                if ((row[x] & rgbMask) != keyFill) {
                    first = (std::min)(first, y);
                    last = y + 1;
                    break;
                }
            }
        }
        if (first >= last) continue;
        int h = (std::max)(capHeight, last - first + scale(5));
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
                if (c != keyFill && c != paper) continue;
                if (y < top || y >= bottom) {
                    if (x >= run.left && x < run.right && y >= run.top && y < run.bottom)
                        row[x] = paper;
                    continue;
                }
                const int dx = (std::max)(0, radius - (std::min)(x-left, right-x-1));
                if (dx && dy) {
                    const double distance = std::hypot(dx - .5, dy - .5);
                    const double alpha = std::clamp(radius + .5 - distance, 0., 1.);
                    if (alpha == 0.) continue;
                    row[x] = paper - (DWORD(11*alpha+.5) << 16) - (DWORD(13*alpha+.5) << 8) - DWORD(6*alpha+.5);
                } else row[x] = keyFill;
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

#pragma once

#include "controls.h"
#include "sea_rows.h"

namespace clipnest::sea {

// Keep the list paint path independent of installed applications and the shell.
// Two ribbons in a 24-unit square form the small blue/teal browser mark.
inline void paintBrowserMark(HDC dc, int x, int y, int size, COLORREF ink) {
    const auto point = [&](int px, int py) -> POINT {
        return {x + MulDiv(px, size, 24), y + MulDiv(py, size, 24)};
    };
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto ribbon = [&](const POINT* points, DWORD count, COLORREF color) {
        SetDCBrushColor(dc, color);
        if (BeginPath(dc)) {
            PolyBezier(dc, points, count);
            EndPath(dc);
            FillPath(dc);
        }
    };
    const POINT crest[] = {
        point(0,12), point(0,5), point(6,0), point(12,0),
        point(19,0), point(24,6), point(24,12),
        point(24,16), point(21,16), point(17,16),
        point(13,16), point(10,14), point(10,12),
        point(12,12), point(15,12), point(17,12),
        point(17,5), point(5,5), point(0,12)
    };
    const POINT wave[] = {
        point(0,12), point(1,8), point(6,6), point(11,7),
        point(4,12), point(9,20), point(16,19),
        point(19,19), point(21,18), point(23,17),
        point(21,21), point(17,24), point(12,24),
        point(5,24), point(0,19), point(0,12)
    };
    ribbon(crest, ARRAYSIZE(crest), RGB(13,166,150));
    ribbon(wave, ARRAYSIZE(wave), ink);
    SelectObject(dc, brush);
}

inline void paintBadge(HDC dc, const RECT& bounds, const Badge& badge, bool selected,
                       HFONT glyphFont, HFONT textFont, HICON logo) {
    const int width = bounds.right - bounds.left;
    const int height = bounds.bottom - bounds.top;
    const int size = width < height ? width : height;
    if (size <= 0) return;
    const auto surface = selected ? brand::panel : badge.background;
    ui::rounded(dc, bounds, MulDiv(size, 20, 35), surface, surface);
    const auto scale = [size](int px) { return MulDiv(size, px, 35); };
    const int side = scale(badge.mark == BadgeMark::CopiPop ? 31 : 21);
    const int x = bounds.left + (width - side) / 2;
    const int y = bounds.top + (height - side) / 2;
    if (badge.mark == BadgeMark::Vector) {
        ui::drawIcon(dc, badge.symbol, bounds, side, badge.foreground, brand::iconDetail);
        return;
    }
    if (badge.mark == BadgeMark::CopiPop && logo &&
        DrawIconEx(dc, x, y, logo, side, side, 0, nullptr, DI_NORMAL)) return;
    if (badge.mark == BadgeMark::Edge) {
        paintBrowserMark(dc, x, y, side, badge.foreground);
        return;
    }
    if (badge.mark == BadgeMark::Windows) {
        const int pane = scale(9);
        for (int i = 0; i < 4; ++i) {
            const int left = x + ((i & 1) ? side - pane : 0);
            const int top = y + ((i & 2) ? side - pane : 0);
            ui::fill(dc, {left, top, left + pane, top + pane}, badge.foreground);
        }
        return;
    }
    ui::drawText(dc, badge.icon ? glyphFont : textFont, badge.foreground, badge.glyph,
                 bounds, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
}

} // namespace clipnest::sea

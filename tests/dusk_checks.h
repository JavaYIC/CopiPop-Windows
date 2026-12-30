#pragma once

#include "test_support.h"
#include "../src/controls.h"
#include "../src/dusk_icons.h"

namespace qa {

// Only inspect synthetic controls on the private desktop. No screen capture.
class TestSurface {
    HBITMAP bitmap;
    HGDIOBJ old;
public:
    HDC dc;
    TestSurface(int w, int h) : bitmap(CreateBitmap(w, h, 1, 32, nullptr)), dc(CreateCompatibleDC(nullptr)) {
        CHECK(bitmap && dc);
        old = SelectObject(dc, bitmap);
        CHECK(old);
        clipnest::ui::fill(dc, {0,0,w,h}, clipnest::brand::panel);
    }
    ~TestSurface() {
        SelectObject(dc, old);
        DeleteObject(bitmap);
        DeleteDC(dc);
    }
    TestSurface(const TestSurface&) = delete;
    TestSurface& operator=(const TestSurface&) = delete;
    int matching(RECT r, COLORREF color) const {
        int n = 0;
        for (int y = r.top; y < r.bottom; ++y)
            for (int x = r.left; x < r.right; ++x) n += GetPixel(dc, x, y) == color;
        return n;
    }
};

inline void checkDuskIcons() {
    using namespace clipnest;
    for (int size : {13, 17, 20, 25, 30, 40}) {
        TestSurface surface(size+4, size+4);
        const RECT bounds{2,2,size+2,size+2};
        ui::drawIcon(surface.dc, ui::Icon::History, bounds, size, brand::selectedInk, brand::gold);
        const auto first = surface.matching(bounds, brand::panel);
        for (int i = 0; i <= static_cast<int>(ui::Icon::Inbox); ++i) {
            ui::fill(surface.dc, bounds, brand::panel);
            ui::drawIcon(surface.dc, static_cast<ui::Icon>(i), bounds, size);
            const int paper = surface.matching(bounds, brand::panel);
            CHECK(paper > size && paper < size*size - size/2);
            CHECK(surface.matching({0,0,size+4,size+4}, brand::panel) - paper == 8*size + 16);
        }
        // Other tiles must not erase or recolor the already cached selected clock.
        ui::fill(surface.dc, bounds, brand::panel);
        ui::drawIcon(surface.dc, ui::Icon::History, bounds, size, brand::selectedInk, brand::gold);
        CHECK(surface.matching(bounds, brand::panel) == first);
        if (size >= 20) CHECK(surface.matching(bounds, brand::gold) > 0);
    }
    for (int size : {36,48,60,72,96,144}) {
        TestSurface s(size+4,size+4);
        const RECT rect{2,2,size+2,size+2};
        ui::fill(s.dc,rect,brand::selected);
        ui::drawIcon(s.dc,ui::Icon::PocketCat,rect,size,brand::ink,brand::accent);
        CHECK(s.matching(rect,brand::blueKey) > size*size/30);
        CHECK(s.matching(rect,brand::panel) > size*size/8);
        CHECK(s.matching(rect,brand::apricot) > 0);
        CHECK(s.matching({0,0,size+4,size+4},brand::panel) -
              s.matching(rect,brand::panel) == 8*size + 16);
    }
}

inline void checkSettingsColors(HWND form) {
    using namespace clipnest;
    const auto u = [dpi = GetDpiForWindow(form)](int n) { return MulDiv(n, dpi, 96); };
    for (int id : {311, 312, 316}) {
        const auto control = GetDlgItem(form, id);
        CHECK((GetWindowLongW(control, GWL_STYLE) & SS_TYPEMASK) == SS_OWNERDRAW);
        CHECK(GetWindowTextLengthW(control) >= 4);
        DRAWITEMSTRUCT label{};
        label.CtlType = ODT_STATIC;
        label.CtlID = id;
        label.hwndItem = control;
        label.itemAction = ODA_DRAWENTIRE;
        CHECK(GetClientRect(control, &label.rcItem));
        const int w = label.rcItem.right, h = label.rcItem.bottom;
        TestSurface sample(w, h);
        label.hDC = sample.dc;
        SendMessageW(form, WM_DRAWITEM, id, reinterpret_cast<LPARAM>(&label));
        if (id == 311) {
            CHECK(sample.matching({0,0,w,h}, brand::mintKey) > u(60));
            CHECK(GetPixel(sample.dc, w-1, 0) == brand::fieldSurface);
            CHECK(GetPixel(sample.dc, w-1, h-1) == brand::bayEdge);
        } else {
            const RECT icon{0, 0, u(18), h};
            CHECK(sample.matching(icon, brand::panel) < u(18)*h - 18);
            CHECK(sample.matching({u(26), 0, w, h}, brand::panel) < (w-u(26))*h - 30);
        }
    }
    for (int id : {313,315,317,319,321,322,IDCANCEL,IDOK}) {
        const auto control = GetDlgItem(form, id);
        RECT bounds{};
        CHECK(GetClientRect(control, &bounds));
        const int w = bounds.right, h = bounds.bottom;
        TestSurface s(w,h);
        if (id >= 313 && id <= 319) {
            SendMessageW(control, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(s.dc), PRF_CLIENT);
            CHECK(s.matching(bounds, RGB(255,249,231)) > w*h/2);
            // The chevron and the selected shortcut must both be visible.
            const RECT arrow{w-u(15),h/2-u(4),w-u(2),h/2+u(4)};
            CHECK(s.matching(arrow, brand::fieldSurface) < (arrow.right-arrow.left)*(arrow.bottom-arrow.top)-4);
            // At 96 DPI the slanted strokes in V can be entirely antialiased.
            constexpr int fieldGreen = (brand::fieldSurface >> 8) & 0xff;
            int strokes = 0;
            for (int y = u(3); y < h-u(3); ++y)
                for (int x = u(5); x < w-u(19); ++x)
                    strokes += std::abs(GetGValue(GetPixel(s.dc,x,y)) - fieldGreen) > 64;
            CHECK(strokes >= 5);
            continue;
        }
        DRAWITEMSTRUCT item{};
        item.CtlType = ODT_BUTTON;
        item.CtlID = id;
        item.hwndItem = control;
        item.hDC = s.dc;
        item.rcItem = bounds;
        item.itemAction = ODA_DRAWENTIRE;
        SendMessageW(form, WM_DRAWITEM, id, reinterpret_cast<LPARAM>(&item));
        const auto surface = id == IDOK ? RGB(255,183,92) : RGB(255,240,208);
        CHECK(s.matching(bounds, surface) > w*h/2);
        CHECK(GetPixel(s.dc,0,0) == brand::panel);
        CHECK(GetPixel(s.dc, h/10, h/10) == brand::panel);
        const auto font = reinterpret_cast<HFONT>(SendMessageW(form, WM_GETFONT, 0, 0));
        wchar_t text[32]{};
        const int count = GetWindowTextW(control, text, ARRAYSIZE(text));
        SIZE extent{};
        auto old = SelectObject(s.dc, font);
        CHECK(GetTextExtentPoint32W(s.dc, text, count, &extent));
        SelectObject(s.dc, old);
        const int x = (w - extent.cx - u(16) - u(6)) / 2;
        if (x >= u(4)) {
            const RECT icon{x, h/2-u(8), x+u(16), h/2+u(8)};
            const int area = (icon.right-icon.left)*(icon.bottom-icon.top);
            CHECK(s.matching(icon, surface) < area - 8);
        }
        item.itemState = ODS_SELECTED;
        SendMessageW(form, WM_DRAWITEM, id, reinterpret_cast<LPARAM>(&item));
        CHECK(s.matching(bounds, id == IDOK ? brand::accentPressed : brand::tabTrack) > w*h/2);
        item.itemState = ODS_DISABLED;
        SendMessageW(form, WM_DRAWITEM, id, reinterpret_cast<LPARAM>(&item));
        CHECK(s.matching(bounds, brand::fieldSurface) > w*h/2);
    }
}
} // namespace qa

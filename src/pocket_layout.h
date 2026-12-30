#pragma once

#include <windows.h>
#include <algorithm>

namespace clipnest::ui {

// Pixel geometry for Pocket Cat. Only the collapsed rail participates in layout.
// The overlaid rail can animate without changing the list's or document's bounds.
struct PocketLayout {
    bool compact;
    int strip, openWidth, navTop, navHeight, railPad, settingsHeight;
    int split, toolsBottom, footerTop;
    RECT library, paper, paste, copy, emptyAction, content;

    PocketLayout(int w = 1142, int h = 697, int dpi = 96, bool expanded = false) {
        const auto u = [dpi](int px) { return MulDiv(px, dpi, 96); };
        compact = h < u(565) || w < u(900);
        strip = u(compact ? 65 : 76);
        openWidth = std::clamp(MulDiv(w, 220, 1142), u(170), u(220));
        navTop = u(compact ? 61 : 77);
        navHeight = u(55);
        railPad = (strip - u(compact ? 55 : 56)) / 2;
        settingsHeight = u(42);

        const int listWidth = std::clamp(MulDiv(w, compact ? 370 : 363, 1000), u(242), u(584));
        split = expanded ? 0 : strip + listWidth;
        library = {strip, u(12), split, h - u(12)};
        const int left = u(expanded ? 16 : compact ? 10 : 13);
        const int right = u(compact ? 10 : 14);
        paper = {split + left, u(compact ? 30 : 33), w - right, h - u(compact ? 10 : 13)};
        toolsBottom = paper.top + u(compact ? 49 : 57);
        footerTop = paper.bottom - u(compact ? 61 : 72);
        const int inset = u(compact ? 18 : 29);
        content = {paper.left + inset, toolsBottom + u(expanded ? 10 : compact ? 76 : 79),
                   paper.right - inset, footerTop};

        const int height = u(compact ? 38 : 43);
        const int y = footerTop + (paper.bottom - footerTop - height) / 2;
        const int end = paper.right - u(compact ? 17 : 16);
        paste = {end - u(compact ? 85 : 117), y, end, y + height};
        const int second = paste.left - u(compact ? 7 : 9);
        copy = {second - u(compact ? 85 : 94), y, second, y + height};
        emptyAction = {end - u(142), y, end, y + height};
    }

    // Win32 LISTBOX, wheel math, hit testing and persisted scroll positions
    // must all use the same item height, including the gap between cards.
    static constexpr int regularRow = 84;
    int rowDip() const { return compact ? 69 : regularRow; }
};

} // namespace clipnest::ui

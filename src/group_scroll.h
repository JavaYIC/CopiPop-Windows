#pragma once

#include <windows.h>
#include <commctrl.h>
#include <algorithm>

namespace clipnest {

// The tree still owns the scroll position, visible items, accessibility and
// keyboard navigation. TVS_NOSCROLL would also disable wheel and EnsureVisible.
// Clip its non-client scrollbar and reserve that space in the parent instead.
class GroupScroll {
public:
    void layout(HWND tree, int x, int y, int width, int height, int dpi) {
        tree_ = tree;
        dpi_ = dpi;
        const int gutter = (std::max)(u(16), GetSystemMetricsForDpi(SM_CXVSCROLL, GetDpiForWindow(tree)));
        const int available = (std::max)(1, width - gutter);
        if (available != contentWidth_ || height != lane_.bottom - lane_.top) {
            auto region = CreateRectRgn(0, 0, available, height);
            if (!region || !SetWindowRgn(tree_, region, TRUE)) {
                if (region) DeleteObject(region);
                SetWindowRgn(tree_, nullptr, TRUE);
                contentWidth_ = 0;
                lane_ = {};
                return;
            }
            // Windows now owns the region.
            contentWidth_ = available;
        }
        lane_ = {x + available, y, x + width, y + height};
    }

    int contentWidth() const { return contentWidth_; }
    const RECT& lane() const { return lane_; }
    bool dragging() const { return grab_ >= 0; }
    bool hot() const { return hot_; }

    RECT thumb() const {
        SCROLLINFO state{};
        const int limit = range(state);
        if (!limit) return {};
        const int pad = u(4);
        const int track = lane_.bottom - lane_.top - pad * 2;
        if (track < u(12)) return {};
        const int height = std::clamp(MulDiv(track, state.nPage, state.nMax - state.nMin + 1),
                                      (std::min)(track / 2, u(36)), track - 1);
        const int first = lane_.top + pad;
        const int top = dragging() ? std::clamp(pointerY_ - grab_, first, first + track - height)
                                   : first + MulDiv(state.nPos - state.nMin, track - height, limit);
        const int width = u(hot_ || dragging() ? 8 : 7);
        const int left = (lane_.left + lane_.right - width) / 2;
        return {left, top, left + width, top + height};
    }

    // Called on tree prepaint as well as pointer input. This also covers
    // changes made by the keyboard, collapsing a branch or dragging a clip.
    void sync() {
        const auto now = thumb();
        if (EqualRect(&now, &last_)) return;
        last_ = now;
        invalidate();
    }

    bool hit(POINT pt) const {
        if (!PtInRect(&lane_, pt) || !IsWindowVisible(tree_)) return false;
        const auto bar = thumb();
        return !IsRectEmpty(&bar);
    }

    bool press(POINT pt) {
        if (!hit(pt)) return false;
        const auto bar = thumb();
        const bool onThumb = pt.y >= bar.top && pt.y < bar.bottom;
        grab_ = onThumb ? pt.y - bar.top : (bar.bottom - bar.top) / 2;
        pointerY_ = pt.y;
        hot_ = true;
        SetCapture(GetParent(tree_));
        if (GetCapture() != GetParent(tree_)) {
            grab_ = -1;
            hot_ = false;
            return false;
        }
        if (!onThumb) scroll();
        invalidate();
        return true;
    }

    void move(POINT pt) {
        const bool over = hit(pt);
        if (over != hot_) {
            hot_ = over;
            invalidate();
        }
        if (dragging() && pointerY_ != pt.y) {
            pointerY_ = pt.y;
            scroll();
            invalidate();
        }
    }

    void leave() {
        if (!hot_) return;
        hot_ = false;
        invalidate();
    }

    void finish() {
        if (!dragging()) return;
        grab_ = -1;
        if (GetCapture() == GetParent(tree_)) ReleaseCapture();
        invalidate();
    }

private:
    int u(int n) const { return MulDiv(n, dpi_, 96); }

    int range(SCROLLINFO& info) const {
        info.cbSize = sizeof(info);
        info.fMask = SIF_RANGE | SIF_PAGE | SIF_POS;
        if (!contentWidth_ || !(GetWindowLongW(tree_, GWL_STYLE) & WS_VSCROLL) ||
            !GetScrollInfo(tree_, SB_VERT, &info) || !info.nPage) return 0;
        return (std::max)(0, info.nMax - info.nMin + 1 - static_cast<int>(info.nPage));
    }

    void scroll() {
        SCROLLINFO state{};
        const int limit = range(state);
        const auto bar = thumb();
        const int track = lane_.bottom - lane_.top - 2 * u(4) - (bar.bottom - bar.top);
        if (!limit || track <= 0 || IsRectEmpty(&bar)) return;
        const int target = MulDiv(bar.top - lane_.top - u(4), limit, track);
        int delta = target - (state.nPos - state.nMin);
        if (!delta) return;
        // TVGN_FIRSTVISIBLE scrolls without selecting the destination. Walk
        // visible neighbours only, so folded subgroups never count as steps.
        auto node = TreeView_GetFirstVisible(tree_);
        while (node && delta != 0) {
            node = delta > 0 ? TreeView_GetNextVisible(tree_, node) : TreeView_GetPrevVisible(tree_, node);
            delta += delta > 0 ? -1 : 1;
        }
        if (node) TreeView_SelectSetFirstVisible(tree_, node);
    }

    void invalidate() const {
        RedrawWindow(GetParent(tree_), &lane_, nullptr, RDW_INVALIDATE | RDW_NOERASE | RDW_NOCHILDREN);
    }

    HWND tree_ = nullptr;
    RECT lane_{}, last_{};
    int contentWidth_ = 0, dpi_ = 96, grab_ = -1, pointerY_ = 0;
    bool hot_ = false;
};

} // namespace clipnest

#pragma once

#include "brand.h"
#include <commctrl.h>
#include <dwmapi.h>
#include <uxtheme.h>
#include <oleacc.h>
#include <string>
#include <string_view>
#include <wrl/client.h>

namespace clipnest::ui {

// Windows owns the caption, sizing and system menu. Older builds ignore
// unsupported color attributes and keep their native caption.
inline void themeCaption(HWND window) {
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DwmSetWindowAttribute(window, DWMWA_CAPTION_COLOR, &brand::captionBar, sizeof(COLORREF));
    DwmSetWindowAttribute(window, DWMWA_TEXT_COLOR, &brand::ink, sizeof(COLORREF));
}

inline void themeScrollbars(HWND control) {
    if (control) SetWindowTheme(control, L"DarkMode_Explorer", nullptr);
}

inline HBRUSH textSurface(HDC dc, COLORREF foreground, COLORREF surface) {
    SetTextColor(dc, foreground);
    SetBkColor(dc, surface);
    SetDCBrushColor(dc, surface);
    return static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
}

inline void fill(HDC dc, const RECT& area, COLORREF color) {
    const auto brush = GetSysColorBrush(COLOR_WINDOW);
    SetDCBrushColor(dc, color);
    const auto dcBrush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    FillRect(dc, &area, dcBrush ? dcBrush : brush);
}

inline void rounded(HDC dc, const RECT& area, int diameter, COLORREF color, COLORREF border) {
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, color);
    SetDCPenColor(dc, border);
    RoundRect(dc, area.left, area.top, area.right, area.bottom, diameter, diameter);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

inline void drawText(HDC dc, HFONT font, COLORREF color, std::wstring_view text, RECT area,
              UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX) {
    const auto old = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area, flags);
    SelectObject(dc, old);
}

inline void focusRing(HDC dc, RECT r, int inset, int radius, COLORREF color) {
    InflateRect(&r, -inset, -inset);
    const auto brush = SelectObject(dc, GetStockObject(HOLLOW_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCPenColor(dc, color);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, radius, radius);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
}

// Native EDIT and Rich Edit controls keep their values, text selection and
// accessibility roles. Give controls without a preceding label an explicit name.
inline LRESULT CALLBACK clearName(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR subclass, DWORD_PTR data) {
    if (message == WM_NCDESTROY) {
        auto* properties = reinterpret_cast<IAccPropServices*>(data);
        const MSAAPROPID name = PROPID_ACC_NAME;
        properties->ClearHwndProps(hwnd, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &name, 1);
        properties->Release();
        RemoveWindowSubclass(hwnd, clearName, subclass);
    }
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

inline void accessibleName(HWND control, const wchar_t* name) {
    DWORD_PTR current{};
    if (control && GetWindowSubclass(control, clearName, 1, &current)) {
        reinterpret_cast<IAccPropServices*>(current)->SetHwndPropStr(
            control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, name);
        NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, control, OBJID_CLIENT, CHILDID_SELF);
        return;
    }
    Microsoft::WRL::ComPtr<IAccPropServices> properties;
    if (control && SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER,
                                                IID_PPV_ARGS(&properties)))) {
        if (SetWindowSubclass(control, clearName, 1, reinterpret_cast<DWORD_PTR>(properties.Get()))) {
            properties->SetHwndPropStr(control, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, name);
            properties.Detach(); // released when Windows destroys the control
        }
    }
}

inline LRESULT CALLBACK trackButton(HWND button, UINT message, WPARAM wParam, LPARAM lParam,
                             UINT_PTR subclass, DWORD_PTR) {
    if (message == WM_MOUSEMOVE) {
        TRACKMOUSEEVENT track{sizeof(track), TME_QUERY, button};
        if (!TrackMouseEvent(&track) || !(track.dwFlags & TME_LEAVE)) {
            track = {sizeof(track), TME_LEAVE, button};
            TrackMouseEvent(&track);
            InvalidateRect(button, nullptr, FALSE);
        }
    } else if (message == WM_MOUSELEAVE) InvalidateRect(button, nullptr, FALSE);
    else if (message == WM_NCDESTROY) RemoveWindowSubclass(button, trackButton, subclass);
    return DefSubclassProc(button, message, wParam, lParam);
}

inline HWND createTips(HWND owner, int maxWidth) {
    auto tips = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX,
        CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (tips) {
        SendMessageW(tips, TTM_SETMAXTIPWIDTH, 0, maxWidth);
        SendMessageW(tips, TTM_SETDELAYTIME, TTDT_INITIAL, 500);
    }
    return tips;
}

inline void tip(HWND tips, HWND control, const wchar_t* text, bool update = false) {
    if (!tips || !control) return;
    TOOLINFOW tool{sizeof(tool)};
    tool.hwnd = GetParent(control);
    tool.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    tool.uId = reinterpret_cast<UINT_PTR>(control);
    tool.lpszText = const_cast<wchar_t*>(text);
    SendMessageW(tips, update ? TTM_UPDATETIPTEXTW : TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tool));
}

// A short, non-activating result message when the palette is in the background.
// The text is always an operation status, never clipboard or window contents.
class ResultTip {
public:
    ~ResultTip() { hide(); }
    HWND window() const { return tip_; }

    void hide() {
        if (tip_) DestroyWindow(tip_);
        tip_ = nullptr;
        text_.clear();
    }

    bool show(HWND panel, const std::wstring& text, int maxWidth, int gap) {
        hide();
        MONITORINFO monitor{sizeof(monitor)};
        if (text.empty() || !GetMonitorInfoW(MonitorFromWindow(GetForegroundWindow(), MONITOR_DEFAULTTOPRIMARY),
                                              &monitor)) return false;
        const auto& work = monitor.rcWork;
        tip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT,
            TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX | TTS_NOANIMATE | TTS_NOFADE,
            0, 0, 0, 0, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!tip_) return false;
        text_ = text;
        TOOLINFOW tool{sizeof(tool)};
        tool.hwnd = panel;
        tool.uFlags = TTF_TRACK | TTF_ABSOLUTE | TTF_TRANSPARENT;
        tool.uId = 1;
        tool.lpszText = text_.data();
        const auto data = reinterpret_cast<LPARAM>(&tool);
        SendMessageW(tip_, TTM_SETMAXTIPWIDTH, 0, maxWidth);
        if (!SendMessageW(tip_, TTM_ADDTOOLW, 0, data)) { hide(); return false; }
        SendMessageW(tip_, TTM_TRACKPOSITION, 0, MAKELPARAM(work.right - maxWidth - gap, work.bottom - 4 * gap));
        SendMessageW(tip_, TTM_TRACKACTIVATE, TRUE, data);
        RECT bounds{};
        GetWindowRect(tip_, &bounds);
        const auto x = work.right - (bounds.right - bounds.left) - gap;
        const auto y = work.bottom - (bounds.bottom - bounds.top) - gap;
        SetWindowPos(tip_, HWND_TOPMOST, x, y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        return true;
    }

private:
    HWND tip_ = nullptr;
    std::wstring text_;
};

} // namespace clipnest::ui

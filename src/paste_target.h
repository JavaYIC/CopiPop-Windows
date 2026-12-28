#pragma once

#include <windows.h>
#include <iterator>
#include <string_view>

namespace clipnest {

// A destination belongs to one invocation. A recycled handle, the taskbar,
// or another control that acquired focus must never inherit that invocation.
struct PasteTarget {
    HWND window = nullptr, focus = nullptr;
    DWORD thread = 0, process = 0;

    static PasteTarget from(HWND candidate, HWND panel) {
        PasteTarget target;
        const HWND root = candidate ? GetAncestor(candidate, GA_ROOT) : nullptr;
        if (!root || root == panel || (panel && GetAncestor(root, GA_ROOTOWNER) == panel) ||
            root == GetShellWindow() || root == GetDesktopWindow() || !IsWindowVisible(root) ||
            !IsWindowEnabled(root) || IsIconic(root)) return {};
        wchar_t name[96]{};
        if (!GetClassNameW(root, name, static_cast<int>(std::size(name)))) return {};
        for (const auto* shell : {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
                                  L"WorkerW", L"Progman", L"#32768", L"tooltips_class32"})
            if (std::wstring_view(name) == shell) return {};
        target.thread = GetWindowThreadProcessId(root, &target.process);
        if (!target.thread || !target.process) return {};
        target.window = root;
        GUITHREADINFO info{sizeof(info)};
        if (GetGUIThreadInfo(target.thread, &info) && info.hwndActive == root && info.hwndFocus &&
            GetAncestor(info.hwndFocus, GA_ROOT) == root) target.focus = info.hwndFocus;
        return target;
    }

    bool valid(HWND panel) const {
        if (!window) return false;
        const auto now = from(window, panel);
        return now.window == window && now.thread == thread && now.process == process &&
               (!focus || (IsWindow(focus) && GetAncestor(focus, GA_ROOT) == window));
    }

    bool ready(HWND panel) const {
        if (!window || GetForegroundWindow() != window) return false;
        const auto now = from(window, panel);
        return now.window == window && now.thread == thread && now.process == process &&
               (!focus || focus == now.focus);
    }
};

} // namespace clipnest

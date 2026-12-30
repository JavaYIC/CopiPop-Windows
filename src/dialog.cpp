#include "controls.h"
#include "dialog.h"
#include "dusk_icons.h"
#include "favorites.h"
#include "markdown.h"

#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <ctime>

namespace clipnest {

bool setMultilineText(HWND field, const std::wstring& text) {
    // Native multiline EDIT expects CRLF. Normalize only the displayed copy.
    if (text.find_first_of(L"\r\n") == std::wstring::npos)
        return SetWindowTextW(field, text.c_str()) != FALSE;

    std::wstring display;
    display.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        const auto ch = text[i];
        if (ch == '\r' || ch == '\n') {
            if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            display += L"\r\n";
        } else display += ch;
    }
    return SetWindowTextW(field, display.c_str()) != FALSE;
}

namespace {

constexpr wchar_t editorClass[] = L"ClipNest.Editor.1";
constexpr int saveId = 1;
constexpr int cancelId = 2;
constexpr int markdownId = 106, previewId = 107;
constexpr int boldId = 108, italicId = 109, codeId = 110, linkId = 111;
constexpr int hintId = 112, bodyLabelId = 113;
constexpr DWORD editorStyle = WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN;
constexpr DWORD editorEx = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;

struct Editor {
    const Clip& clip;
    const std::wstring& body;
    bool editable;
    bool create;
    const SaveClip& save;
    bool accepted = false;
    HFONT font = nullptr, smallFont = nullptr, reading = nullptr;
    HWND window = nullptr, tips = nullptr;
    std::array<HWND, 5> fields{};
    std::array<RECT, 5> boxes{};
    HWND pinned = nullptr;
    HWND mode = nullptr, preview = nullptr;
    bool previewing = false;
    bool error = false;
    bool ready = false;
    int dpi = 96;
};

int unit(const Editor& editor, int value) { return MulDiv(value, editor.dpi, 96); }

std::wstring textOf(HWND window) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(window, text.data(), static_cast<int>(text.size()))));
    return text;
}

HWND control(Editor& editor, const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
    HWND child = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0,
        editor.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (child && (style & BS_TYPEMASK) == BS_OWNERDRAW && !lstrcmpW(cls, L"BUTTON"))
        SetWindowSubclass(child, ui::trackButton, id, 0);
    return child;
}

void setFonts(Editor& e) {
    const auto update = [&](HFONT& old, int size) {
        auto font = CreateFontW(-unit(e, size), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, brand::textFace);
        if (font && old) DeleteObject(old);
        if (font) old = font;
    };
    update(e.font, brand::textSize);
    update(e.smallFont, brand::labelSize);
    update(e.reading, brand::readingSize);
    for (auto ctl = GetWindow(e.window, GW_CHILD); ctl; ctl = GetWindow(ctl, GW_HWNDNEXT)) {
        if (ctl == e.preview) continue;
        const int id = GetDlgCtrlID(ctl);
        auto font = id == 104 ? e.reading : (id >= hintId ? e.smallFont : e.font);
        SendMessageW(ctl, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    for (auto field : e.fields) SendMessageW(field, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
}

void layoutEditor(Editor& e) {
    if (!e.ready) return;
    RECT area{};
    GetClientRect(e.window, &area);
    const auto u = [&](int n) { return unit(e, n); };
    const int w = area.right, h = area.bottom, pad = u(w < u(600) ? 16 : 22);
    const int column = (w - 2 * pad - u(16)) / 2;
    const auto move = [&](int id, int x, int y, int width, int height) {
        if (auto child = GetDlgItem(e.window, id)) MoveWindow(child, x, y, width, height, TRUE);
    };
    for (int i = 0; i < 4; ++i) {
        const int x = pad + (i % 2) * (column + u(16)), y = u(14 + (i / 2) * 66);
        move(120 + i, x, y, column, u(20));
        e.boxes[i] = {x, y + u(23), x + column, y + u(58)};
        move(100 + i, x + u(10), y + u(31), column - u(20), u(21));
    }
    move(markdownId, pad, u(148), u(110), u(30));
    for (int i = 0; i < 4; ++i)
        move(boldId + i, pad + u(115 + 56 * i), u(148), u(52), u(30));
    move(previewId, w - pad - u(88), u(148), u(88), u(30));
    move(bodyLabelId, pad, u(148), w - 2 * pad, u(30));
    e.boxes[4] = {pad, u(185), w - pad, h - u(91)};
    const int left = pad + u(12), top = u(196), width = w - 2 * left, height = std::max(u(38), h - top - u(102));
    move(104, left, top, width, height);
    if (e.preview) MoveWindow(e.preview, left, top, width, height, TRUE);
    move(hintId, pad, h - u(87), w - 2 * pad, u(23));
    move(105, pad, h - u(54), u(130), u(36));
    move(cancelId, w - pad - u(189), h - u(54), u(86), u(36));
    move(saveId, w - pad - u(94), h - u(54), u(94), u(36));
    InvalidateRect(e.window, nullptr, FALSE);
}

void drawFields(const Editor& e, HDC dc) {
    RECT area{};
    GetClientRect(e.window, &area);
    ui::fill(dc, area, brand::panel);
    for (size_t i = 0; i < e.fields.size(); ++i) {
        const bool focused = e.fields[i] == GetFocus() || (i == 4 && e.previewing && e.preview == GetFocus());
        ui::rounded(dc, e.boxes[i], unit(e, brand::fieldDiameter), brand::panel, focused ? brand::accentInk : brand::line);
    }
}

std::optional<ui::Icon> actionIcon(const DRAWITEMSTRUCT& item) {
    switch (item.CtlID) {
    case 321: return ui::Icon::Restore;
    case 322: return ui::Icon::Privacy;
    case IDCANCEL: return ui::Icon::Cancel;
    case IDOK:
        return GetDlgItem(GetParent(item.hwndItem), 331) ? ui::Icon::Restore : ui::Icon::Save;
    default: return std::nullopt;
    }
}

void drawButton(const DRAWITEMSTRUCT& item, HFONT font, int dpi) {
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const bool primary = item.CtlID == IDOK;
    const bool pressed = item.itemState & ODS_SELECTED;
    const bool disabled = item.itemState & ODS_DISABLED;
    const bool quiet = item.CtlID >= boldId && item.CtlID <= linkId;
    TRACKMOUSEEVENT mouse{sizeof mouse, TME_QUERY, item.hwndItem};
    const bool hover = TrackMouseEvent(&mouse) && (mouse.dwFlags & TME_LEAVE);
    const auto color = disabled ? brand::fieldSurface :
        primary ? (pressed ? brand::accentPressed : hover ? brand::accentHover : brand::accent) :
        pressed ? brand::tabTrack : hover ? brand::hoverSurface : quiet ? brand::panel : brand::background;
    const auto label = disabled ? brand::muted : primary ? brand::onAccent : brand::ink;
    const auto edge = primary || quiet ? color : hover && !disabled ? brand::outline : brand::line;
    const auto glyph = actionIcon(item);
    const int d = glyph ? item.rcItem.bottom - item.rcItem.top : u(brand::buttonDiameter);
    ui::fill(item.hDC, item.rcItem, brand::panel);
    ui::drawFace(item.hDC, item.rcItem, d, color, edge);
    auto area = item.rcItem;
    const auto text = textOf(item.hwndItem);
    if (glyph) {
        const auto old = SelectObject(item.hDC, font);
        SIZE extent{};
        GetTextExtentPoint32W(item.hDC, text.data(), static_cast<int>(text.size()), &extent);
        SelectObject(item.hDC, old);
        const int size = u(16), offset = size + u(6);
        // Keep native text legible even under enlarged system fonts.
        if (extent.cx + offset + u(8) <= area.right - area.left) {
            const LONG x = (area.left + area.right - extent.cx - offset) / 2;
            ui::drawIcon(item.hDC, *glyph, {x,area.top,x+size,area.bottom}, size,
                         primary || disabled ? label : brand::iconInk,
                         primary || disabled ? label : brand::iconDetail);
            area.left += offset;
        }
    }
    ui::drawText(item.hDC, font, label, text, area, DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX);
    if ((item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT))
        ui::focusRing(item.hDC, item.rcItem, u(2), d, primary ? brand::onAccent : brand::accentInk);
}

// Only paint the face. Selection, the popup, keyboard, focus, accessibility
// and auto-check state remain with the native ComboBox and Button controls.
void drawChoice(HWND control, HDC dc, bool combo) {
    const int dpi = static_cast<int>(GetDpiForWindow(control));
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const bool enabled = IsWindowEnabled(control) != FALSE;
    TRACKMOUSEEVENT mouse{sizeof mouse, TME_QUERY, control};
    const bool hover = TrackMouseEvent(&mouse) && (mouse.dwFlags & TME_LEAVE);
    const bool focus = GetFocus() == control;
    const auto edge = enabled && (focus || hover) ? brand::accentInk : brand::outline;
    const auto text = enabled ? brand::ink : brand::muted;
    const auto font = reinterpret_cast<HFONT>(SendMessageW(control, WM_GETFONT, 0, 0));
    RECT r{};
    GetClientRect(control, &r);
    ui::fill(dc, r, brand::panel);
    if (combo) {
        ui::drawFace(dc, r, u(15), brand::fieldSurface, edge);
        ui::drawIcon(dc, ui::Icon::Chevron, {r.right-u(17),r.top,r.right,r.bottom},
                     u(13), enabled ? brand::iconInk : brand::muted);
        r.left += u(7);
        r.right -= u(20);
    } else {
        const bool checked = SendMessageW(control, BM_GETCHECK, 0, 0) == BST_CHECKED;
        const int side = u(13), y = (r.bottom - side) / 2;
        const RECT tick{0, y, side, y + side};
        const auto fill = enabled ? brand::accent : brand::tabTrack;
        ui::drawFace(dc, tick, u(6), checked ? fill : brand::fieldSurface, checked ? fill : edge);
        if (checked) ui::drawIcon(dc, ui::Icon::Save, tick, side, brand::onAccent, brand::onAccent);
        r.left += side + u(4);
        if (focus && !(SendMessageW(control, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS))
            ui::focusRing(dc, r, 0, u(4), brand::accentInk);
    }
    ui::drawText(dc, font, text, textOf(control), r);
}

LRESULT CALLBACK choiceProc(HWND control, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR combo) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        PAINTSTRUCT ps{};
        HDC dc = msg == WM_PAINT ? BeginPaint(control, &ps) : reinterpret_cast<HDC>(wp);
        if (dc) drawChoice(control, dc, combo != 0);
        if (msg == WM_PAINT) EndPaint(control, &ps);
        return 0;
    }
    if (msg == WM_CTLCOLORLISTBOX)
        return reinterpret_cast<LRESULT>(ui::textSurface(reinterpret_cast<HDC>(wp), brand::ink, brand::fieldSurface));
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(control, choiceProc, id);
    const auto result = DefSubclassProc(control, msg, wp, lp);
    switch (msg) {
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case WM_UPDATEUISTATE:
    case WM_KEYDOWN: case WM_CHAR: case WM_LBUTTONUP: case WM_MOUSEWHEEL:
    case BM_SETCHECK: case CB_SHOWDROPDOWN: case CB_SETCURSEL:
        if (IsWindow(control)) InvalidateRect(control, nullptr, FALSE);
    }
    return result;
}

void themeForm(HWND window) {
    ui::themeCaption(window);
    for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        wchar_t type[32]{};
        GetClassNameW(child, type, ARRAYSIZE(type));
        const auto style = GetWindowLongPtrW(child, GWL_STYLE);
        const bool combo = !lstrcmpiW(type, L"ComboBox") && (style & CBS_DROPDOWNLIST) == CBS_DROPDOWNLIST;
        const bool check = !lstrcmpiW(type, L"Button") && (style & BS_TYPEMASK) == BS_AUTOCHECKBOX;
        if (combo || check) {
            SetWindowSubclass(child, ui::trackButton, 1, 0);
            SetWindowSubclass(child, choiceProc, 1, combo);
            COMBOBOXINFO info{sizeof(info)};
            if (combo && GetComboBoxInfo(child, &info)) ui::themeScrollbars(info.hwndList);
        } else if (style & (WS_VSCROLL | WS_HSCROLL)) ui::themeScrollbars(child);
    }
}

void hint(Editor& e, const wchar_t* error = nullptr) {
    e.error = error != nullptr;
    const auto label = GetDlgItem(e.window, hintId);
    SetWindowTextW(label, error ? error : !e.editable ? L"仅修改名称、分组、标签和缩写" :
        e.clip.kind == Kind::RichText ? L"修改正文后，原格式会保留在历史中" :
        L"模板可用 {{date}} 和 {{time}}");
    if (error) NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, label, OBJID_CLIENT, CHILDID_SELF);
}

bool markdownMode(const Editor& editor) {
    return editor.mode && SendMessageW(editor.mode, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

void updateMode(Editor& editor) {
    const bool markdown = markdownMode(editor);
    for (int id = boldId; id <= linkId; ++id)
        ShowWindow(GetDlgItem(editor.window, id), markdown && !editor.previewing ? SW_SHOWNA : SW_HIDE);
    HWND toggle = GetDlgItem(editor.window, previewId);
    SetWindowTextW(toggle, editor.previewing ? L"返回编辑" : L"预览");
    ShowWindow(toggle, markdown ? SW_SHOWNA : SW_HIDE);
    ShowWindow(editor.fields[4], editor.previewing ? SW_HIDE : SW_SHOWNA);
    if (editor.preview) ShowWindow(editor.preview, editor.previewing ? SW_SHOWNA : SW_HIDE);
}

void togglePreview(Editor& editor) {
    if (!markdownMode(editor)) return;
    if (!editor.previewing) {
        if (!editor.preview) {
            editor.preview = createMarkdownPreview(editor.window, brand::panel);
            if (editor.preview) {
                ui::accessibleName(editor.preview, L"Markdown 预览");
                layoutEditor(editor);
            }
        }
        if (!renderMarkdown(editor.preview, textOf(editor.fields[4]))) {
            hint(editor, L"暂时无法预览，仍可编辑和保存 Markdown。");
            return;
        }
    }
    editor.previewing = !editor.previewing;
    updateMode(editor);
    SetFocus(editor.previewing ? editor.preview : editor.fields[4]);
}

void formatSelection(Editor& editor, int id) {
    if (!markdownMode(editor) || editor.previewing) return;
    const auto field = editor.fields[4];
    DWORD start = 0, end = 0;
    SendMessageW(field, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
    const auto content = textOf(field);
    if (start > end || end > content.size()) return;
    const auto selected = content.substr(start, end - start);
    const std::wstring marker = id == boldId ? L"**" : id == italicId ? L"*" : id == linkId ? L"[" : L"`";
    const auto insert = marker + selected + (id == linkId ? L"](https://)" : marker);
    SetFocus(field);
    if (GetWindowTextLengthW(field) + insert.size() - selected.size() >
            static_cast<size_t>(SendMessageW(field, EM_GETLIMITTEXT, 0, 0))) {
        hint(editor, L"正文已达到长度限制，请减少内容。");
        return;
    }
    SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(insert.c_str()));
    if (id == linkId && !selected.empty())
        SendMessageW(field, EM_SETSEL, end + 3, end + 11);
    else SendMessageW(field, EM_SETSEL, start + marker.size(), end + marker.size());
}

bool isPinned(const Editor& e) {
    return SendMessageW(e.pinned, BM_GETCHECK, 0, 0) == BST_CHECKED;
}

bool bodyModified(const Editor& e) {
    return e.editable && SendMessageW(e.fields[4], EM_GETMODIFY, 0, 0);
}

bool dirty(const Editor& e) {
    const bool markdown = e.clip.kind == Kind::Markdown || e.clip.kind == Kind::RichText;
    return bodyModified(e) || isPinned(e) != e.clip.pinned || (e.editable && markdown != markdownMode(e)) ||
        textOf(e.fields[0]) != e.clip.title || textOf(e.fields[1]) != e.clip.group ||
        textOf(e.fields[2]) != e.clip.tags || textOf(e.fields[3]) != e.clip.keyword;
}

void save(Editor& e) {
    const bool modified = bodyModified(e);
    const auto edited = modified ? textOf(e.fields[4]) : std::wstring{};
    const auto& body = modified ? edited : e.body;
    if ((e.create || modified) && body.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
        if (e.previewing) togglePreview(e);
        SetFocus(e.fields[4]);
        hint(e, L"请输入正文，再保存这条记录。");
        return;
    }
    auto draft = e.clip;
    draft.pinned = isPinned(e);
    draft.title = textOf(e.fields[0]);
    draft.group = textOf(e.fields[1]);
    std::replace(draft.group.begin(), draft.group.end(), L'/', L'\\');
    if (draft.pinned && !validGroup(draft.group)) {
        SetFocus(e.fields[1]);
        hint(e, L"分组名称无效。用 / 分隔层级，留空可移到未分组。");
        return;
    }
    draft.tags = textOf(e.fields[2]);
    draft.keyword = textOf(e.fields[3]);
    // Metadata-only edits to rich text must retain every clipboard format.
    if (e.editable && (e.clip.kind != Kind::RichText || body != e.body)) {
        if (markdownMode(e)) draft.kind = Kind::Markdown;
        else if (draft.kind == Kind::Markdown) draft.kind = Kind::Text;
    }
    if (!e.save(std::move(draft), body)) {
        hint(e, L"保存失败，草稿已保留。请检查文件冲突、分组或磁盘空间。");
        return;
    }
    e.accepted = true;
    DestroyWindow(e.window);
}

void cancel(Editor& e) {
    if (dirty(e)) {
        const int answer = MessageBoxW(e.window, L"要保存对这条记录的修改吗？\n选择“否”将放弃修改。",
                                       L"CopiPop", MB_YESNOCANCEL | MB_ICONQUESTION | MB_DEFBUTTON1);
        if (answer == IDYES) { save(e); return; }
        if (answer != IDNO) return;
    }
    DestroyWindow(e.window);
}

bool initializeEditor(Editor& e) {
    e.tips = ui::createTips(e.window, unit(e, 330));
    const wchar_t* labels[] = {L"名称", L"分组", L"标签", L"缩写"};
    const wchar_t* cues[] = {L"留空时用正文首行", L"用 / 分隔多级分组", L"用于搜索", L"快速匹配短语"};
    const std::wstring* values[] = {&e.clip.title, &e.clip.group, &e.clip.tags, &e.clip.keyword};
    const int limits[] = {512, 256, 1024, 128};
    for (int i = 0; i < 4; ++i) {
        control(e, L"STATIC", labels[i], SS_CENTERIMAGE, 120 + i);
        auto field = control(e, L"EDIT", values[i]->c_str(), WS_TABSTOP | ES_AUTOHSCROLL, 100 + i);
        if (!field) return false;
        e.fields[i] = field;
        ui::accessibleName(field, labels[i]);
        SendMessageW(field, EM_SETLIMITTEXT, limits[i], 0);
        SendMessageW(field, EM_SETCUEBANNER, FALSE, reinterpret_cast<LPARAM>(cues[i]));
    }
    if (e.editable) {
        e.mode = control(e, L"BUTTON", L"Markdown", WS_TABSTOP | BS_AUTOCHECKBOX, markdownId);
        if (!e.mode) return false;
        const bool markdown = e.clip.kind == Kind::Markdown || e.clip.kind == Kind::RichText;
        SendMessageW(e.mode, BM_SETCHECK, markdown ? BST_CHECKED : BST_UNCHECKED, 0);
        constexpr const wchar_t* buttons[] = {L"加粗", L"斜体", L"代码", L"链接", L"预览"};
        constexpr const wchar_t* tips[] = {L"加粗 (Ctrl+B)", L"斜体 (Ctrl+I)", L"行内代码",
                                           L"链接 (Ctrl+K)", L"预览或返回编辑 (Ctrl+P)"};
        for (int i = 0; i < 5; ++i)
            ui::tip(e.tips, control(e, L"BUTTON", buttons[i], WS_TABSTOP | BS_OWNERDRAW,
                i == 4 ? previewId : boldId + i), tips[i]);
    } else {
        control(e, L"STATIC", e.clip.kind == Kind::RichText ? L"该富文本没有可编辑的文字" : L"内容预览",
                SS_CENTERIMAGE, bodyLabelId);
    }
    DWORD style = WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN;
    if (!e.editable) style |= ES_READONLY;
    auto field = e.fields[4] = control(e, L"EDIT", L"", style, 104);
    if (!field) return false;
    ui::accessibleName(field, L"正文");
    SendMessageW(field, EM_SETLIMITTEXT, 8 * 1024 * 1024, 0);
    if (!setMultilineText(field, e.body)) return false;
    SendMessageW(field, EM_SETMODIFY, FALSE, 0);
    if (e.mode) updateMode(e);
    control(e, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX, hintId);
    e.pinned = control(e, L"BUTTON", L"收藏此条", WS_TABSTOP | BS_AUTOCHECKBOX, 105);
    if (!e.pinned) return false;
    SendMessageW(e.pinned, BM_SETCHECK, e.clip.pinned ? BST_CHECKED : BST_UNCHECKED, 0);
    control(e, L"BUTTON", L"取消", WS_TABSTOP | BS_OWNERDRAW, cancelId);
    auto button = control(e, L"BUTTON", L"保存", WS_TABSTOP | BS_OWNERDRAW, saveId);
    if (!button) return false;
    ui::tip(e.tips, button, L"保存 (Ctrl+S)");
    themeForm(e.window);
    hint(e);
    setFonts(e);
    e.ready = true;
    layoutEditor(e);
    return true;
}

LRESULT CALLBACK editorProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        auto* editor = static_cast<Editor*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(editor));
        editor->window = window;
    }
    auto* editor = reinterpret_cast<Editor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!editor) return DefWindowProcW(window, message, wParam, lParam);

    switch (message) {
    case WM_CREATE:
        return initializeEditor(*editor) ? 0 : -1;
    case DM_GETDEFID:
        return MAKELRESULT(saveId, DC_HASDEFID);
    case WM_GETMINMAXINFO: {
        auto& info = *reinterpret_cast<MINMAXINFO*>(lParam);
        RECT box{0, 0, unit(*editor, 500), unit(*editor, 378)};
        AdjustWindowRectExForDpi(&box, editorStyle, FALSE, editorEx, editor->dpi);
        info.ptMinTrackSize = {box.right - box.left, box.bottom - box.top};
        return 0;
    }
    case WM_DPICHANGED: {
        editor->dpi = HIWORD(wParam);
        setFonts(*editor);
        const auto& r = *reinterpret_cast<RECT*>(lParam);
        SetWindowPos(window, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        layoutEditor(*editor);
        return 0;
    }
    case WM_SIZE:
        if (wParam != SIZE_MINIMIZED) layoutEditor(*editor);
        return 0;
    case WM_EXITSIZEMOVE:
        if (editor->previewing && textOf(editor->fields[4]).find(L'|') != std::wstring::npos)
            renderMarkdown(editor->preview, textOf(editor->fields[4]));
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PRINTCLIENT:
        if (wParam) drawFields(*editor, reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        auto dc = BeginPaint(window, &ps);
        drawFields(*editor, dc);
        EndPaint(window, &ps);
        return 0;
    }
    case WM_DRAWITEM:
        drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lParam), editor->font, editor->dpi);
        return TRUE;
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wParam);
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lParam));
        SetTextColor(dc, id == hintId && editor->error ? brand::danger : id >= hintId ? brand::muted : brand::ink);
        SetBkColor(dc, brand::panel);
        SetDCBrushColor(dc, brand::panel);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_COMMAND:
        if (LOWORD(wParam) >= 100 && LOWORD(wParam) <= 104) {
            if (HIWORD(wParam) == EN_SETFOCUS || HIWORD(wParam) == EN_KILLFOCUS)
                InvalidateRect(window, nullptr, FALSE);
            if (editor->ready && HIWORD(wParam) == EN_CHANGE && editor->error) hint(*editor);
            if (editor->ready && HIWORD(wParam) == EN_MAXTEXT) hint(*editor, L"已达长度限制，请检查内容后再保存。");
            return 0;
        }
        if (LOWORD(wParam) == markdownId) {
            editor->previewing = false;
            updateMode(*editor);
            SetFocus(editor->fields[4]);
            return 0;
        }
        if (LOWORD(wParam) == previewId) {
            togglePreview(*editor);
            return 0;
        }
        if (LOWORD(wParam) >= boldId && LOWORD(wParam) <= linkId) {
            formatSelection(*editor, LOWORD(wParam));
            return 0;
        }
        if (LOWORD(wParam) == saveId) { save(*editor); return 0; }
        if (LOWORD(wParam) == cancelId) { cancel(*editor); return 0; }
        break;
    case WM_CLOSE:
        cancel(*editor);
        return 0;
    case WM_NCDESTROY:
        for (auto font : {editor->font, editor->smallFont, editor->reading}) if (font) DeleteObject(font);
        break;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}

bool editClip(HWND owner, const Clip& clip, const std::wstring& body, bool editable, bool create,
              const SaveClip& persist) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpszClassName = editorClass;
    cls.lpfnWndProc = editorProc;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = nullptr;
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    Editor editor{clip, body, editable, create, persist};
    editor.dpi = static_cast<int>(GetDpiForWindow(owner));
    RECT frame{0, 0, unit(editor, 680), unit(editor, 536)};
    AdjustWindowRectExForDpi(&frame, editorStyle, FALSE, editorEx, editor.dpi);
    RECT parent{};
    GetWindowRect(owner, &parent);
    LONG width = frame.right - frame.left;
    LONG height = frame.bottom - frame.top;
    LONG x = parent.left + (parent.right - parent.left - width) / 2;
    LONG y = parent.top + (parent.bottom - parent.top - height) / 2;
    MONITORINFO monitor{sizeof(monitor)};
    if (GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const auto& work = monitor.rcWork;
        width = std::min(width, work.right - work.left);
        height = std::min(height, work.bottom - work.top);
        x = std::clamp(x, work.left, work.right - width);
        y = std::clamp(y, work.top, work.bottom - height);
    }
    const auto title = create ? (clip.kind == Kind::Markdown ? L"新建 Markdown" : L"新建短语") : L"编辑剪贴";
    HWND window = CreateWindowExW(editorEx, editorClass, title, editorStyle, x, y, width, height, owner, nullptr, instance, &editor);
    if (!window) return false;
    EnableWindow(owner, FALSE);
    ShowWindow(window, SW_SHOW);
    SetFocus(editable && (!create || markdownMode(editor)) ? editor.fields[4] : editor.fields[0]);
    MSG message{};
    int result = 1;
    while (IsWindow(window) && (result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
            SendMessageW(window, WM_CLOSE, 0, 0);
            continue;
        }
        if (message.message == WM_KEYDOWN && (GetKeyState(VK_CONTROL) & 0x8000) &&
            !(GetKeyState(VK_MENU) & 0x8000)) {
            const auto key = message.wParam;
            if (key == 'A' && (GetFocus() == editor.preview ||
                std::find(editor.fields.begin(), editor.fields.end(), GetFocus()) != editor.fields.end())) {
                SendMessageW(GetFocus(), EM_SETSEL, 0, -1);
                continue;
            }
            if (key == 'S') {
                SendMessageW(window, WM_COMMAND, saveId, 0);
                continue;
            }
            if (key == 'P' && markdownMode(editor)) {
                togglePreview(editor);
                continue;
            }
            if (GetFocus() == editor.fields[4] && markdownMode(editor)) {
                const int id = key == 'B' ? boldId : key == 'I' ? italicId : key == 'K' ? linkId : 0;
                if (id) {
                    formatSelection(editor, id);
                    continue;
                }
            }
        }
        if (!IsDialogMessageW(window, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    if (IsWindow(window)) DestroyWindow(window);
    EnableWindow(owner, TRUE);
    SetActiveWindow(owner);
    if (result == 0) PostQuitMessage(static_cast<int>(message.wParam));
    return editor.accepted;
}

namespace {
constexpr wchar_t keySettingsHint[] = L"保存后立即生效。打开收藏后，再按一次相同快捷键即可收起。";
constexpr int modifierFields[] = {313, 317};
constexpr int keyFields[] = {315, 319};
struct KeySettings {
    const OpenHotkeys& initial;
    const ApplyOpenKeys& apply;
    const std::function<void(HWND)>& privacy;
    bool error = false;
};

// Keep these as native static labels so their names remain available to
// screen readers. Only the heading and its two pictograms are custom painted.
void drawKeyLabel(const DRAWITEMSTRUCT& item, HFONT font, int dpi) {
    const auto u = [dpi](int n) { return MulDiv(n, dpi, 96); };
    const bool title = item.CtlID == 311;
    const auto icon = title ? ui::Icon::Keyboard : item.CtlID == 312 ? ui::Icon::History : ui::Icon::Favorite;
    const auto dc = item.hDC;
    auto r = item.rcItem;
    ui::fill(dc, r, title ? brand::fieldSurface : brand::panel);
    if (title) {
        ui::fill(dc, {r.left, r.bottom - 1, r.right, r.bottom}, brand::bayEdge);
        RECT indent{0, 0, 15, 0};
        MapDialogRect(GetParent(item.hwndItem), &indent);
        r.left += indent.right;
    }
    const int side = std::min<int>(r.bottom - r.top, u(title ? 34 : 18));
    const int y = (r.top + r.bottom - side) / 2;
    const RECT badge{r.left, y, r.left + side, y + side};
    if (title) ui::drawFace(dc, badge, side, brand::mintKey, brand::mintKey);
    ui::drawIcon(dc, icon, badge, title ? u(21) : side, brand::iconInk, brand::gold);
    r.left += side + u(title ? 11 : 8);

    LOGFONTW face{};
    HFONT bold = nullptr;
    if (GetObjectW(font, sizeof(face), &face)) {
        face.lfWeight = FW_SEMIBOLD;
        if (title) face.lfHeight = -u(18);
        bold = CreateFontIndirectW(&face);
    }
    ui::drawText(dc, bold ? bold : font, brand::ink, textOf(item.hwndItem), r);
    if (bold) DeleteObject(bold);
}

void showKeySettings(HWND window, const OpenHotkeys& keys) {
    const auto select = [](HWND combo, UINT value) {
        const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
        for (int i = 0; i < count; ++i) {
            if (SendMessageW(combo, CB_GETITEMDATA, i, 0) == value) {
                SendMessageW(combo, CB_SETCURSEL, i, 0);
                break;
            }
        }
    };
    for (size_t row = 0; row < keys.size(); ++row) {
        select(GetDlgItem(window, modifierFields[row]), keys[row].modifiers);
        select(GetDlgItem(window, keyFields[row]), keys[row].key);
    }
}

INT_PTR CALLBACK keySettingsProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        themeForm(window);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        auto& form = *reinterpret_cast<KeySettings*>(lp);
        const auto add = [](HWND combo, const std::wstring& label, UINT data) {
            const auto index = SendMessageW(combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            if (index >= 0) SendMessageW(combo, CB_SETITEMDATA, index, data);
        };
        for (int row = 0; row < 2; ++row) {
            const auto modifiers = GetDlgItem(window, modifierFields[row]);
            const auto mainKey = GetDlgItem(window, keyFields[row]);
            ui::accessibleName(modifiers, row ? L"打开收藏的修饰键" : L"打开历史的修饰键");
            ui::accessibleName(mainKey, row ? L"打开收藏的主键" : L"打开历史的主键");
            for (auto mods : modifierChoices) add(modifiers, mods ? modifierName(mods) : L"无", mods);
            for (UINT key = 1; key <= 255; ++key) {
                const auto label = mainKeyName(key);
                if (!label.empty()) add(mainKey, label, key);
            }
        }
        for (int id : {IDOK, IDCANCEL, 321, 322}) SetWindowSubclass(GetDlgItem(window, id), ui::trackButton, id, 0);
        showKeySettings(window, form.initial);
        SetDlgItemTextW(window, 320, keySettingsHint);
        return TRUE;
    }
    auto state = reinterpret_cast<KeySettings*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!state) return FALSE;
    if (msg == WM_DRAWITEM) {
        const auto& item = *reinterpret_cast<DRAWITEMSTRUCT*>(lp);
        const auto font = reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0));
        const int dpi = static_cast<int>(GetDpiForWindow(window));
        if (item.CtlType == ODT_STATIC) drawKeyLabel(item, font, dpi);
        else if (item.CtlType == ODT_BUTTON) drawButton(item, font, dpi);
        else return FALSE;
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC) {
        const auto dc = reinterpret_cast<HDC>(wp);
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
        const auto tone = id == 320 ? (state->error ? brand::danger : brand::muted) :
            id == 314 || id == 318 ? brand::muted : brand::ink;
        return reinterpret_cast<INT_PTR>(ui::textSurface(dc, tone, brand::panel));
    }
    if (msg != WM_COMMAND) return FALSE;
    const int id = LOWORD(wp);
    if (id == IDCANCEL) { EndDialog(window, IDCANCEL); return TRUE; }
    if (id == 322) { state->privacy(window); return TRUE; }
    if (id == 321) showKeySettings(window, defaultOpenKeys);
    else if (id != IDOK && HIWORD(wp) != CBN_SELCHANGE) return FALSE;
    const auto read = [window](int field) {
        const auto combo = GetDlgItem(window, field);
        const auto index = SendMessageW(combo, CB_GETCURSEL, 0, 0);
        return static_cast<UINT>(SendMessageW(combo, CB_GETITEMDATA, index, 0));
    };
    OpenHotkeys keys{};
    for (size_t row = 0; row < keys.size(); ++row)
        keys[row] = {read(modifierFields[row]), read(keyFields[row])};
    std::wstring error;
    if (const auto invalid = hotkeyError(keys)) error = invalid;
    else if (id == IDOK) {
        error = state->apply(keys);
        if (error.empty()) { EndDialog(window, IDOK); return TRUE; }
    }
    state->error = !error.empty();
    SetDlgItemTextW(window, 320, state->error ? error.c_str() : keySettingsHint);
    if (state->error) NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, GetDlgItem(window, 320), OBJID_CLIENT, CHILDID_SELF);
    return TRUE;
}
} // namespace

bool editOpenKeys(HWND owner, const OpenHotkeys& keys, const ApplyOpenKeys& apply,
                  const std::function<void(HWND)>& privacy) {
    KeySettings form{keys, apply, privacy};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(310), owner,
                           keySettingsProc, reinterpret_cast<LPARAM>(&form)) == IDOK;
}

namespace {
struct PrivacyForm {
    PrivacyPolicy policy;
    bool canEncrypt, encrypted;
    const ApplyPrivacy& apply;
    bool error = false;
};

INT_PTR CALLBACK privacyProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    auto* form = reinterpret_cast<PrivacyForm*>(GetWindowLongPtrW(window,DWLP_USER));
    const auto checked = [window](int id) { return IsDlgButtonChecked(window,id) == BST_CHECKED; };
    const auto enable = [&] {
        EnableWindow(GetDlgItem(window,353),checked(352));
        EnableWindow(GetDlgItem(window,359),checked(358));
    };
    if (msg == WM_INITDIALOG) {
        themeForm(window);
        SetWindowLongPtrW(window,DWLP_USER,lp);
        form = reinterpret_cast<PrivacyForm*>(lp);
        const auto& p = form->policy;
        const auto check = [&](int id, bool on) { CheckDlgButton(window,id,on ? BST_CHECKED : BST_UNCHECKED); };
        check(352,p.recording);
        check(358,p.detect);
        check(360,p.hide);
        check(365,form->encrypted);
        EnableWindow(GetDlgItem(window,365),form->canEncrypt);
        SetDlgItemTextW(window,366, form->canEncrypt ?
            L"更换设备前请备份 EFS 证书。Markdown 收藏保持原样。" : L"当前文件或系统不支持 EFS 加密。");
        const auto add = [&](int id, const std::wstring& caption, int value, bool current) {
            const auto index = SendDlgItemMessageW(window,id,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(caption.c_str()));
            SendDlgItemMessageW(window,id,CB_SETITEMDATA,index,value);
            if (current) SendDlgItemMessageW(window,id,CB_SETCURSEL,index,0);
        };
        const bool paused = p.recording && p.pausedUntil > std::time(nullptr);
        if (paused) add(353,L"保持当前暂停",0,true);
        add(353,paused ? L"立即恢复" : L"正常记录",1,!paused);
        for (int n : {15,30,60}) add(353,L"暂停 " + std::to_wstring(n) + L" 分钟",n,false);
        for (int n : {0,1,5,15,30}) add(359,n ? L"内存暂存 " + std::to_wstring(n) + L" 分钟" : L"直接忽略",n,n==p.minutes);
        for (int n : {0,1,7,30,90}) add(364,n ? std::to_wstring(n) + L" 天" : L"不按天清理",n,n==p.days);
        const auto field = GetDlgItem(window,355);
        ui::accessibleName(field,L"排除的应用进程名");
        ui::accessibleName(GetDlgItem(window,353),L"暂停记录时长");
        ui::accessibleName(GetDlgItem(window,359),L"敏感内容处理方式");
        ui::accessibleName(GetDlgItem(window,364),L"新增普通历史保留时间");
        SendMessageW(field,EM_SETLIMITTEXT,8192,0);
        setMultilineText(field,p.excluded);
        for (int id : {IDOK,IDCANCEL}) SetWindowSubclass(GetDlgItem(window,id),ui::trackButton,id,0);
        enable();
        return TRUE;
    }
    if (!form) return FALSE;
    if (msg == WM_DRAWITEM) {
        drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp),reinterpret_cast<HFONT>(SendMessageW(window,WM_GETFONT,0,0)),
                   static_cast<int>(GetDpiForWindow(window)));
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT || msg == WM_CTLCOLORBTN) {
        const int id = GetDlgCtrlID(reinterpret_cast<HWND>(lp));
        const auto dc = reinterpret_cast<HDC>(wp);
        const auto tone = id==351 || id==357 || id==362 ? brand::accentInk :
            id==366 && form->error ? brand::danger : id==356 || id==361 || id==366 ? brand::muted : brand::ink;
        return reinterpret_cast<INT_PTR>(ui::textSurface(dc, tone, id == 355 ? brand::fieldSurface : brand::panel));
    }
    if (msg != WM_COMMAND) return FALSE;
    const int id = LOWORD(wp);
    if (id==IDCANCEL) { EndDialog(window,IDCANCEL); return TRUE; }
    if (id==352 || id==358) { enable(); return TRUE; }
    if (id!=IDOK) return FALSE;
    const auto choice = [&](int field) {
        const auto i = SendDlgItemMessageW(window,field,CB_GETCURSEL,0,0);
        return static_cast<int>(SendDlgItemMessageW(window,field,CB_GETITEMDATA,i,0));
    };
    auto p = form->policy;
    p.recording = checked(352);
    const auto pause = choice(353);
    if (!p.recording || pause == 1) p.pausedUntil = 0;
    else if (pause > 1) p.pausedUntil = std::time(nullptr) + 60*pause;
    p.detect = checked(358);
    p.minutes = choice(359);
    p.hide = checked(360);
    p.days = choice(364);
    const auto fail = [&](const wchar_t* message) {
        form->error = true;
        SetDlgItemTextW(window,366,message);
        return TRUE;
    };
    std::wstring names(8193,L'\0');
    names.resize(GetDlgItemTextW(window,355,names.data(),static_cast<int>(names.size())));
    if (!parseExclusions(names,p.excluded)) {
        SetFocus(GetDlgItem(window,355));
        return fail(L"请只填进程名，例如 notepad.exe，不填路径或通配符。");
    }
    const bool encrypt = form->canEncrypt && checked(365);
    if (encrypt != form->encrypted && MessageBoxW(window, encrypt ?
        L"正常退出后，Windows 会用当前用户的 EFS 证书加密主数据库。请先备份证书和私钥。重装系统或换机后，没有证书可能无法读取历史。\n\n不覆盖 Markdown 文件、临时日志或旧备份。确认继续？" :
        L"正常退出后将关闭主数据库文件的 EFS 加密。确认继续？",
        L"确认更改数据库加密",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)!=IDYES) return TRUE;
    if (!form->apply(p,encrypt)) return fail(L"保存失败，请检查数据目录是否可写。");
    EndDialog(window,IDOK);
    return TRUE;
}
} // namespace

bool editPrivacy(HWND owner, const PrivacyPolicy& initial, bool encryptionAvailable, bool encrypted,
                 const ApplyPrivacy& apply) {
    PrivacyForm form{initial,encryptionAvailable,encrypted,apply};
    return DialogBoxParamW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(350),owner,privacyProc,
                           reinterpret_cast<LPARAM>(&form))==IDOK;
}

struct GroupEdit { std::wstring& name; const std::wstring& parent; };

static void drawGroup(HWND form, HDC dc) {
    RECT area{};
    GetClientRect(form, &area);
    ui::fill(dc, area, brand::panel);
    HWND field = GetDlgItem(form, 303);
    if (!field) return;
    GetWindowRect(field, &area);
    MapWindowPoints(nullptr, form, reinterpret_cast<POINT*>(&area), 2);
    const auto u = [dpi = GetDpiForWindow(form)](int value) { return MulDiv(value, static_cast<int>(dpi), 96); };
    InflateRect(&area, u(10), u(8));
    const auto border = GetWindowTextLengthW(GetDlgItem(form, 304)) ? brand::danger :
                        field == GetFocus() ? brand::accentInk : brand::line;
    ui::rounded(dc, area, u(brand::fieldDiameter), brand::panel, border);
}

static INT_PTR CALLBACK groupProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        themeForm(window);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        const auto& form = *reinterpret_cast<GroupEdit*>(lp);
        const auto& name = form.name;
        if (!form.parent.empty()) {
            SetWindowTextW(window, L"添加子分类");
            SetDlgItemTextW(window, 302, (L"上级分组  " + form.parent).c_str());
        }
        if (!name.empty()) {
            SetWindowTextW(window, L"重命名分组");
            SetDlgItemTextW(window, 302, L"新名称（保留上级分组）");
            SetDlgItemTextW(window, 303, name.c_str());
        }
        SendDlgItemMessageW(window, 303, EM_SETLIMITTEXT, 256, 0);
        ui::accessibleName(GetDlgItem(window, 303), L"分组名称");
        for (int id : {IDOK, IDCANCEL}) SetWindowSubclass(GetDlgItem(window, id), ui::trackButton, id, 0);
        return TRUE;
    }
    if (msg == WM_PAINT || msg == WM_PRINTCLIENT) {
        PAINTSTRUCT paint{};
        const auto dc = msg == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(wp);
        if (dc) drawGroup(window, dc);
        if (msg == WM_PAINT) EndPaint(window, &paint);
        return TRUE;
    }
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg == WM_DRAWITEM) {
        drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp),
            reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0)), static_cast<int>(GetDpiForWindow(window)));
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLOREDIT) {
        auto dc = reinterpret_cast<HDC>(wp);
        SetBkColor(dc, brand::panel);
        SetDCBrushColor(dc, brand::panel);
        SetTextColor(dc, GetDlgCtrlID(reinterpret_cast<HWND>(lp)) == 304 ? brand::danger : brand::ink);
        return reinterpret_cast<INT_PTR>(GetStockObject(DC_BRUSH));
    }
    if (msg != WM_COMMAND) return FALSE;
    if (LOWORD(wp) == 303) {
        if (HIWORD(wp) == EN_CHANGE) SetDlgItemTextW(window, 304, L"");
        InvalidateRect(window, nullptr, FALSE);
        return TRUE;
    }
    if (LOWORD(wp) == IDCANCEL) { EndDialog(window, IDCANCEL); return TRUE; }
    if (LOWORD(wp) != IDOK) return FALSE;
    auto& form = *reinterpret_cast<GroupEdit*>(GetWindowLongPtrW(window, DWLP_USER));
    auto& name = form.name;
    auto value = textOf(GetDlgItem(window, 303));
    std::replace(value.begin(), value.end(), L'/', L'\\');
    const auto full = form.parent.empty() ? value : form.parent + L"\\" + value;
    if (value.empty() || !validGroup(full) || (!name.empty() && value.find(L'\\') != value.npos)) {
        const auto error = value.empty() ? L"请输入分组名称。" :
            full.size() > 256 ? L"含上级分组的名称不能超过 256 个字符。" :
            !name.empty() ? L"请输入有效的单个文件夹名称，不能包含 /。" :
            L"名称不能以点开头，也不能含非法字符或使用 assets。";
        SetDlgItemTextW(window, 304, error);
        InvalidateRect(window, nullptr, FALSE);
        NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, GetDlgItem(window, 304), OBJID_CLIENT, CHILDID_SELF);
        SetFocus(GetDlgItem(window, 303));
        return TRUE;
    }
    name = std::move(value);
    EndDialog(window, IDOK);
    return TRUE;
}

bool editGroup(HWND owner, std::wstring& name, const std::wstring& parent) {
    GroupEdit form{name, parent};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(301), owner,
                           groupProc, reinterpret_cast<LPARAM>(&form)) == IDOK;
}

namespace {
struct RecoveryForm {
    const std::vector<RecoveryItem>& all;
    std::vector<RecoveryItem>& chosen;
    bool& confirm;
};

void showRecoveryPage(HWND window, const RecoveryForm& form) {
    const auto page = static_cast<RecoveryKind>(SendDlgItemMessageW(window, 331, CB_GETCURSEL, 0, 0));
    const auto list = GetDlgItem(window, 333);
    SendMessageW(list, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list, LB_RESETCONTENT, 0, 0);
    HDC dc = GetDC(list);
    auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(list, WM_GETFONT, 0, 0)));
    LONG widest = 0;
    for (size_t i = 0; i < form.all.size(); ++i) {
        const auto& entry = form.all[i];
        if (entry.kind != page) continue;
        const auto when = static_cast<time_t>(entry.when);
        tm local{};
        wchar_t time[32]{};
        if (when > 0 && when <= 32535215999LL && !localtime_s(&local, &when))
            std::wcsftime(time, std::size(time), L"%m-%d %H:%M:%S", &local);
        auto value = std::wstring(time) + L"    " + entry.label;
        if (entry.kind == RecoveryKind::Removed) value += entry.hidden ? L"    已删除" : L"    已取消收藏";
        if (!entry.excerpt.empty()) value += L"    " + entry.excerpt;
        for (auto& ch : value) if (ch < 32) ch = L' ';
        const auto row = SendMessageW(list, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value.c_str()));
        if (row >= 0) SendMessageW(list, LB_SETITEMDATA, row, i);
        SIZE size{};
        if (GetTextExtentPoint32W(dc, value.c_str(), static_cast<int>(value.size()), &size))
            widest = (std::max)(size.cx, widest);
    }
    SelectObject(dc, old);
    ReleaseDC(list, dc);
    SendMessageW(list, LB_SETHORIZONTALEXTENT, widest + 20, 0);
    const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
    if (count > 0) SendMessageW(list, LB_SETSEL, TRUE, 0);
    SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(list, nullptr, TRUE);
    EnableWindow(GetDlgItem(window, IDOK), count > 0);
    EnableWindow(GetDlgItem(window, 335), count > 0);
    ShowWindow(GetDlgItem(window, 335), page == RecoveryKind::Missing ? SW_SHOWNA : SW_HIDE);
    SetDlgItemTextW(window, 332, (std::to_wstring(count) + L" 条   ·   按 Ctrl 或 Shift 多选").c_str());
    SetDlgItemTextW(window, IDOK, page == RecoveryKind::Missing ? L"补回文件" :
        page == RecoveryKind::Version ? L"恢复正文" : L"恢复所选");
    SetDlgItemTextW(window, 334, page == RecoveryKind::Missing ?
        L"这些文件同时消失，收藏仍受保护。可补回文件，或确认移除并转入回收站。若目录正在同步，请先等待。" :
        page == RecoveryKind::Version ? L"选中一条恢复正文。每条保留最近 3 版，最长 30 天，总计最多 64 MiB。恢复前会保存当前版本。" :
        L"保留 30 天。恢复原分组、置顶及仍空闲的快捷槽位。原文件名已被占用时不会覆盖。");
}

INT_PTR CALLBACK recoveryProc(HWND window, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INITDIALOG) {
        themeForm(window);
        SetWindowLongPtrW(window, DWLP_USER, lp);
        auto& form = *reinterpret_cast<RecoveryForm*>(lp);
        for (auto caption : {L"待确认", L"收藏回收站", L"正文历史版本"})
            SendDlgItemMessageW(window, 331, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(caption));
        ui::accessibleName(GetDlgItem(window, 331), L"恢复类型");
        ui::accessibleName(GetDlgItem(window, 333), L"可恢复的收藏");
        const auto first = form.all.empty() ? RecoveryKind::Removed : form.all.front().kind;
        SendDlgItemMessageW(window, 331, CB_SETCURSEL, static_cast<WPARAM>(first), 0);
        showRecoveryPage(window, form);
        return TRUE;
    }
    const auto state = reinterpret_cast<RecoveryForm*>(GetWindowLongPtrW(window, DWLP_USER));
    if (!state) return FALSE;
    if (msg == WM_DRAWITEM) {
        drawButton(*reinterpret_cast<DRAWITEMSTRUCT*>(lp),
            reinterpret_cast<HFONT>(SendMessageW(window, WM_GETFONT, 0, 0)), static_cast<int>(GetDpiForWindow(window)));
        return TRUE;
    }
    if (msg == WM_CTLCOLORDLG || msg == WM_CTLCOLORSTATIC || msg == WM_CTLCOLORLISTBOX) {
        const bool list = msg == WM_CTLCOLORLISTBOX;
        return reinterpret_cast<INT_PTR>(ui::textSurface(reinterpret_cast<HDC>(wp),
            list ? brand::ink : brand::muted, list ? brand::fieldSurface : brand::panel));
    }
    if (msg != WM_COMMAND) return FALSE;
    const auto id = LOWORD(wp);
    if (id == IDCANCEL) { EndDialog(window, IDCANCEL); return TRUE; }
    if (id == 331 && HIWORD(wp) == CBN_SELCHANGE) { showRecoveryPage(window, *state); return TRUE; }
    if (id != IDOK && id != 335) return FALSE;
    state->chosen.clear();
    const auto list = GetDlgItem(window, 333);
    const auto count = SendMessageW(list, LB_GETCOUNT, 0, 0);
    for (int i = 0; i < count; ++i) {
        if (SendMessageW(list, LB_GETSEL, i, 0) <= 0) continue;
        const auto index = static_cast<size_t>(SendMessageW(list, LB_GETITEMDATA, i, 0));
        if (index < state->all.size()) state->chosen.push_back(state->all[index]);
    }
    if (state->chosen.empty()) return TRUE;
    const auto kind = state->chosen.front().kind;
    if (kind == RecoveryKind::Version && state->chosen.size() != 1) {
        SetDlgItemTextW(window, 334, L"请只选中一个历史版本。");
        return TRUE;
    }
    state->confirm = id == 335;
    if (state->confirm && kind != RecoveryKind::Missing) return TRUE;
    if ((state->confirm || kind == RecoveryKind::Version) &&
        MessageBoxW(window, state->confirm ? L"确认将所选缺失文件对应的收藏转入回收站？" :
            L"用所选版本恢复正文？当前正文将保留在历史版本中。",
            L"收藏恢复", MB_YESNO | MB_DEFBUTTON2 | MB_ICONQUESTION) != IDYES) return TRUE;
    EndDialog(window, IDOK);
    return TRUE;
}
} // namespace

bool chooseRecovery(HWND owner, const std::vector<RecoveryItem>& items,
                    std::vector<RecoveryItem>& selected, bool& confirmMissing) {
    RecoveryForm form{items, selected, confirmMissing};
    return DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(330), owner,
                           recoveryProc, reinterpret_cast<LPARAM>(&form)) == IDOK;
}

bool recycleGroup(HWND owner, const std::filesystem::path& path) {
    if (path.empty()) return false;
    Microsoft::WRL::ComPtr<IFileOperation> op;
    Microsoft::WRL::ComPtr<IShellItem> item;
    BOOL aborted = TRUE;
    return SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&op))) &&
           SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
           SUCCEEDED(op->SetOwnerWindow(owner)) && SUCCEEDED(op->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_ALLOWUNDO)) &&
           SUCCEEDED(op->DeleteItem(item.Get(), nullptr)) && SUCCEEDED(op->PerformOperations()) &&
           SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted;
}

std::filesystem::path chooseLibraryFile(HWND owner, bool save, bool folder) {
    IFileDialog* rawDialog = nullptr;
    const auto& dialogClass = save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog;
    if (FAILED(CoCreateInstance(dialogClass, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&rawDialog)))) return {};
    const auto release = [](IUnknown* value) { value->Release(); };
    const std::unique_ptr<IFileDialog, decltype(release)> dialog(rawDialog, release);

    const COMDLG_FILTERSPEC saveFilter{L"CopiPop 素材备份 (*.copipop)", L"*.copipop"};
    const COMDLG_FILTERSPEC openFilter{L"剪贴板素材备份 (*.copipop, *.clipnest)", L"*.copipop;*.clipnest"};
    FILEOPENDIALOGOPTIONS options{};
    if (FAILED(dialog->GetOptions(&options)) ||
        FAILED(dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_NOCHANGEDIR | FOS_PATHMUSTEXIST |
                                  (folder ? FOS_PICKFOLDERS : save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST)))) return {};
    if (folder) dialog->SetTitle(L"选择收藏文件夹（将复制现有收藏，保留原目录）");
    else if (FAILED(dialog->SetFileTypes(1, save ? &saveFilter : &openFilter))) return {};
    if (save) {
        if (FAILED(dialog->SetDefaultExtension(L"copipop")) ||
            FAILED(dialog->SetFileName(L"CopiPop-Library.copipop"))) return {};
    }
    if (FAILED(dialog->Show(owner))) return {};
    IShellItem* rawItem = nullptr;
    if (FAILED(dialog->GetResult(&rawItem))) return {};
    const std::unique_ptr<IShellItem, decltype(release)> item(rawItem, release);
    PWSTR rawPath = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &rawPath))) return {};
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(rawPath, CoTaskMemFree);
    return std::filesystem::path(path.get());
}

}

#include "brand.h"
#include "dialog.h"

#include <shobjidl.h>
#include <array>
#include <memory>

namespace clipnest {
namespace {

constexpr wchar_t editorClass[] = L"ClipNest.Editor.1";
constexpr int saveId = 1;
constexpr int cancelId = 2;

struct Editor {
    Clip& clip;
    std::wstring& body;
    bool editable;
    bool create;
    bool accepted = false;
    HFONT font = nullptr;
    HWND window = nullptr;
    std::array<HWND, 5> fields{};
    HWND pinned = nullptr;
    int dpi = 96;
};

int unit(const Editor& editor, int value) { return MulDiv(value, editor.dpi, 96); }

std::wstring textOf(HWND window) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(window)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(window, text.data(), static_cast<int>(text.size()))));
    return text;
}

HWND control(Editor& editor, const wchar_t* cls, const wchar_t* text, DWORD style,
             int x, int y, int width, int height, int id = 0, DWORD ex = 0) {
    HWND result = CreateWindowExW(ex, cls, text, WS_CHILD | WS_VISIBLE | style,
        unit(editor, x), unit(editor, y), unit(editor, width), unit(editor, height),
        editor.window, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    SendMessageW(result, WM_SETFONT, reinterpret_cast<WPARAM>(editor.font), TRUE);
    return result;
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
    case WM_CREATE: {
        editor->font = CreateFontW(-unit(*editor, 15), 0, 0, 0, FW_NORMAL, FALSE, FALSE,
            FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH, L"Microsoft YaHei UI");
        const std::array<const wchar_t*, 4> labels{L"名称", L"分组", L"标签", L"缩写"};
        const std::array<const std::wstring*, 4> values{
            &editor->clip.title, &editor->clip.group, &editor->clip.tags, &editor->clip.keyword};
        for (int i = 0; i < 4; ++i) {
            control(*editor, L"STATIC", labels[i], 0, 18, 19 + i * 37, 65, 26);
            editor->fields[i] = control(*editor, L"EDIT", values[i]->c_str(), WS_TABSTOP | ES_AUTOHSCROLL,
                87, 14 + i * 37, 369, 27, 100 + i, WS_EX_CLIENTEDGE);
            SendMessageW(editor->fields[i], EM_SETLIMITTEXT, i == 2 ? 240 : (i == 3 ? 64 : 160), 0);
        }
        const wchar_t* label = editor->editable
            ? L"正文（模板可使用 {{date}} 和 {{time}}）"
            : L"正文预览";
        control(*editor, L"STATIC", label, 0, 18, 166, 440, 24);
        DWORD bodyFlags = WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN;
        if (!editor->editable) bodyFlags |= ES_READONLY;
        editor->fields[4] = control(*editor, L"EDIT", L"", bodyFlags,
            18, 193, 438, 130, 104, WS_EX_CLIENTEDGE);
        SendMessageW(editor->fields[4], EM_SETLIMITTEXT, 8 * 1024 * 1024, 0);
        SetWindowTextW(editor->fields[4], editor->body.c_str());
        editor->pinned = control(*editor, L"BUTTON", L"收藏此条", WS_TABSTOP | BS_AUTOCHECKBOX,
            18, 340, 130, 30, 105);
        SendMessageW(editor->pinned, BM_SETCHECK, editor->clip.pinned ? BST_CHECKED : BST_UNCHECKED, 0);
        control(*editor, L"BUTTON", L"保存", WS_TABSTOP | BS_DEFPUSHBUTTON, 266, 340, 89, 32, saveId);
        control(*editor, L"BUTTON", L"取消", WS_TABSTOP | BS_PUSHBUTTON, 367, 340, 89, 32, cancelId);
        return 0;
    }
    case DM_GETDEFID:
        return MAKELRESULT(saveId, DC_HASDEFID);
    case WM_ERASEBKGND: {
        const auto dc = reinterpret_cast<HDC>(wParam);
        RECT bounds{};
        GetClientRect(window, &bounds);
        SetDCBrushColor(dc, brand::background);
        FillRect(dc, &bounds, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        return TRUE;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        const auto dc = reinterpret_cast<HDC>(wParam);
        const auto control = reinterpret_cast<HWND>(lParam);
        const auto color = message == WM_CTLCOLOREDIT || control == editor->fields[4] ?
            brand::panel : brand::background;
        SetTextColor(dc, brand::ink);
        SetBkColor(dc, color);
        SetDCBrushColor(dc, color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == saveId) {
            auto body = editor->editable ? textOf(editor->fields[4]) : std::wstring{};
            if (editor->create && body.find_first_not_of(L" \t\r\n") == std::wstring::npos) {
                MessageBoxW(window, L"请输入短语正文。", L"CopiPop", MB_OK | MB_ICONINFORMATION);
                SetFocus(editor->fields[4]);
                return 0;
            }
            editor->clip.title = textOf(editor->fields[0]);
            editor->clip.group = textOf(editor->fields[1]);
            editor->clip.tags = textOf(editor->fields[2]);
            editor->clip.keyword = textOf(editor->fields[3]);
            editor->clip.pinned = SendMessageW(editor->pinned, BM_GETCHECK, 0, 0) == BST_CHECKED;
            if (editor->editable) editor->body = std::move(body);
            editor->accepted = true;
            DestroyWindow(window);
            return 0;
        }
        if (LOWORD(wParam) == cancelId) {
            DestroyWindow(window);
            return 0;
        }
        break;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        DeleteObject(editor->font);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

}

bool editClip(HWND owner, Clip& clip, std::wstring& body, bool editable, bool create) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpszClassName = editorClass;
    cls.lpfnWndProc = editorProc;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    Editor editor{clip, body, editable, create};
    editor.dpi = static_cast<int>(GetDpiForWindow(owner));
    RECT frame{0, 0, unit(editor, 476), unit(editor, 389)};
    constexpr DWORD style = WS_CAPTION | WS_SYSMENU | WS_POPUP;
    constexpr DWORD ex = WS_EX_DLGMODALFRAME | WS_EX_CONTROLPARENT;
    AdjustWindowRectExForDpi(&frame, style, FALSE, ex, editor.dpi);
    RECT parent{};
    GetWindowRect(owner, &parent);
    const int width = frame.right - frame.left;
    const int height = frame.bottom - frame.top;
    HWND window = CreateWindowExW(ex, editorClass, create ? L"新建短语" : L"编辑剪贴", style,
        parent.left + (parent.right - parent.left - width) / 2,
        parent.top + (parent.bottom - parent.top - height) / 2,
        width, height, owner, nullptr, instance, &editor);
    if (!window) return false;
    EnableWindow(owner, FALSE);
    ShowWindow(window, SW_SHOW);
    SetFocus(editor.fields[0]);
    MSG message{};
    int result = 1;
    while (IsWindow(window) && (result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (message.message == WM_KEYDOWN && message.wParam == VK_ESCAPE) {
            DestroyWindow(window);
            break;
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

std::filesystem::path chooseLibraryFile(HWND owner, bool save) {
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
                                  (save ? FOS_OVERWRITEPROMPT : FOS_FILEMUSTEXIST))) ||
        FAILED(dialog->SetFileTypes(1, save ? &saveFilter : &openFilter))) return {};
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

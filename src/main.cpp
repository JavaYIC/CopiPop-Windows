#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>

#include "brand.h"
#include "clipboard.h"
#include "dialog.h"
#include "store.h"
#include "update_install.h"
#include "update_network.h"
#include "version.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

namespace clipnest {
namespace {

using namespace brand;

// Share the singleton identity with builds published under the previous name.
constexpr wchar_t windowClass[] = L"ClipNest.Palette.1";
constexpr wchar_t instanceMutex[] = L"Local\\ClipNest.Palette.1";
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT revealMessage = WM_APP + 2;
constexpr UINT updateReadyMessage = WM_APP + 3;
constexpr UINT_PTR captureTimer = 1;
constexpr UINT_PTR pasteTimer = 2;
constexpr UINT_PTR updateCheckTimer = 3;
constexpr UINT_PTR updateApplyTimer = 4;
constexpr UINT updateCheckInterval = 30 * 60 * 1000;
constexpr int paletteHotkey = 1, queueHotkey = 2, pasteSlotHotkey = 10, saveSlotHotkey = 30;
constexpr wchar_t manualSource[] = L"手动创建";
constexpr int searchId = 101, typeId = 102, timeId = 103, sourceId = 104, navId = 105, listId = 106;
constexpr int newId = 201, moreId = 202, pasteId = 203, plainId = 204, editId = 205, pinId = 206;
constexpr int copyId = 207, joinId = 208, queueId = 209, eraseId = 210, exportId = 211,
              importId = 212, helpId = 213, exitId = 214, showId = 215,
              newestId = 216, oldestId = 217, titleSortId = 218, upgradeId = 221, bindId = 230, unbindId = 250;

struct FilterKind { const wchar_t* name; Kind kind; };
constexpr std::array<FilterKind, 7> kinds{{
    {L"文本", Kind::Text}, {L"链接", Kind::Link}, {L"图片", Kind::Image}, {L"文件", Kind::Files},
    {L"富文本", Kind::RichText}, {L"邮箱", Kind::Email}, {L"颜色", Kind::Color}
}};
constexpr std::array<int64_t, 4> timeRanges{0, 24 * 3600, 7 * 24 * 3600, 30 * 24 * 3600};

const wchar_t* kindName(Kind kind) {
    for (const auto& value : kinds) if (value.kind == kind) return value.name;
    return L"文本";
}

std::wstring controlText(HWND control) {
    std::wstring text(static_cast<size_t>(GetWindowTextLengthW(control)) + 1, L'\0');
    text.resize(static_cast<size_t>(GetWindowTextW(control, text.data(), static_cast<int>(text.size()))));
    return text;
}

std::wstring fold(std::wstring_view value) {
    std::wstring result(value);
    if (!result.empty()) CharLowerBuffW(result.data(), static_cast<DWORD>(result.size()));
    return result;
}

std::wstring trim(std::wstring value) {
    const auto start = value.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return {};
    return value.substr(start, value.find_last_not_of(L" \t\r\n") - start + 1);
}

std::wstring oneLine(std::wstring_view value, size_t limit = 175) {
    std::wstring result(value.substr(0, limit));
    for (auto& ch : result) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    return result;
}

bool containsTerms(std::wstring_view query, const Clip& clip) {
    if (query.empty()) return true;
    std::wstring content = fold(clip.title + L"\n" + clip.text + L"\n" + clip.source +
        L"\n" + clip.group + L"\n" + clip.tags + L"\n" + clip.keyword);
    auto start = query.find_first_not_of(L" \t");
    while (start != std::wstring_view::npos) {
        const auto end = query.find_first_of(L" \t", start);
        if (content.find(query.substr(start, end - start)) == std::wstring::npos) return false;
        start = end == std::wstring_view::npos ? end : query.find_first_not_of(L" \t", end);
    }
    return true;
}

std::wstring formatTime(int64_t copied, const wchar_t* pattern) {
    if (!copied) return {};
    const auto raw = static_cast<std::time_t>(copied);
    std::tm local{};
    if (localtime_s(&local, &raw)) return {};
    wchar_t output[48]{};
    return std::wcsftime(output, std::size(output), pattern, &local) ? output : L"";
}

std::wstring expandSnippet(std::wstring text) {
    const auto now = std::time(nullptr);
    const std::pair<std::wstring_view, std::wstring> fields[]{
        {L"{{date}}", formatTime(now, L"%Y-%m-%d")},
        {L"{{time}}", formatTime(now, L"%H:%M")}
    };
    for (const auto& [key, value] : fields) {
        size_t position = 0;
        while ((position = text.find(key, position)) != std::wstring::npos) {
            text.replace(position, key.size(), value);
            position += value.size();
        }
    }
    return text;
}

HWND externalTarget(HWND candidate, HWND main) {
    if (!candidate || candidate == main || GetAncestor(candidate, GA_ROOTOWNER) == main ||
        candidate == GetShellWindow()) return nullptr;
    const HWND root = GetAncestor(candidate, GA_ROOT);
    if (!root || root == main) return nullptr;
    wchar_t type[80]{};
    GetClassNameW(root, type, static_cast<int>(std::size(type)));
    for (const auto* shell : {L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"NotifyIconOverflowWindow",
                              L"WorkerW", L"Progman"}) {
        if (std::wstring_view(type) == shell) return nullptr;
    }
    return root;
}

HWND outsideWindow(HWND main) {
    return externalTarget(GetForegroundWindow(), main);
}

void fill(HDC dc, const RECT& area, COLORREF color) {
    const auto brush = GetSysColorBrush(COLOR_WINDOW);
    SetDCBrushColor(dc, color);
    const auto dcBrush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
    FillRect(dc, &area, dcBrush ? dcBrush : brush);
}

void drawText(HDC dc, HFONT font, COLORREF color, std::wstring_view text, RECT area,
              UINT flags = DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX) {
    const auto old = SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.data(), static_cast<int>(text.size()), &area, flags);
    SelectObject(dc, old);
}

struct UpdateWork {
    std::mutex mutex;
    std::optional<UpdateRelease> release;
    std::filesystem::path file;

    ~UpdateWork() {
        if (!file.empty()) {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
        }
    }
};

enum class UpdateTask { Idle, Check, Download };

class App {
public:
    explicit App(std::filesystem::path folder) : store_(std::move(folder)) {}
    bool open() { return store_.open(); }
    HWND create(HINSTANCE instance);
    bool handleKey(const MSG& message);
    void show(bool focusSearch, bool reset);

private:
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT process(UINT message, WPARAM wParam, LPARAM lParam);
    int u(int px) const { return MulDiv(px, dpi_, 96); }
    HWND child(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int id = 0);
    void initialize();
    void fonts();
    void layout();
    void draw();
    bool drawItem(const DRAWITEMSTRUCT& draw);
    void notifyTray(bool add);
    void status(std::wstring value);
    void rebuildCollections();
    void rebuildList(uint64_t select = 0);
    void preview();
    const Clip* find(uint64_t id) const;
    uint64_t current() const;
    std::vector<uint64_t> selectedIds() const;
    void navigate(int delta);
    void capture();
    void doCommand(int command);
    void actions(HWND anchor, bool forSelection, bool tray = false);
    void edit(bool create);
    void pasteSelection(bool plain, bool merge);
    void publish(Payload payload, HWND target, bool copyOnly);
    bool payloadFor(uint64_t id, bool plain, Payload& payload) const;
    void finishPaste();
    void bindCurrent(unsigned slot);
    void pasteSlot(unsigned slot);
    void pasteQueue();
    void report(bool ok, const wchar_t* success, const wchar_t* failure);
    void checkUpdates();
    void downloadUpgrade();
    void handleUpdateResult();

    Store store_;
    HWND window_ = nullptr;
    HWND search_ = nullptr, type_ = nullptr, time_ = nullptr, source_ = nullptr;
    HWND nav_ = nullptr, list_ = nullptr, body_ = nullptr, count_ = nullptr;
    HWND add_ = nullptr, more_ = nullptr, paste_ = nullptr, plain_ = nullptr, edit_ = nullptr, pin_ = nullptr;
    HWND upgrade_ = nullptr;
    HWND previous_ = nullptr;
    HFONT font_ = nullptr, strong_ = nullptr, small_ = nullptr, title_ = nullptr;
    HICON icon_ = nullptr;
    HBITMAP image_ = nullptr;
    uint64_t imageId_ = 0;
    int imageWidth_ = 0, imageHeight_ = 0;
    UINT taskbarCreated_ = 0;
    NOTIFYICONDATAW tray_{};
    RECT listBox_{}, previewBox_{}, imageBox_{};
    int dpi_ = 96;
    int topOfContent_ = 130;
    bool busy_ = false, closing_ = false, listen_ = false, hotkeysHealthy_ = true, contentDirty_ = false;
    int captureAttempts_ = 0;
    int sort_ = newestId;
    std::wstring status_;
    std::wstring previewTitle_, previewDetails_;
    std::vector<std::wstring> navNames_, sources_;
    std::vector<uint64_t> visible_, queue_;
    size_t queuePosition_ = 0;
    struct PendingPaste { Payload payload; HWND target; ULONGLONG deadline; };
    std::optional<PendingPaste> pending_;
    UpdateTask updateTask_ = UpdateTask::Idle;
    std::optional<UpdateRelease> availableUpdate_;
    std::shared_ptr<UpdateWork> updateWork_ = std::make_shared<UpdateWork>();
};

LRESULT CALLBACK App::windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        auto* app = static_cast<App*>(create->lpCreateParams);
        app->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
    }
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return app ? app->process(message, wParam, lParam) : DefWindowProcW(window, message, wParam, lParam);
}

HWND App::create(HINSTANCE instance) {
    WNDCLASSEXW cls{sizeof(cls)};
    cls.hInstance = instance;
    cls.lpszClassName = windowClass;
    cls.lpfnWndProc = windowProc;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    cls.hIconSm = cls.hIcon;
    if (!RegisterClassExW(&cls)) return nullptr;
    previous_ = outsideWindow(nullptr);
    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const UINT dpi = GetDpiForSystem();
    auto work = MONITORINFO{sizeof(MONITORINFO)};
    POINT cursor{};
    GetCursorPos(&cursor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &work);
    const int width = (std::min)(MulDiv(1000, dpi, 96), static_cast<int>(work.rcWork.right - work.rcWork.left));
    const int height = (std::min)(MulDiv(632, dpi, 96), static_cast<int>(work.rcWork.bottom - work.rcWork.top));
    return CreateWindowExW(WS_EX_CONTROLPARENT, windowClass, L"CopiPop", style,
        work.rcWork.left + (work.rcWork.right - work.rcWork.left - width) / 2,
        work.rcWork.top + (work.rcWork.bottom - work.rcWork.top - height) / 2,
        width, height, nullptr, nullptr, instance, this);
}

HWND App::child(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int id) {
    return CreateWindowExW(ex, cls, title, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
}

void App::initialize() {
    dpi_ = static_cast<int>(GetDpiForWindow(window_));
    const auto instance = GetModuleHandleW(nullptr);
    icon_ = LoadIconW(instance, MAKEINTRESOURCEW(101));
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    search_ = child(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, searchId);
    SendMessageW(search_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索内容、标签或短语缩写"));
    SendMessageW(search_, EM_SETLIMITTEXT, 256, 0);
    type_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, typeId);
    time_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, timeId);
    source_ = child(0, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST, sourceId);
    nav_ = child(0, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | LBS_NOINTEGRALHEIGHT, navId);
    list_ = child(0, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | LBS_EXTENDEDSEL | LBS_NOINTEGRALHEIGHT, listId);
    body_ = child(0, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL);
    count_ = child(0, L"STATIC", L"", SS_LEFTNOWORDWRAP);
    add_ = child(0, L"BUTTON", L"+ 新建短语", WS_TABSTOP | BS_OWNERDRAW, newId);
    more_ = child(0, L"BUTTON", L"更多", WS_TABSTOP | BS_OWNERDRAW, moreId);
    upgrade_ = child(0, L"BUTTON", L"升级并重启", WS_TABSTOP | BS_OWNERDRAW, upgradeId);
    ShowWindow(upgrade_, SW_HIDE);
    paste_ = child(0, L"BUTTON", L"粘贴", WS_TABSTOP | BS_OWNERDRAW, pasteId);
    plain_ = child(0, L"BUTTON", L"纯文本", WS_TABSTOP | BS_OWNERDRAW, plainId);
    edit_ = child(0, L"BUTTON", L"编辑", WS_TABSTOP | BS_OWNERDRAW, editId);
    pin_ = child(0, L"BUTTON", L"收藏", WS_TABSTOP | BS_OWNERDRAW, pinId);
    SendMessageW(type_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"全部类型"));
    for (const auto& value : kinds) SendMessageW(type_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value.name));
    for (const auto* value : {L"全部时间", L"近 24 小时", L"近 7 天", L"近 30 天"}) {
        SendMessageW(time_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(value));
    }
    SendMessageW(type_, CB_SETCURSEL, 0, 0);
    SendMessageW(time_, CB_SETCURSEL, 0, 0);
    fonts();
    rebuildCollections();
    rebuildList();
    listen_ = AddClipboardFormatListener(window_) != FALSE;

    constexpr UINT common = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
    hotkeysHealthy_ = RegisterHotKey(window_, paletteHotkey, common, 'V') != FALSE;
    hotkeysHealthy_ &= RegisterHotKey(window_, queueHotkey, common, 'B') != FALSE;
    for (int slot = 1; slot <= 9; ++slot) {
        hotkeysHealthy_ &= RegisterHotKey(window_, pasteSlotHotkey + slot, common | MOD_SHIFT, '0' + slot) != FALSE;
        hotkeysHealthy_ &= RegisterHotKey(window_, saveSlotHotkey + slot, common | MOD_SHIFT, VK_F1 + slot - 1) != FALSE;
    }
    if (!listen_) status(L"未能开启剪贴板监听。");
    else if (!hotkeysHealthy_) status(L"部分全局快捷键已被其他软件占用，可以从托盘打开。");
    notifyTray(true);
    SetTimer(window_, updateCheckTimer, 1500, nullptr);
}

void App::fonts() {
    const auto oldFont = font_, oldStrong = strong_, oldSmall = small_, oldTitle = title_;
    const auto createFont = [this](int size, int weight) {
        return CreateFontW(-u(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    };
    font_ = createFont(14, FW_NORMAL);
    strong_ = createFont(14, FW_SEMIBOLD);
    small_ = createFont(12, FW_NORMAL);
    title_ = createFont(25, FW_BOLD);
    for (HWND control : {search_, type_, time_, source_, nav_, list_, body_, count_, add_, more_, upgrade_, paste_, plain_, edit_, pin_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(control == count_ ? small_ : font_), TRUE);
    SendMessageW(search_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(u(9), u(8)));
    SendMessageW(body_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(u(2), u(8)));
    SendMessageW(nav_, LB_SETITEMHEIGHT, 0, u(34));
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, u(61));
    for (auto old : {oldFont, oldStrong, oldSmall, oldTitle}) if (old) DeleteObject(old);
}

void App::layout() {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int w = bounds.right, h = bounds.bottom;
    const int padding = u(20), left = u(166), gap = u(13);
    const int right = w - padding, contentLeft = padding + left + gap;
    const int toolbar = u(69);
    const auto move = [](HWND control, int x, int y, int width, int height) {
        MoveWindow(control, x, y, (std::max)(1, width), (std::max)(1, height), TRUE);
    };
    move(more_, right - u(66), u(21), u(66), u(31));
    move(add_, right - u(177), u(21), u(102), u(31));
    move(upgrade_, right - u(301), u(21), u(115), u(31));
    int sourceWidth = u(133);
    int typeWidth = u(108);
    int timeWidth = u(107);
    move(source_, right - sourceWidth, toolbar, sourceWidth, u(310));
    move(time_, right - sourceWidth - gap - timeWidth, toolbar, timeWidth, u(160));
    const int typeX = right - sourceWidth - timeWidth - typeWidth - 2 * gap;
    move(type_, typeX, toolbar, typeWidth, u(250));
    move(search_, contentLeft, toolbar, typeX - contentLeft - gap, u(29));
    const int top = u(topOfContent_), bottom = h - u(54);
    const int previewWidth = (std::max)(u(241), (right - contentLeft) * 42 / 100);
    listBox_ = RECT{contentLeft, top, right - previewWidth - gap, bottom};
    previewBox_ = RECT{listBox_.right + gap, top, right, bottom};
    imageBox_ = RECT{previewBox_.left + u(13), top + u(66), right - u(13), bottom - u(14)};
    move(nav_, padding + u(5), top + u(6), left - u(10), bottom - top - u(15));
    move(list_, listBox_.left + 1, listBox_.top + 1, listBox_.right - listBox_.left - 2, bottom - top - 2);
    move(body_, imageBox_.left, imageBox_.top, imageBox_.right - imageBox_.left,
         imageBox_.bottom - imageBox_.top);
    move(count_, padding, bottom + u(16), (std::max)(u(150), right - padding - u(341)), u(22));
    move(pin_, right - u(66), bottom + u(10), u(66), u(31));
    move(edit_, right - u(140), bottom + u(10), u(66), u(31));
    move(plain_, right - u(228), bottom + u(10), u(80), u(31));
    move(paste_, right - u(320), bottom + u(10), u(84), u(31));
    InvalidateRect(window_, nullptr, TRUE);
}

void App::draw() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window_, &paint);
    RECT bounds{};
    GetClientRect(window_, &bounds);
    fill(dc, bounds, background);
    SetBkMode(dc, TRANSPARENT);
    DrawIconEx(dc, u(20), u(13), icon_, u(44), u(44), 0, nullptr, DI_NORMAL);
    drawText(dc, title_, ink, L"CopiPop", RECT{u(74), u(11), u(217), u(56)});
    drawText(dc, small_, muted, std::wstring(L"剪贴板  /  ") + versionLabel, RECT{u(219), u(24), u(341), u(50)});
    fill(dc, RECT{u(20), u(60), bounds.right - u(20), u(61)}, line);
    drawText(dc, strong_, ink, L"资料夹", RECT{u(23), u(106), u(187), u(129)});
    drawText(dc, strong_, ink, L"剪贴记录", RECT{listBox_.left, u(106), listBox_.right, u(129)});
    drawText(dc, strong_, ink, L"预览", RECT{previewBox_.left, u(106), previewBox_.right, u(129)});
    fill(dc, RECT{u(20), listBox_.top, u(186), listBox_.bottom}, sidebar);
    fill(dc, listBox_, panel);
    fill(dc, previewBox_, panel);
    if (visible_.empty()) {
        RECT textArea = listBox_;
        textArea.left += u(17);
        textArea.right -= u(12);
        textArea.bottom = textArea.top + u(64);
        const auto help = store_.items().empty() ? L"复制一段文字或图片，历史会显示在这里。" : L"没有符合条件的剪贴。";
        drawText(dc, font_, muted, help, textArea, DT_WORDBREAK | DT_NOPREFIX);
    }
    if (!previewTitle_.empty()) {
        drawText(dc, strong_, ink, previewTitle_, RECT{imageBox_.left, previewBox_.top + u(10), imageBox_.right,
                                                     previewBox_.top + u(37)});
        drawText(dc, small_, muted, previewDetails_, RECT{imageBox_.left, previewBox_.top + u(36), imageBox_.right,
                                                        previewBox_.top + u(58)});
        fill(dc, RECT{imageBox_.left, previewBox_.top + u(59), imageBox_.right, previewBox_.top + u(60)}, line);
    }
    if (image_) {
        BITMAP bitmap{};
        if (GetObjectW(image_, sizeof(bitmap), &bitmap) == sizeof(bitmap)) {
            HDC source = CreateCompatibleDC(dc);
            if (source) {
                auto original = SelectObject(source, image_);
                BitBlt(dc, imageBox_.left + ((imageBox_.right - imageBox_.left) - bitmap.bmWidth) / 2,
                       imageBox_.top, bitmap.bmWidth, bitmap.bmHeight, source, 0, 0, SRCCOPY);
                SelectObject(source, original);
                DeleteDC(source);
            }
        }
    }
    EndPaint(window_, &paint);
}

bool App::drawItem(const DRAWITEMSTRUCT& item) {
    HDC dc = item.hDC;
    RECT r = item.rcItem;
    if (item.CtlType == ODT_BUTTON) {
        const bool primary = item.CtlID == pasteId;
        const bool upgrade = item.CtlID == upgradeId;
        const bool disabled = (item.itemState & ODS_DISABLED) != 0;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const auto color = upgrade ? (pressed ? apricotPressed : apricot) :
            (primary ? (pressed ? ink : accent) : (pressed ? selected : panel));
        fill(dc, r, disabled ? sidebar : color);
        if (!primary && !upgrade && !disabled) {
            SetDCBrushColor(dc, line);
            FrameRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        }
        drawText(dc, strong_, disabled ? muted : (primary ? panel : ink), controlText(item.hwndItem), r,
                 DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    } else if (item.CtlID == navId) {
        bool highlighted = (item.itemState & ODS_SELECTED) != 0;
        fill(dc, r, highlighted ? selected : sidebar);
        if (item.itemID < navNames_.size()) {
            if (highlighted) fill(dc, RECT{r.left + u(1), r.top + u(6), r.left + u(4), r.bottom - u(6)}, accent);
            r.left += u(12);
            r.right -= u(7);
            drawText(dc, highlighted ? strong_ : font_, highlighted ? ink : muted, navNames_[item.itemID], r);
        }
    } else if (item.CtlID == listId) {
        const bool highlighted = (item.itemState & ODS_SELECTED) != 0;
        fill(dc, r, highlighted ? selected : panel);
        if (item.itemID < visible_.size()) {
            const auto* clip = find(visible_[item.itemID]);
            if (clip) {
                const int right = r.right - u(11);
                drawText(dc, strong_, ink, clip->title,
                         RECT{r.left + u(12), r.top + u(7), right - (clip->pinned ? u(32) : 0), r.top + u(32)});
                if (clip->pinned) {
                    drawText(dc, small_, accent, L"收藏", RECT{right - u(26), r.top + u(7), right, r.top + u(32)});
                }
                std::wstring details = kindName(clip->kind);
                if (!clip->source.empty()) details += L"   ·   " + clip->source;
                if (clip->copied) details += L"   ·   " + formatTime(clip->copied, L"%m-%d %H:%M");
                if (!clip->keyword.empty()) details += L"   ·   " + clip->keyword;
                drawText(dc, small_, muted, details, RECT{r.left + u(12), r.top + u(32), right, r.bottom - u(7)});
            }
        }
        fill(dc, RECT{r.left, r.bottom - 1, r.right, r.bottom}, line);
    } else {
        return false;
    }
    if (item.itemState & ODS_FOCUS) {
        r = item.rcItem;
        InflateRect(&r, -2, -2);
        DrawFocusRect(dc, &r);
    }
    return true;
}

void App::notifyTray(bool add) {
    if (!add) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        return;
    }
    tray_ = {};
    tray_.cbSize = sizeof(tray_);
    tray_.hWnd = window_;
    tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray_.uCallbackMessage = trayMessage;
    tray_.hIcon = icon_;
    wcscpy_s(tray_.szTip, L"CopiPop · Ctrl+Alt+V");
    Shell_NotifyIconW(NIM_ADD, &tray_);
}

void App::status(std::wstring value) {
    status_ = std::move(value);
    std::wstring text = std::to_wstring(visible_.size()) + L" 条";
    if (!status_.empty()) text += L"   ·   " + status_;
    SetWindowTextW(count_, text.c_str());
}

const Clip* App::find(uint64_t id) const {
    const auto& items = store_.items();
    const auto it = std::find_if(items.begin(), items.end(), [id](const Clip& item) { return item.id == id; });
    return it == items.end() ? nullptr : &*it;
}

uint64_t App::current() const {
    auto index = SendMessageW(list_, LB_GETCARETINDEX, 0, 0);
    if (index >= 0 && SendMessageW(list_, LB_GETSEL, index, 0) <= 0) {
        int first = -1;
        if (SendMessageW(list_, LB_GETSELITEMS, 1, reinterpret_cast<LPARAM>(&first)) > 0) index = first;
    }
    return index >= 0 && static_cast<size_t>(index) < visible_.size() ? visible_[static_cast<size_t>(index)] : 0;
}

std::vector<uint64_t> App::selectedIds() const {
    const auto count = SendMessageW(list_, LB_GETSELCOUNT, 0, 0);
    if (count <= 0) {
        const auto id = current();
        return id ? std::vector<uint64_t>{id} : std::vector<uint64_t>{};
    }
    std::vector<int> indices(static_cast<size_t>(count));
    const auto read = SendMessageW(list_, LB_GETSELITEMS, count, reinterpret_cast<LPARAM>(indices.data()));
    std::vector<uint64_t> ids;
    for (LRESULT i = 0; i < read; ++i) {
        const auto index = static_cast<size_t>(indices[static_cast<size_t>(i)]);
        if (index < visible_.size()) ids.push_back(visible_[index]);
    }
    return ids;
}

void App::rebuildCollections() {
    auto navIndex = SendMessageW(nav_, LB_GETCURSEL, 0, 0);
    auto group = navIndex >= 2 && static_cast<size_t>(navIndex) < navNames_.size() ? navNames_[navIndex] : L"";
    auto sourceIndex = SendMessageW(source_, CB_GETCURSEL, 0, 0);
    auto sourceText = sourceIndex > 0 && static_cast<size_t>(sourceIndex) < sources_.size() ? sources_[sourceIndex] : L"";
    std::set<std::wstring> groups, sourceNames;
    for (const auto& item : store_.items()) {
        if (!item.group.empty()) groups.insert(item.group);
        if (!item.source.empty()) sourceNames.insert(item.source);
    }
    std::vector<std::wstring> nav{L"历史记录", L"我的收藏"};
    nav.insert(nav.end(), groups.begin(), groups.end());
    std::vector<std::wstring> sources{L"全部来源"};
    sources.insert(sources.end(), sourceNames.begin(), sourceNames.end());
    if (navNames_ != nav) {
        navNames_ = std::move(nav);
        SendMessageW(nav_, LB_RESETCONTENT, 0, 0);
        for (const auto& name : navNames_) SendMessageW(nav_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        const auto found = std::find(navNames_.begin() + 2, navNames_.end(), group);
        SendMessageW(nav_, LB_SETCURSEL, navIndex == 1 ? 1 :
                     (found != navNames_.end() ? found - navNames_.begin() : 0), 0);
    }
    if (sources_ != sources) {
        sources_ = std::move(sources);
        SendMessageW(source_, CB_RESETCONTENT, 0, 0);
        for (const auto& name : sources_) SendMessageW(source_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(name.c_str()));
        const auto found = std::find(sources_.begin() + 1, sources_.end(), sourceText);
        SendMessageW(source_, CB_SETCURSEL, found != sources_.end() ? found - sources_.begin() : 0, 0);
    }
}

void App::rebuildList(uint64_t focus) {
    const auto original = selectedIds();
    if (!focus) focus = current();
    const auto query = fold(trim(controlText(search_)));
    const auto nav = SendMessageW(nav_, LB_GETCURSEL, 0, 0);
    const auto kind = SendMessageW(type_, CB_GETCURSEL, 0, 0);
    const auto age = SendMessageW(time_, CB_GETCURSEL, 0, 0);
    const auto source = SendMessageW(source_, CB_GETCURSEL, 0, 0);
    const auto now = std::time(nullptr);
    const int64_t threshold = age > 0 && static_cast<size_t>(age) < timeRanges.size() ? now - timeRanges[age] : 0;
    std::vector<const Clip*> matches;
    for (const auto& item : store_.items()) {
        if ((nav == 1 && !item.pinned) ||
            (nav >= 2 && static_cast<size_t>(nav) < navNames_.size() && item.group != navNames_[nav]) ||
            (kind > 0 && static_cast<size_t>(kind) <= kinds.size() && item.kind != kinds[kind - 1].kind) ||
            (source > 0 && static_cast<size_t>(source) < sources_.size() && item.source != sources_[source]) ||
            (threshold && item.copied < threshold) || !containsTerms(query, item)) continue;
        matches.push_back(&item);
    }
    if (sort_ == oldestId) {
        std::reverse(matches.begin(), matches.end());
    } else if (sort_ == titleSortId) {
        std::stable_sort(matches.begin(), matches.end(), [](const Clip* left, const Clip* right) {
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS,
                left->title.c_str(), -1, right->title.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
        });
    }
    SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    SendMessageW(list_, LB_RESETCONTENT, 0, 0);
    visible_.clear();
    for (const auto* item : matches) {
        const auto index = SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item->title.c_str()));
        if (index < 0) break;
        visible_.push_back(item->id);
        if (std::find(original.begin(), original.end(), item->id) != original.end()) SendMessageW(list_, LB_SETSEL, TRUE, index);
    }
    if (!visible_.empty()) {
        const auto focused = std::find(visible_.begin(), visible_.end(), focus);
        const auto index = focused == visible_.end() ? 0 : focused - visible_.begin();
        SendMessageW(list_, LB_SETCARETINDEX, index, FALSE);
        if (SendMessageW(list_, LB_GETSELCOUNT, 0, 0) <= 0) SendMessageW(list_, LB_SETSEL, TRUE, index);
    }
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    ShowWindow(list_, visible_.empty() ? SW_HIDE : SW_SHOWNA);
    InvalidateRect(list_, nullptr, TRUE);
    InvalidateRect(window_, &listBox_, TRUE);
    status(status_);
    preview();
}

void App::preview() {
    const Clip* clip = find(current());
    const auto ids = selectedIds();
    const bool have = clip != nullptr;
    EnableWindow(paste_, have);
    EnableWindow(plain_, have && (ids.size() > 1 || (clip->kind != Kind::Image && clip->kind != Kind::Files)));
    EnableWindow(edit_, have && ids.size() == 1);
    EnableWindow(pin_, have && ids.size() == 1);
    SetWindowTextW(pin_, have && clip->pinned ? L"取消收藏" : L"收藏");
    const auto imageId = clip && ids.size() == 1 && clip->kind == Kind::Image ? clip->id : 0;
    const int imageWidth = imageBox_.right - imageBox_.left;
    const int imageHeight = imageBox_.bottom - imageBox_.top;
    if (imageId != imageId_ || imageWidth != imageWidth_ || imageHeight != imageHeight_) {
        if (image_) DeleteObject(std::exchange(image_, nullptr));
        imageId_ = imageId;
        imageWidth_ = imageWidth;
        imageHeight_ = imageHeight;
        Payload payload;
        if (imageId && imageWidth > 0 && imageHeight > 0 && store_.load(imageId, payload))
            image_ = makeImagePreview(payload, imageWidth, imageHeight);
    }
    previewTitle_.clear();
    previewDetails_.clear();
    std::wstring text;
    if (clip && ids.size() <= 1) {
        previewTitle_ = clip->title;
        previewDetails_ = kindName(clip->kind);
        if (!clip->source.empty()) previewDetails_ += L"  ·  " + clip->source;
        if (clip->copied) previewDetails_ += L"  ·  " + formatTime(clip->copied, L"%Y-%m-%d %H:%M");
        text = clip->text;
        if (!clip->group.empty()) text += L"\r\n\r\n分组  " + clip->group;
        if (!clip->tags.empty()) text += L"\r\n标签  " + clip->tags;
        if (!clip->keyword.empty()) text += L"\r\n缩写  " + clip->keyword;
    } else if (ids.size() > 1) {
        previewTitle_ = L"已选中 " + std::to_wstring(ids.size()) + L" 条";
        previewDetails_ = L"可合并成一段，或加入顺序粘贴队列";
        for (const auto id : ids) {
            if (const auto* entry = find(id)) text += oneLine(entry->title) + L"\r\n";
        }
    } else {
        previewTitle_ = L"选中一条记录";
    }
    SetWindowTextW(body_, text.c_str());
    ShowWindow(body_, image_ ? SW_HIDE : SW_SHOWNA);
    InvalidateRect(window_, &previewBox_, TRUE);
}

void App::navigate(int delta) {
    if (visible_.empty()) return;
    const auto old = SendMessageW(list_, LB_GETCARETINDEX, 0, 0);
    const auto index = std::clamp(static_cast<int>(old) + delta, 0, static_cast<int>(visible_.size()) - 1);
    SendMessageW(list_, LB_SETSEL, FALSE, -1);
    SendMessageW(list_, LB_SETCARETINDEX, index, FALSE);
    SendMessageW(list_, LB_SETSEL, TRUE, index);
    preview();
}

void App::report(bool ok, const wchar_t* success, const wchar_t* failure) {
    status(ok ? success : failure);
}

void App::checkUpdates() {
    if (updateTask_ != UpdateTask::Idle) return;
    updateTask_ = UpdateTask::Check;
    try {
        std::thread([work = updateWork_, window = window_] {
            try {
                auto release = checkForUpdate(versionText);
                const std::lock_guard<std::mutex> lock(work->mutex);
                work->release = std::move(release);
            } catch (...) {
                // Keep the clipboard utility usable when network or parsing fails.
            }
            PostMessageW(window, updateReadyMessage, 0, 0);
        }).detach();
    } catch (const std::system_error&) {
        updateTask_ = UpdateTask::Idle;
    }
}

void App::downloadUpgrade() {
    if (!availableUpdate_ || updateTask_ != UpdateTask::Idle) return;
    updateTask_ = UpdateTask::Download;
    EnableWindow(upgrade_, FALSE);
    SetWindowTextW(upgrade_, L"正在下载…");
    status(L"正在下载更新，完成后会重新启动。");
    try {
        std::thread([work = updateWork_, window = window_, release = *availableUpdate_] {
            try {
                auto file = downloadUpdate(release);
                const std::lock_guard<std::mutex> lock(work->mutex);
                work->file = std::move(file);
            } catch (...) {
                // An empty result is treated as a failed download.
            }
            PostMessageW(window, updateReadyMessage, 0, 0);
        }).detach();
    } catch (const std::system_error&) {
        handleUpdateResult();
    }
}

void App::handleUpdateResult() {
    if (updateTask_ == UpdateTask::Check) {
        {
            const std::lock_guard<std::mutex> lock(updateWork_->mutex);
            availableUpdate_ = std::exchange(updateWork_->release, {});
        }
        updateTask_ = UpdateTask::Idle;
        ShowWindow(upgrade_, availableUpdate_ ? SW_SHOWNA : SW_HIDE);
        if (availableUpdate_) status(L"发现新版本 " + availableUpdate_->version + L"。");
        return;
    }
    if (updateTask_ != UpdateTask::Download) return;
    if (busy_) {
        SetTimer(window_, updateApplyTimer, 250, nullptr);
        return;
    }
    KillTimer(window_, updateApplyTimer);
    std::filesystem::path file;
    {
        const std::lock_guard<std::mutex> lock(updateWork_->mutex);
        file = std::exchange(updateWork_->file, {});
    }
    if (!file.empty() && launchUpdateInstaller(file, *availableUpdate_)) {
        DestroyWindow(window_);
        return;
    }
    if (!file.empty()) {
        std::error_code ignored;
        std::filesystem::remove(file, ignored);
    }
    updateTask_ = UpdateTask::Idle;
    EnableWindow(upgrade_, TRUE);
    SetWindowTextW(upgrade_, L"升级并重启");
    status(L"更新失败。请检查网络和程序目录的写入权限后重试。");
}

void App::capture() {
    KillTimer(window_, captureTimer);
    Clip clip;
    Payload payload;
    switch (readClipboard(window_, clip, payload)) {
    case CaptureResult::Busy:
        if (++captureAttempts_ < 12) SetTimer(window_, captureTimer, 35, nullptr);
        break;
    case CaptureResult::Ignored:
        break;
    case CaptureResult::Captured:
        if (store_.capture(std::move(clip), std::move(payload))) {
            if (IsWindowVisible(window_)) {
                rebuildCollections();
                rebuildList();
            } else {
                contentDirty_ = true;
            }
        } else {
            status(L"剪贴记录保存失败，可能已达到本机容量上限。");
        }
        break;
    }
}

void App::edit(bool create) {
    Clip item;
    std::wstring body;
    bool editable = true;
    if (create) {
        item.pinned = true;
        item.copied = std::time(nullptr);
        item.source = manualSource;
        const auto group = SendMessageW(nav_, LB_GETCURSEL, 0, 0);
        if (group >= 2 && static_cast<size_t>(group) < navNames_.size()) item.group = navNames_[group];
    } else {
        const auto* entry = find(current());
        if (!entry || selectedIds().size() != 1) return;
        item = *entry;
        editable = item.kind != Kind::Image && item.kind != Kind::Files && item.kind != Kind::RichText;
        if (editable) {
            Payload payload;
            if (!store_.load(item.id, payload)) {
                status(L"无法读取剪贴正文。");
                return;
            }
            body = plainText(payload);
        } else {
            body = item.text;
        }
    }

    const auto originalBody = body;
    busy_ = true;
    const bool accepted = editClip(window_, item, body, editable, create);
    busy_ = false;
    if (!accepted) return;
    item.title = trim(std::move(item.title));
    item.group = trim(std::move(item.group));
    item.tags = trim(std::move(item.tags));
    item.keyword = trim(std::move(item.keyword));
    if (item.title.empty()) item.title = trim(oneLine(body, 90));
    if (item.title.empty()) item.title = kindName(item.kind);
    const bool replace = create || (editable && body != originalBody);
    if (replace) {
        item.text = body.substr(0, 16384);
        item.kind = Kind::Text;
    }
    const bool ok = create ? store_.add(item, makeTextPayload(body)) :
        (replace ? store_.replace(item, makeTextPayload(body)) : store_.update(item));
    if (ok) {
        rebuildCollections();
        auto focus = item.id;
        if (create && !store_.items().empty()) {
            focus = store_.items().front().id;
            SendMessageW(nav_, LB_SETCURSEL, 0, 0);
            SendMessageW(type_, CB_SETCURSEL, 0, 0);
            SendMessageW(time_, CB_SETCURSEL, 0, 0);
            SendMessageW(source_, CB_SETCURSEL, 0, 0);
            SetWindowTextW(search_, L"");
        }
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        rebuildList(focus);
    }
    report(ok, L"已保存。", L"无法保存，剪贴可能过大或磁盘不可写。");
}

bool App::payloadFor(uint64_t id, bool plain, Payload& payload) const {
    if (!store_.load(id, payload)) return false;
    const auto* item = find(id);
    if (!item) return false;
    const bool templateText = (!item->keyword.empty() || item->source == manualSource) &&
        item->kind != Kind::Image && item->kind != Kind::Files;
    if (plain || templateText) {
        auto text = plainText(payload);
        if (text.empty()) return false;
        auto expanded = templateText ? expandSnippet(text) : text;
        if (plain || expanded != text) payload = makeTextPayload(expanded);
    }
    return !payload.empty();
}

void App::publish(Payload payload, HWND target, bool copyOnly) {
    if (payload.empty()) {
        status(L"没有可粘贴的内容。");
        return;
    }
    if (copyOnly || !target || !IsWindow(target)) {
        report(writeClipboard(window_, payload), L"已复制，请在目标窗口按 Ctrl+V。", L"剪贴板被占用，请重试。");
        return;
    }
    pending_.emplace(PendingPaste{std::move(payload), target, GetTickCount64() + 1400});
    SetTimer(window_, pasteTimer, 20, nullptr);
}

void App::finishPaste() {
    if (!pending_) {
        KillTimer(window_, pasteTimer);
        return;
    }
    const bool timeLeft = GetTickCount64() < pending_->deadline;
    if (timeLeft && ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_SHIFT) |
        GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000)) return;
    if (!writeClipboard(window_, pending_->payload)) {
        if (timeLeft) return;
        status(L"剪贴板被占用，请重试。");
    } else {
        const auto target = pending_->target;
        const HWND foreground = outsideWindow(window_);
        if (timeLeft && IsWindow(target) && (!foreground || foreground == target)) {
            const bool focused = activatePasteTarget(target);
            if (focused) ShowWindow(window_, SW_HIDE);
            const bool sent = focused && externalTarget(GetForegroundWindow(), window_) == target && sendPaste();
            report(sent, L"已粘贴。", L"已复制，请在目标窗口按 Ctrl+V。");
        } else {
            status(L"已复制，请在目标窗口按 Ctrl+V。");
        }
    }
    pending_.reset();
    KillTimer(window_, pasteTimer);
}

void App::pasteSelection(bool plain, bool merge) {
    const auto ids = selectedIds();
    if (ids.empty()) return;
    if (ids.size() > 1 || merge) {
        std::wstring combined;
        for (const auto id : ids) {
            Payload payload;
            if (!payloadFor(id, true, payload)) {
                status(L"合并粘贴仅适用于含文字的剪贴。图片和文件可加入队列。");
                return;
            }
            auto text = plainText(payload);
            if (combined.size() + text.size() > 15 * 1024 * 1024) {
                status(L"合并后的内容过大，请减少所选条目。");
                return;
            }
            if (!combined.empty()) combined += L"\r\n";
            combined += text;
        }
        publish(makeTextPayload(combined), previous_, false);
        return;
    }
    Payload payload;
    if (payloadFor(ids.front(), plain, payload)) publish(std::move(payload), previous_, false);
    else status(plain ? L"这一条没有纯文本版本。" : L"无法读取选中的剪贴。");
}

void App::bindCurrent(unsigned slot) {
    Clip item;
    Payload payload;
    if (readClipboard(window_, item, payload, true) != CaptureResult::Captured) {
        status(L"当前剪贴板为空、被占用或不支持此格式。");
        return;
    }
    item.copied = std::time(nullptr);
    if (!store_.capture(item, std::move(payload)) || store_.items().empty()) {
        status(L"无法保存到快捷槽位。");
        return;
    }
    const auto id = store_.items().front().id;
    report(store_.saveShortcut(slot, id), L"已把当前剪贴板保存到槽位。", L"快捷槽位保存失败。");
    rebuildCollections();
    rebuildList(id);
}

void App::pasteSlot(unsigned slot) {
    Payload payload;
    const auto id = store_.shortcut(slot);
    if (id && payloadFor(id, false, payload)) publish(std::move(payload), previous_, false);
    else status(L"该快捷槽位还没有内容。");
}

void App::pasteQueue() {
    while (queuePosition_ < queue_.size()) {
        Payload payload;
        if (payloadFor(queue_[queuePosition_++], false, payload)) {
            publish(std::move(payload), previous_, false);
            return;
        }
    }
    status(L"没有待粘贴的队列条目。");
}

void App::actions(HWND anchor, bool forSelection, bool tray) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto add = [](HMENU handle, UINT id, const wchar_t* label, bool enabled = true) {
        AppendMenuW(handle, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, label);
    };
    if (tray) {
        add(menu, showId, L"打开 CopiPop");
        add(menu, helpId, L"快捷键");
    } else if (forSelection) {
        const auto ids = selectedIds();
        add(menu, pasteId, L"粘贴\tEnter", !ids.empty());
        add(menu, plainId, L"以纯文本粘贴\tCtrl+Enter", !ids.empty());
        add(menu, copyId, L"复制到系统剪贴板\tCtrl+C", ids.size() == 1);
        add(menu, editId, L"编辑名称、分组和标签", ids.size() == 1);
        add(menu, pinId, L"切换收藏", ids.size() == 1);
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, joinId, L"合并为一段粘贴", ids.size() > 1);
        add(menu, queueId, L"设为顺序粘贴队列", !ids.empty());
        HMENU slots = CreatePopupMenu();
        if (slots) {
            for (UINT slot = 1; slot <= 9; ++slot) {
                const auto* bound = find(store_.shortcut(slot));
                auto label = std::to_wstring(slot) + L"  " +
                    (bound ? oneLine(bound->title, 25) : std::wstring(L"空"));
                add(slots, bindId + slot, label.c_str(), ids.size() == 1);
            }
            AppendMenuW(slots, MF_SEPARATOR, 0, nullptr);
            for (UINT slot = 1; slot <= 9; ++slot) {
                auto label = L"清空槽位 " + std::to_wstring(slot);
                add(slots, unbindId + slot, label.c_str(), store_.shortcut(slot) != 0);
            }
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(slots), L"快捷槽位");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, eraseId, L"删除剪贴\tDelete", !ids.empty());
    } else {
        if (HMENU sorting = CreatePopupMenu()) {
            add(sorting, newestId, L"最新复制在前");
            add(sorting, oldestId, L"最早复制在前");
            add(sorting, titleSortId, L"按名称排序");
            CheckMenuRadioItem(sorting, newestId, titleSortId, sort_, MF_BYCOMMAND);
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sorting), L"排序方式");
        }
        add(menu, exportId, L"备份收藏和分组");
        add(menu, importId, L"导入素材备份");
        add(menu, helpId, L"快捷键与使用方式");
    }
    if (!forSelection) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, exitId, L"退出 CopiPop");
    }
    POINT point{};
    if (anchor && anchor != list_) {
        RECT bounds{};
        GetWindowRect(anchor, &bounds);
        point = POINT{bounds.right, bounds.bottom + u(4)};
    } else {
        GetCursorPos(&point);
    }
    if (tray) SetForegroundWindow(window_);
    const auto command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON |
        (anchor && anchor != list_ ? TPM_RIGHTALIGN : TPM_LEFTALIGN), point.x, point.y, 0, window_, nullptr);
    DestroyMenu(menu);
    if (tray) PostMessageW(window_, WM_NULL, 0, 0);
    if (command) doCommand(static_cast<int>(command));
}

void App::doCommand(int command) {
    if (command > bindId && command <= bindId + 9) {
        const auto ids = selectedIds();
        if (ids.size() == 1) report(store_.saveShortcut(command - bindId, ids.front()), L"已分配快捷槽位。", L"无法保存快捷槽位。");
        return;
    }
    if (command > unbindId && command <= unbindId + 9) {
        report(store_.saveShortcut(command - unbindId, 0), L"槽位已清空。", L"无法清空快捷槽位。");
        return;
    }
    switch (command) {
    case upgradeId: downloadUpgrade(); break;
    case newId: edit(true); break;
    case moreId: actions(more_, false); break;
    case pasteId: pasteSelection(false, false); break;
    case plainId: pasteSelection(true, false); break;
    case joinId: pasteSelection(true, true); break;
    case editId: edit(false); break;
    case copyId: {
        const auto ids = selectedIds();
        Payload payload;
        if (ids.size() == 1 && payloadFor(ids.front(), false, payload)) publish(std::move(payload), nullptr, true);
        break;
    }
    case queueId:
        queue_ = selectedIds();
        queuePosition_ = 0;
        if (!queue_.empty()) status(L"队列已就绪，Ctrl+Alt+B 逐条粘贴。");
        break;
    case pinId: {
        const auto* entry = find(current());
        if (!entry || selectedIds().size() != 1) break;
        auto update = *entry;
        update.pinned = !update.pinned;
        const bool ok = store_.update(update);
        if (ok) rebuildList(update.id);
        report(ok, update.pinned ? L"已收藏。" : L"已取消收藏。", L"无法修改收藏。");
        break;
    }
    case eraseId: {
        const auto ids = selectedIds();
        if (ids.empty()) break;
        busy_ = true;
        const auto answer = MessageBoxW(window_, L"删除所选剪贴及其收藏和槽位关联？",
            L"CopiPop", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2);
        busy_ = false;
        if (answer == IDYES) {
            bool ok = true;
            for (const auto id : ids) ok &= store_.erase(id);
            rebuildCollections();
            rebuildList();
            report(ok, L"已删除所选条目。", L"部分条目未能删除。");
        }
        break;
    }
    case exportId:
    case importId: {
        const bool save = command == exportId;
        busy_ = true;
        const auto path = chooseLibraryFile(window_, save);
        busy_ = false;
        if (!path.empty()) {
            const bool ok = save ? store_.exportLibrary(path) : store_.importLibrary(path);
            if (ok && !save) {
                rebuildCollections();
                rebuildList();
            }
            report(ok, save ? L"素材备份已保存。" : L"素材已导入。",
                save ? L"备份失败，请检查目标路径。" : L"导入失败，备份可能损坏或超出存储上限。");
        }
        break;
    }
    case helpId:
        busy_ = true;
        MessageBoxW(window_, L"Ctrl+Alt+V  打开 CopiPop\n"
            L"Enter  粘贴选中条目；Ctrl+Enter  纯文本粘贴\n"
            L"在搜索框输入短语缩写，按 Enter 展开\n"
            L"Ctrl / Shift 多选，可合并或设为顺序粘贴队列\n"
            L"Ctrl+Alt+B  逐条粘贴队列\n"
            L"Ctrl+Alt+Shift+1–9  粘贴槽位\n"
            L"Ctrl+Alt+Shift+F1–F9  复制系统剪贴板到槽位\n"
            L"从预览标题向其他应用拖动可拖放剪贴\n"
            L"Esc 或关闭窗口可收回托盘，托盘菜单可完全退出。",
            (std::wstring(L"CopiPop ") + versionLabel).c_str(), MB_OK | MB_ICONINFORMATION);
        busy_ = false;
        break;
    case showId: show(true, true); break;
    case newestId:
    case oldestId:
    case titleSortId:
        sort_ = command;
        rebuildList();
        break;
    case exitId:
        closing_ = true;
        DestroyWindow(window_);
        break;
    default: break;
    }
}

void App::show(bool focusSearch, bool reset) {
    if (auto target = outsideWindow(window_)) previous_ = target;
    if (auto popup = GetLastActivePopup(window_); busy_ && popup != window_) {
        SetForegroundWindow(popup);
        return;
    }
    if (contentDirty_) {
        contentDirty_ = false;
        rebuildCollections();
        if (!reset) rebuildList();
    }
    if (reset) {
        SendMessageW(nav_, LB_SETCURSEL, 0, 0);
        SendMessageW(type_, CB_SETCURSEL, 0, 0);
        SendMessageW(time_, CB_SETCURSEL, 0, 0);
        SendMessageW(source_, CB_SETCURSEL, 0, 0);
        SetWindowTextW(search_, L"");
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        if (!store_.items().empty()) rebuildList(store_.items().front().id);
        else rebuildList();
    }
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
    if (focusSearch) {
        SetFocus(search_);
        SendMessageW(search_, EM_SETSEL, 0, -1);
    }
}

bool App::handleKey(const MSG& message) {
    if (busy_ || !IsWindowVisible(window_) || (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN))
        return false;
    const auto key = message.wParam;
    const auto focus = GetFocus();
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (key == VK_ESCAPE) {
        if (SendMessageW(type_, CB_GETDROPPEDSTATE, 0, 0) ||
            SendMessageW(time_, CB_GETDROPPEDSTATE, 0, 0) ||
            SendMessageW(source_, CB_GETDROPPEDSTATE, 0, 0)) return false;
        ShowWindow(window_, SW_HIDE);
        if (previous_ && IsWindow(previous_)) activatePasteTarget(previous_);
        return true;
    }
    if (focus == search_ && (key == VK_DOWN || key == VK_UP) && !visible_.empty()) {
        SetFocus(list_);
        if (key == VK_UP) navigate(-1);
        return true;
    }
    if (key == VK_RETURN && (focus == search_ || focus == list_)) {
        if (focus == search_ && !control) {
            const auto query = fold(trim(controlText(search_)));
            if (!query.empty()) {
                for (const auto& item : store_.items()) {
                    if (item.keyword.empty() || fold(item.keyword) != query) continue;
                    Payload payload;
                    if (payloadFor(item.id, false, payload)) publish(std::move(payload), previous_, false);
                    else status(L"无法读取该短语。");
                    return true;
                }
            }
        }
        pasteSelection(control, false);
        return true;
    }
    if (focus == list_ && (key == VK_DELETE || (control && key == 'C'))) {
        doCommand(key == VK_DELETE ? eraseId : copyId);
        return true;
    }
    if (control && key == 'F') {
        SetFocus(search_);
        SendMessageW(search_, EM_SETSEL, 0, -1);
        return true;
    }
    return false;
}

LRESULT App::process(UINT message, WPARAM wParam, LPARAM lParam) {
    if (taskbarCreated_ && message == taskbarCreated_) {
        notifyTray(true);
        return 0;
    }
    switch (message) {
    case WM_CREATE:
        initialize();
        return 0;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(wParam);
        fonts();
        const auto& target = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, target.left, target.top, target.right - target.left,
            target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = u(795);
        info->ptMinTrackSize.y = u(442);
        return 0;
    }
    case WM_SIZE:
        if (search_ && wParam != SIZE_MINIMIZED) {
            layout();
            preview();
        }
        return 0;
    case WM_PAINT:
        draw();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto control = reinterpret_cast<HWND>(lParam);
        HDC dc = reinterpret_cast<HDC>(wParam);
        const auto color = control == nav_ ? sidebar : (control == count_ ? background : panel);
        SetTextColor(dc, control == count_ ? muted : ink);
        SetBkColor(dc, color);
        SetDCBrushColor(dc, color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_MEASUREITEM: {
        auto* item = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item->CtlID == listId || item->CtlID == navId) {
            item->itemHeight = u(item->CtlID == listId ? 61 : 34);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM:
        if (drawItem(*reinterpret_cast<DRAWITEMSTRUCT*>(lParam))) return TRUE;
        break;
    case WM_CLIPBOARDUPDATE:
        captureAttempts_ = 0;
        SetTimer(window_, captureTimer, 22, nullptr);
        return 0;
    case WM_TIMER:
        if (wParam == captureTimer) capture();
        else if (wParam == pasteTimer) finishPaste();
        else if (wParam == updateCheckTimer) {
            SetTimer(window_, updateCheckTimer, updateCheckInterval, nullptr);
            checkUpdates();
        } else if (wParam == updateApplyTimer) {
            handleUpdateResult();
        }
        return 0;
    case updateReadyMessage:
        handleUpdateResult();
        return 0;
    case WM_HOTKEY: {
        if (busy_) return 0;
        const int id = static_cast<int>(wParam);
        if (id == paletteHotkey) {
            show(true, !IsWindowVisible(window_) || IsIconic(window_));
            return 0;
        }
        if (auto target = outsideWindow(window_)) previous_ = target;
        if (id == queueHotkey) pasteQueue();
        else if (id > pasteSlotHotkey && id <= pasteSlotHotkey + 9) pasteSlot(id - pasteSlotHotkey);
        else if (id > saveSlotHotkey && id <= saveSlotHotkey + 9) bindCurrent(id - saveSlotHotkey);
        return 0;
    }
    case revealMessage:
        show(true, false);
        return 0;
    case trayMessage:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) show(true, true);
        else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            if (auto target = outsideWindow(window_)) previous_ = target;
            actions(nullptr, false, true);
        }
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wParam) != WA_INACTIVE) {
            if (auto previous = externalTarget(reinterpret_cast<HWND>(lParam), window_)) previous_ = previous;
        }
        break;
    case WM_COMMAND: {
        const auto id = LOWORD(wParam);
        const auto event = HIWORD(wParam);
        if ((id == searchId && event == EN_CHANGE) || (id == navId && event == LBN_SELCHANGE) ||
            ((id == typeId || id == timeId || id == sourceId) && event == CBN_SELCHANGE)) rebuildList();
        else if (id == listId && event == LBN_SELCHANGE) preview();
        else if (id == listId && event == LBN_DBLCLK) pasteSelection(false, false);
        else if (id >= newId && !busy_) doCommand(id);
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wParam) == list_) {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (point.x != -1 || point.y != -1) {
                ScreenToClient(list_, &point);
                const auto item = SendMessageW(list_, LB_ITEMFROMPOINT, 0, MAKELPARAM(point.x, point.y));
                const auto index = LOWORD(item);
                if (!HIWORD(item) && index < visible_.size() && SendMessageW(list_, LB_GETSEL, index, 0) <= 0) {
                    SendMessageW(list_, LB_SETSEL, FALSE, -1);
                    SendMessageW(list_, LB_SETCARETINDEX, index, FALSE);
                    SendMessageW(list_, LB_SETSEL, TRUE, index);
                    preview();
                }
            }
            actions(list_, true);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        const auto id = current();
        const bool inPreview = PtInRect(&previewBox_, point) != FALSE;
        ClientToScreen(window_, &point);
        if (id && selectedIds().size() == 1 && inPreview && DragDetect(window_, point)) {
            Payload payload;
            if (payloadFor(id, false, payload)) {
                busy_ = true;
                dragClipboard(payload);
                busy_ = false;
            }
            return 0;
        }
        break;
    }
    case WM_CLOSE:
        if (closing_) DestroyWindow(window_);
        else ShowWindow(window_, SW_HIDE);
        return 0;
    case WM_DESTROY:
        closing_ = true;
        KillTimer(window_, updateCheckTimer);
        KillTimer(window_, updateApplyTimer);
        notifyTray(false);
        if (listen_) RemoveClipboardFormatListener(window_);
        for (const auto key : {paletteHotkey, queueHotkey}) UnregisterHotKey(window_, key);
        for (int slot = 1; slot <= 9; ++slot) {
            UnregisterHotKey(window_, pasteSlotHotkey + slot);
            UnregisterHotKey(window_, saveSlotHotkey + slot);
        }
        if (image_) DeleteObject(image_);
        for (auto font : {font_, strong_, small_, title_}) if (font) DeleteObject(font);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window_, message, wParam, lParam);
}

std::filesystem::path dataPath() {
    std::wstring file(32768, L'\0');
    const auto length = GetModuleFileNameW(nullptr, file.data(), static_cast<DWORD>(file.size()));
    if (!length || length >= file.size()) return {};
    file.resize(length);
    const auto folder = std::filesystem::path(file).parent_path();
    const auto current = folder / L"CopiPopData";
    const auto legacy = folder / L"ClipNestData";
    std::error_code error;
    if (std::filesystem::exists(current, error) || error) return current;
    return std::filesystem::is_directory(legacy, error) ? legacy : current;
}

}  // namespace
}  // namespace clipnest

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    using namespace clipnest;
    if (const auto result = handleUpdateCommand()) return *result;
    struct MutexHandle {
        HANDLE handle = CreateMutexW(nullptr, TRUE, instanceMutex);
        ~MutexHandle() { if (handle) CloseHandle(handle); }
    } guard;
    if (!guard.handle) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (auto existing = FindWindowW(windowClass, nullptr)) {
            AllowSetForegroundWindow(ASFW_ANY);
            PostMessageW(existing, revealMessage, 0, 0);
        }
        return 0;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    const auto data = dataPath();
    if (data.empty()) return 1;
    App app(data);
    if (!app.open()) {
        const auto message = L"无法打开程序旁的 " + data.filename().wstring() +
            L" 文件夹。请将程序解压到可写目录后再试。";
        MessageBoxW(nullptr, message.c_str(), L"CopiPop", MB_OK | MB_ICONERROR);
        return 1;
    }
    const HRESULT ole = OleInitialize(nullptr);
    const HWND window = app.create(instance);
    if (!window) {
        if (SUCCEEDED(ole)) OleUninitialize();
        return 1;
    }
    app.show(true, false);
    MSG message{};
    int result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (app.handleKey(message)) continue;
        if (IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    return result == -1 ? 1 : static_cast<int>(message.wParam);
}

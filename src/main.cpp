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
constexpr int historyRowHeight = 61;
constexpr int paletteHotkey = 1, queueHotkey = 2, pasteSlotHotkey = 10, saveSlotHotkey = 30;
constexpr wchar_t manualSource[] = L"手动创建";
constexpr int searchId = 101, listId = 106;
constexpr int newId = 201, moreId = 202, pasteId = 203, plainId = 204, editId = 205, pinId = 206;
constexpr int copyId = 207, joinId = 208, queueId = 209, eraseId = 210, exportId = 211,
              importId = 212, helpId = 213, exitId = 214, showId = 215,
              newestId = 216, oldestId = 217, titleSortId = 218, upgradeId = 221,
              historyId = 222, favoritesId = 223, searchMenuId = 224, clearFiltersId = 225,
              bindId = 230, unbindId = 250, typeFilterId = 300, timeFilterId = 320, folderMenuId = 400;

struct FilterKind { const wchar_t* name; Kind kind; };
constexpr std::array<FilterKind, 7> kinds{{
    {L"文本", Kind::Text}, {L"链接", Kind::Link}, {L"图片", Kind::Image}, {L"文件", Kind::Files},
    {L"富文本", Kind::RichText}, {L"邮箱", Kind::Email}, {L"颜色", Kind::Color}
}};
constexpr std::array<int64_t, 4> timeRanges{0, 24 * 3600, 7 * 24 * 3600, 30 * 24 * 3600};
constexpr std::array<const wchar_t*, timeRanges.size()> timeNames{L"全部时间", L"近 24 小时", L"近 7 天", L"近 30 天"};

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

void rounded(HDC dc, const RECT& area, int diameter, COLORREF color, COLORREF border) {
    const auto brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    const auto pen = SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, color);
    SetDCPenColor(dc, border);
    RoundRect(dc, area.left, area.top, area.right, area.bottom, diameter, diameter);
    SelectObject(dc, pen);
    SelectObject(dc, brush);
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

struct HistoryRow {
    uint64_t id;
    std::wstring title, kind, copied;
    bool pinned;
};

struct HistoryViewport {
    int rowOffset = 0;
    int wheelRemainder = 0;
    HDC buffer = nullptr;
    HBITMAP bitmap = nullptr;

    ~HistoryViewport() { releaseBuffer(); }

    void releaseBuffer() {
        if (buffer) DeleteDC(std::exchange(buffer, nullptr));
        if (bitmap) DeleteObject(std::exchange(bitmap, nullptr));
    }
};

class App {
public:
    explicit App(std::filesystem::path folder) : store_(std::move(folder)) {}
    bool open() { return store_.open(); }
    HWND create(HINSTANCE instance);
    bool handleInput(const MSG& message);
    void show(bool reset);

private:
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK historyProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR subclass, DWORD_PTR context);
    LRESULT process(UINT message, WPARAM wParam, LPARAM lParam);
    int u(int px) const { return MulDiv(px, dpi_, 96); }
    HWND child(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int id = 0);
    void initialize();
    void fonts();
    void layout();
    void draw();
    bool drawItem(const DRAWITEMSTRUCT& draw);
    void drawHistoryRow(HDC dc, const RECT& area, size_t index, bool highlighted);
    bool scrollHistory(WPARAM wParam);
    void paintHistory();
    void alignHistory(int pointerY = -1);
    void notifyTray(bool add);
    void status(std::wstring value);
    void rebuildCollections();
    void rebuildList(uint64_t select = 0);
    void openSearch();
    void closeSearch();
    void resetFilters();
    void focusList();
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
    HWND search_ = nullptr, list_ = nullptr, body_ = nullptr, feedback_ = nullptr;
    HWND history_ = nullptr, favorites_ = nullptr, more_ = nullptr, paste_ = nullptr, pin_ = nullptr;
    HWND upgrade_ = nullptr;
    HWND previous_ = nullptr;
    HFONT font_ = nullptr, strong_ = nullptr, small_ = nullptr;
    HICON icon_ = nullptr;
    HBITMAP image_ = nullptr;
    uint64_t imageId_ = 0;
    int imageWidth_ = 0, imageHeight_ = 0;
    UINT taskbarCreated_ = 0;
    NOTIFYICONDATAW tray_{};
    RECT listBox_{}, previewBox_{}, imageBox_{}, tabsBox_{};
    int dpi_ = 96;
    bool busy_ = false, closing_ = false, listen_ = false, hotkeysHealthy_ = true, contentDirty_ = false;
    bool searchOpen_ = false, favoritesOnly_ = false;
    int captureAttempts_ = 0;
    int sort_ = newestId;
    size_t typeFilter_ = 0, timeFilter_ = 0;
    std::wstring folder_, sourceFilter_;
    std::wstring previewTitle_, previewDetails_;
    std::vector<std::wstring> folders_, sources_;
    std::vector<HistoryRow> visible_;
    HistoryViewport historyViewport_;
    std::vector<uint64_t> queue_;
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
    const int width = (std::min)(MulDiv(1056, dpi, 96), static_cast<int>(work.rcWork.right - work.rcWork.left));
    const int height = (std::min)(MulDiv(624, dpi, 96), static_cast<int>(work.rcWork.bottom - work.rcWork.top));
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
    ShowWindow(search_, SW_HIDE);
    history_ = child(0, L"BUTTON", L"历史", WS_TABSTOP | BS_OWNERDRAW, historyId);
    favorites_ = child(0, L"BUTTON", L"收藏", WS_TABSTOP | BS_OWNERDRAW, favoritesId);
    more_ = child(0, L"BUTTON", L"更多", WS_TABSTOP | BS_OWNERDRAW, moreId);
    list_ = child(0, L"LISTBOX", L"", WS_TABSTOP | WS_VSCROLL | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | LBS_EXTENDEDSEL | LBS_NOINTEGRALHEIGHT, listId);
    SetWindowSubclass(list_, historyProc, listId, reinterpret_cast<DWORD_PTR>(this));
    body_ = child(0, L"EDIT", L"", ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL);
    feedback_ = child(0, L"STATIC", L"", SS_ENDELLIPSIS);
    ShowWindow(feedback_, SW_HIDE);
    upgrade_ = child(0, L"BUTTON", L"升级并重启", WS_TABSTOP | BS_OWNERDRAW, upgradeId);
    ShowWindow(upgrade_, SW_HIDE);
    paste_ = child(0, L"BUTTON", L"粘贴", WS_TABSTOP | BS_OWNERDRAW, pasteId);
    pin_ = child(0, L"BUTTON", L"收藏", WS_TABSTOP | BS_OWNERDRAW, pinId);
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
    const auto oldFont = font_, oldStrong = strong_, oldSmall = small_;
    const auto createFont = [this](int size, int weight) {
        return CreateFontW(-u(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    };
    font_ = createFont(14, FW_NORMAL);
    strong_ = createFont(14, FW_SEMIBOLD);
    small_ = createFont(12, FW_NORMAL);
    for (HWND control : {search_, history_, favorites_, more_, list_, body_, feedback_, upgrade_, paste_, pin_})
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(control == feedback_ ? small_ : font_), TRUE);
    SendMessageW(search_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(u(9), u(8)));
    SendMessageW(body_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(u(2), u(8)));
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, u(historyRowHeight));
    for (auto old : {oldFont, oldStrong, oldSmall}) if (old) DeleteObject(old);
}

void App::layout() {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int w = bounds.right, h = bounds.bottom;
    const int padding = u(21), header = u(48), split = w * 57 / 100;
    const int right = w - padding, top = header + u(searchOpen_ ? 65 : 34);
    const auto move = [](HWND control, int x, int y, int width, int height) {
        MoveWindow(control, x, y, (std::max)(1, width), (std::max)(1, height), TRUE);
    };
    tabsBox_ = RECT{w / 2 - u(62), u(8), w / 2 + u(62), u(40)};
    move(history_, tabsBox_.left + u(3), tabsBox_.top + u(3), u(57), u(26));
    move(favorites_, tabsBox_.right - u(60), tabsBox_.top + u(3), u(57), u(26));
    move(more_, right - u(44), u(8), u(44), u(32));
    move(upgrade_, right - u(164), u(8), u(114), u(32));
    move(search_, padding, header + u(10), split - 2 * padding, u(28));

    listBox_ = RECT{padding, top, split - padding, h - padding};
    previewBox_ = RECT{split, header + 1, w, h};
    imageBox_ = RECT{split + padding, header + padding, right, h - u(152)};
    move(list_, listBox_.left, top, listBox_.right - listBox_.left, listBox_.bottom - top);
    move(body_, imageBox_.left + u(11), imageBox_.top + u(11),
         imageBox_.right - imageBox_.left - u(22), imageBox_.bottom - imageBox_.top - u(22));
    move(pin_, right - u(36), imageBox_.bottom + u(13), u(36), u(36));
    move(paste_, right - u(95), h - u(56), u(95), u(34));
    move(feedback_, imageBox_.left, h - u(50), right - imageBox_.left - u(106), u(27));
    InvalidateRect(window_, nullptr, FALSE);
}

void App::draw() {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window_, &paint);
    RECT bounds{};
    GetClientRect(window_, &bounds);
    fill(dc, bounds, panel);
    fill(dc, RECT{0, 0, bounds.right, u(48)}, background);
    fill(dc, RECT{0, u(48), bounds.right, u(48) + 1}, line);
    rounded(dc, tabsBox_, u(9), tabTrack, line);
    fill(dc, previewBox_, brand::preview);
    fill(dc, RECT{previewBox_.left, previewBox_.top, previewBox_.left + 1, previewBox_.bottom}, line);
    const bool filtered = typeFilter_ || timeFilter_ || !sourceFilter_.empty();
    const std::wstring_view heading = !folder_.empty() ? std::wstring_view(folder_) :
        (filtered ? L"筛选结果" : (favoritesOnly_ ? L"我的收藏" : L"最近"));
    drawText(dc, small_, muted, heading,
        RECT{listBox_.left + u(10), listBox_.top - u(29), listBox_.right, listBox_.top});
    if (visible_.empty()) {
        RECT textArea = listBox_;
        textArea.left += u(17);
        textArea.right -= u(12);
        textArea.bottom = textArea.top + u(64);
        const auto help = store_.items().empty() ? L"复制一段文字或图片，历史会显示在这里。" : L"没有符合条件的剪贴。";
        drawText(dc, font_, muted, help, textArea, DT_WORDBREAK | DT_NOPREFIX);
    }
    rounded(dc, imageBox_, u(14), panel, line);
    drawText(dc, strong_, ink, previewTitle_, RECT{imageBox_.left, imageBox_.bottom + u(11),
        imageBox_.right - u(44), imageBox_.bottom + u(35)});
    drawText(dc, small_, muted, previewDetails_, RECT{imageBox_.left, imageBox_.bottom + u(37),
        imageBox_.right, imageBox_.bottom + u(56)});
    if (image_) {
        BITMAP bitmap{};
        if (GetObjectW(image_, sizeof(bitmap), &bitmap) == sizeof(bitmap)) {
            HDC source = CreateCompatibleDC(dc);
            if (source) {
                auto original = SelectObject(source, image_);
                BitBlt(dc, imageBox_.left + ((imageBox_.right - imageBox_.left) - bitmap.bmWidth) / 2,
                       imageBox_.top + ((imageBox_.bottom - imageBox_.top) - bitmap.bmHeight) / 2,
                       bitmap.bmWidth, bitmap.bmHeight, source, 0, 0, SRCCOPY);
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
        const bool tab = item.CtlID == historyId || item.CtlID == favoritesId;
        const bool activeTab = tab && favoritesOnly_ == (item.CtlID == favoritesId);
        const bool disabled = (item.itemState & ODS_DISABLED) != 0;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        const auto backdrop = tab ? tabTrack : (primary || item.CtlID == pinId ? brand::preview : background);
        fill(dc, r, backdrop);
        const auto color = disabled ? backdrop : upgrade ? (pressed ? apricotPressed : apricot) :
            primary ? (pressed ? RGB(12, 38, 66) : accent) : pressed ? selected : panel;
        if (!disabled && (activeTab || !tab || pressed) && (item.CtlID != moreId || pressed))
            rounded(dc, r, u(8), color, (primary || upgrade) ? color : line);
        auto label = controlText(item.hwndItem);
        if (item.CtlID == moreId) label = L"···";
        if (item.CtlID == pinId) label = label == L"取消收藏" ? L"★" : L"☆";
        drawText(dc, activeTab || primary ? strong_ : font_, disabled || (tab && !activeTab) ? muted :
            (primary ? panel : ink), label, r, DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
    } else if (item.CtlID == listId) {
        if (historyViewport_.rowOffset) {
            // Selection can trigger a native draw before the pixel-aligned paint.
            InvalidateRect(list_, nullptr, FALSE);
            return true;
        }
        drawHistoryRow(dc, r, item.itemID, (item.itemState & ODS_SELECTED) != 0);
    } else {
        return false;
    }
    if ((item.itemState & ODS_FOCUS) && (item.CtlID != listId || !(item.itemState & ODS_SELECTED))) {
        r = item.rcItem;
        InflateRect(&r, -2, -2);
        DrawFocusRect(dc, &r);
    }
    return true;
}

void App::drawHistoryRow(HDC dc, const RECT& area, size_t index, bool highlighted) {
    fill(dc, area, panel);
    if (index < visible_.size()) {
        const auto& row = visible_[index];
        RECT card = area;
        InflateRect(&card, -1, -1);
        if (highlighted) rounded(dc, card, u(9), selected, line);
        const int middle = (area.top + area.bottom) / 2, right = area.right - u(10);
        const RECT badge{area.left + u(11), middle - u(14), area.left + u(39), middle + u(14)};
        rounded(dc, badge, u(7), tabTrack, tabTrack);
        drawText(dc, small_, muted, std::wstring_view(row.kind).substr(0, 1), badge,
            DT_SINGLELINE | DT_VCENTER | DT_CENTER | DT_NOPREFIX);
        int timeLeft = right - u(91);
        drawText(dc, small_, muted, row.copied, RECT{timeLeft, area.top, right, area.bottom},
            DT_SINGLELINE | DT_VCENTER | DT_RIGHT | DT_NOPREFIX);
        if (row.pinned) {
            drawText(dc, small_, accent, L"★", RECT{timeLeft - u(18), area.top, timeLeft, area.bottom});
            timeLeft -= u(20);
        }
        const int left = area.left + u(49), titleBottom = middle + u(1);
        drawText(dc, strong_, ink, row.title, RECT{left, area.top + u(7), timeLeft, titleBottom});
        drawText(dc, small_, muted, row.kind, RECT{left, titleBottom, timeLeft, area.bottom - u(7)});
    }
    if (!highlighted) fill(dc, RECT{area.left + u(10), area.bottom - 1, area.right - u(10), area.bottom}, line);
}

LRESULT CALLBACK App::historyProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR subclass, DWORD_PTR context) {
    auto& app = *reinterpret_cast<App*>(context);
    switch (message) {
    case WM_MOUSEWHEEL:
        if (app.scrollHistory(wParam)) return 0;
        app.alignHistory();
        break;
    case WM_PAINT:
        app.paintHistory();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
        app.alignHistory(GET_Y_LPARAM(lParam));
        break;
    case WM_KEYDOWN:
    case WM_NCLBUTTONDOWN:
    case WM_VSCROLL:
        app.alignHistory();
        break;
    case WM_SIZE:
        app.alignHistory();
        app.historyViewport_.releaseBuffer();
        break;
    case WM_NCDESTROY:
        app.historyViewport_.releaseBuffer();
        RemoveWindowSubclass(list, historyProc, subclass);
        break;
    }
    return DefSubclassProc(list, message, wParam, lParam);
}

bool App::scrollHistory(WPARAM wParam) {
    const UINT keys = GET_KEYSTATE_WPARAM(wParam);
    if (GetCapture() == list_ || (keys & MK_LBUTTON)) return false;
    if (visible_.empty()) return true;
    UINT lines = 0;
    if (!SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0)) return false;
    RECT bounds{};
    GetClientRect(list_, &bounds);
    const int page = bounds.bottom;
    if (!lines || page <= 0) return true;

    const int rowHeight = u(historyRowHeight);
    const int limit = (std::max)(0, static_cast<int>(visible_.size()) * rowHeight - page);
    const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const int shown = top * rowHeight + historyViewport_.rowOffset;
    const int delta = -GET_WHEEL_DELTA_WPARAM(wParam);
    const int64_t step = lines == WHEEL_PAGESCROLL || (keys & (MK_CONTROL | MK_SHIFT)) ?
        page : static_cast<int64_t>(lines) * rowHeight;

    auto& remainder = historyViewport_.wheelRemainder;
    if (delta * remainder < 0) remainder = 0;
    const int64_t units = delta * step + remainder;
    const int pixels = static_cast<int>(std::clamp<int64_t>(units / WHEEL_DELTA, -page, page));
    const int position = std::clamp((std::min)(shown, limit) + pixels, 0, limit);
    const bool atEdge = (position == 0 && units < 0) || (position == limit && units > 0);
    remainder = atEdge ? 0 : static_cast<int>(units % WHEEL_DELTA);

    if (position != shown) {
        historyViewport_.rowOffset = position % rowHeight;
        if (position / rowHeight != top) SendMessageW(list_, LB_SETTOPINDEX, position / rowHeight, 0);
        InvalidateRect(list_, nullptr, FALSE);
    }
    return true;
}

void App::paintHistory() {
    PAINTSTRUCT paint{};
    HDC target = BeginPaint(list_, &paint);
    RECT bounds{};
    GetClientRect(list_, &bounds);
    auto& viewport = historyViewport_;
    if (!viewport.buffer && bounds.right > 0 && bounds.bottom > 0) {
        HDC buffer = CreateCompatibleDC(target);
        HBITMAP bitmap = buffer ? CreateCompatibleBitmap(target, bounds.right, bounds.bottom) : nullptr;
        if (bitmap && SelectObject(buffer, bitmap)) {
            viewport.buffer = buffer;
            viewport.bitmap = bitmap;
        } else {
            if (buffer) DeleteDC(buffer);
            if (bitmap) DeleteObject(bitmap);
        }
    }
    HDC dc = viewport.buffer ? viewport.buffer : target;
    fill(dc, bounds, panel);
    const int rowHeight = u(historyRowHeight);
    const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const auto caret = GetFocus() == list_ ? SendMessageW(list_, LB_GETCARETINDEX, 0, 0) : -1;
    for (int index = top, y = -viewport.rowOffset;
         index < static_cast<int>(visible_.size()) && y < bounds.bottom; ++index, y += rowHeight) {
        RECT area{0, y, bounds.right, y + rowHeight};
        const bool highlighted = SendMessageW(list_, LB_GETSEL, index, 0) > 0;
        drawHistoryRow(dc, area, static_cast<size_t>(index), highlighted);
        if (index == caret && !highlighted) {
            InflateRect(&area, -2, -2);
            DrawFocusRect(dc, &area);
        }
    }
    if (viewport.buffer) BitBlt(target, 0, 0, bounds.right, bounds.bottom, viewport.buffer, 0, 0, SRCCOPY);
    EndPaint(list_, &paint);
}

void App::alignHistory(int pointerY) {
    historyViewport_.wheelRemainder = 0;
    const int offset = std::exchange(historyViewport_.rowOffset, 0);
    if (!offset) return;
    const int rowHeight = u(historyRowHeight);
    // Keep the visible item under a click when returning to the native row grid.
    if (pointerY >= 0 && pointerY % rowHeight + offset >= rowHeight) {
        const auto top = SendMessageW(list_, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list_, LB_SETTOPINDEX, top + 1, 0);
    }
    InvalidateRect(list_, nullptr, FALSE);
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
    SetWindowTextW(feedback_, value.c_str());
    ShowWindow(feedback_, value.empty() ? SW_HIDE : SW_SHOWNA);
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
    return index >= 0 && static_cast<size_t>(index) < visible_.size() ? visible_[static_cast<size_t>(index)].id : 0;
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
        if (index < visible_.size()) ids.push_back(visible_[index].id);
    }
    return ids;
}

void App::rebuildCollections() {
    std::set<std::wstring> groups, sourceNames;
    for (const auto& item : store_.items()) {
        if (!item.group.empty()) groups.insert(item.group);
        if (!item.source.empty()) sourceNames.insert(item.source);
    }
    if (!groups.count(folder_)) folder_.clear();
    if (!sourceNames.count(sourceFilter_)) sourceFilter_.clear();
    folders_.assign(groups.begin(), groups.end());
    sources_.assign(sourceNames.begin(), sourceNames.end());
}

void App::openSearch() {
    if (!searchOpen_) {
        searchOpen_ = true;
        layout();
        ShowWindow(search_, SW_SHOWNA);
    }
    SetFocus(search_);
    SendMessageW(search_, EM_SETSEL, 0, -1);
}

void App::closeSearch() {
    if (!searchOpen_) return;
    searchOpen_ = false;
    ShowWindow(search_, SW_HIDE);
    SetWindowTextW(search_, L"");
    layout();
}

void App::resetFilters() {
    typeFilter_ = timeFilter_ = 0;
    sourceFilter_.clear();
    folder_.clear();
}

void App::focusList() {
    SetFocus(visible_.empty() ? (favoritesOnly_ ? favorites_ : history_) : list_);
}

void App::rebuildList(uint64_t focus) {
    alignHistory();
    const auto original = selectedIds();
    if (!focus) focus = current();
    const auto query = searchOpen_ ? fold(trim(controlText(search_))) : std::wstring{};
    const auto now = std::time(nullptr);
    const int64_t threshold = timeFilter_ ? now - timeRanges[timeFilter_] : 0;
    std::vector<const Clip*> matches;
    for (const auto& item : store_.items()) {
        if ((favoritesOnly_ && !item.pinned) ||
            (!folder_.empty() && folder_ != item.group) ||
            (typeFilter_ && kinds[typeFilter_ - 1].kind != item.kind) ||
            (!sourceFilter_.empty() && sourceFilter_ != item.source) ||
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
    visible_.reserve(matches.size());
    const auto today = formatTime(now, L"%Y-%m-%d");
    for (const auto* item : matches) {
        const auto index = SendMessageW(list_, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item->title.c_str()));
        if (index < 0) break;
        const bool recent = formatTime(item->copied, L"%Y-%m-%d") == today;
        visible_.push_back({item->id, item->title, kindName(item->kind),
            formatTime(item->copied, recent ? L"%H:%M" : L"%m-%d %H:%M"), item->pinned});
        if (std::find(original.begin(), original.end(), item->id) != original.end()) SendMessageW(list_, LB_SETSEL, TRUE, index);
    }
    if (!visible_.empty()) {
        const auto focused = std::find_if(visible_.begin(), visible_.end(),
                                          [focus](const HistoryRow& row) { return row.id == focus; });
        const auto index = focused == visible_.end() ? 0 : focused - visible_.begin();
        SendMessageW(list_, LB_SETCARETINDEX, index, FALSE);
        if (SendMessageW(list_, LB_GETSELCOUNT, 0, 0) <= 0) SendMessageW(list_, LB_SETSEL, TRUE, index);
    }
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    ShowWindow(list_, visible_.empty() ? SW_HIDE : SW_SHOWNA);
    InvalidateRect(list_, nullptr, TRUE);
    RECT historyBox{0, u(49), previewBox_.left, previewBox_.bottom};
    InvalidateRect(window_, &historyBox, FALSE);
    InvalidateRect(history_, nullptr, FALSE);
    InvalidateRect(favorites_, nullptr, FALSE);
    preview();
}

void App::preview() {
    const Clip* clip = find(current());
    const auto ids = selectedIds();
    const bool have = clip != nullptr;
    EnableWindow(paste_, have);
    EnableWindow(pin_, have && ids.size() == 1);
    ShowWindow(pin_, have && ids.size() == 1 ? SW_SHOWNA : SW_HIDE);
    SetWindowTextW(pin_, have && clip->pinned ? L"取消收藏" : L"收藏");
    const auto imageId = clip && ids.size() == 1 && clip->kind == Kind::Image ? clip->id : 0;
    const int imageWidth = imageBox_.right - imageBox_.left - u(22);
    const int imageHeight = imageBox_.bottom - imageBox_.top - u(22);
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
    ShowWindow(body_, image_ || !have ? SW_HIDE : SW_SHOWNA);
    InvalidateRect(window_, &previewBox_, TRUE);
}

void App::navigate(int delta) {
    if (visible_.empty()) return;
    alignHistory();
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
        item.group = folder_;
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
            favoritesOnly_ = false;
            resetFilters();
            closeSearch();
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
    // The clipboard listener can refresh the library while TrackPopupMenu is running.
    std::vector<std::wstring> menuFolders, menuSources;
    UINT sourceMenuId = folderMenuId;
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
        add(menu, searchMenuId, L"查找\tCtrl+F");
        add(menu, newId, L"新建短语");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        const auto options = [menu, &add](UINT base, const wchar_t* caption,
            const std::vector<std::wstring>& labels, size_t selectedIndex) {
            if (HMENU sub = CreatePopupMenu()) {
                for (size_t i = 0; i < labels.size(); ++i) {
                    std::wstring text;
                    for (const wchar_t ch : oneLine(labels[i], 64)) {
                        if (ch == L'&') text += ch;
                        text += ch;
                    }
                    add(sub, base + static_cast<UINT>(i), text.c_str());
                }
                CheckMenuRadioItem(sub, base, base + static_cast<UINT>(labels.size() - 1),
                    base + static_cast<UINT>(selectedIndex), MF_BYCOMMAND);
                if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), caption)) DestroyMenu(sub);
            }
        };
        std::vector<std::wstring> types{L"全部类型"};
        for (const auto& type : kinds) types.emplace_back(type.name);
        options(typeFilterId, L"类型", types, typeFilter_);
        options(timeFilterId, L"时间", std::vector<std::wstring>(timeNames.begin(), timeNames.end()), timeFilter_);
        const auto libraryOptions = [&](UINT base, const wchar_t* caption, const wchar_t* all,
            const std::vector<std::wstring>& names, const std::wstring& active) {
            std::vector<std::wstring> labels{all};
            labels.insert(labels.end(), names.begin(), names.end());
            const auto found = std::find(names.begin(), names.end(), active);
            options(base, caption, labels, found == names.end() ? 0 : 1 + found - names.begin());
        };
        menuFolders = folders_;
        menuSources = sources_;
        sourceMenuId = folderMenuId + static_cast<UINT>(menuFolders.size()) + 1;
        libraryOptions(folderMenuId, L"资料夹", L"全部资料夹", menuFolders, folder_);
        libraryOptions(sourceMenuId, L"来源", L"全部来源", menuSources, sourceFilter_);
        add(menu, clearFiltersId, L"清除筛选", typeFilter_ || timeFilter_ || !folder_.empty() || !sourceFilter_.empty());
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
    busy_ = true;
    const auto command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON |
        (anchor && anchor != list_ ? TPM_RIGHTALIGN : TPM_LEFTALIGN), point.x, point.y, 0, window_, nullptr));
    busy_ = false;
    DestroyMenu(menu);
    if (tray) PostMessageW(window_, WM_NULL, 0, 0);
    if (!command) return;
    if (!tray && !forSelection && command >= folderMenuId && command < sourceMenuId) {
        const auto index = command - folderMenuId;
        folder_ = index ? menuFolders[index - 1] : std::wstring{};
        if (!folder_.empty()) favoritesOnly_ = false;
    } else if (!tray && !forSelection && command >= sourceMenuId && command - sourceMenuId <= menuSources.size()) {
        const auto index = command - sourceMenuId;
        sourceFilter_ = index ? menuSources[index - 1] : std::wstring{};
    } else {
        doCommand(static_cast<int>(command));
        return;
    }
    rebuildCollections();
    rebuildList();
    focusList();
}

void App::doCommand(int command) {
    if (command >= typeFilterId && command <= typeFilterId + static_cast<int>(kinds.size())) {
        typeFilter_ = static_cast<size_t>(command - typeFilterId);
        rebuildList();
        focusList();
        return;
    }
    if (command >= timeFilterId && command < timeFilterId + static_cast<int>(timeRanges.size())) {
        timeFilter_ = static_cast<size_t>(command - timeFilterId);
        rebuildList();
        focusList();
        return;
    }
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
    case historyId:
    case favoritesId:
        favoritesOnly_ = command == favoritesId;
        folder_.clear();
        rebuildList();
        focusList();
        break;
    case searchMenuId: openSearch(); break;
    case clearFiltersId:
        resetFilters();
        rebuildList();
        focusList();
        break;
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
            L"Ctrl+F  查找剪贴或输入短语缩写，按 Enter 粘贴\n"
            L"Ctrl / Shift 多选，可合并或设为顺序粘贴队列\n"
            L"Ctrl+Alt+B  逐条粘贴队列\n"
            L"Ctrl+Alt+Shift+1–9  粘贴槽位\n"
            L"Ctrl+Alt+Shift+F1–F9  复制系统剪贴板到槽位\n"
            L"从预览标题向其他应用拖动可拖放剪贴\n"
            L"Esc  结束查找，或将窗口收回托盘\n"
            L"托盘菜单可完全退出 CopiPop。",
            (std::wstring(L"CopiPop ") + versionLabel).c_str(), MB_OK | MB_ICONINFORMATION);
        busy_ = false;
        break;
    case showId: show(true); break;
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

void App::show(bool reset) {
    if (auto target = outsideWindow(window_)) previous_ = target;
    if (auto popup = GetLastActivePopup(window_); busy_ && popup != window_) {
        SetForegroundWindow(popup);
        return;
    }
    bool refresh = std::exchange(contentDirty_, false);
    if (refresh) rebuildCollections();
    if (!IsWindowVisible(window_) && searchOpen_) {
        closeSearch();
        refresh = true;
    }
    if (reset) {
        favoritesOnly_ = false;
        resetFilters();
        closeSearch();
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        rebuildList(store_.items().empty() ? 0 : store_.items().front().id);
    } else if (refresh) rebuildList();
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
    if (searchOpen_) openSearch();
    else focusList();
}

bool App::handleInput(const MSG& message) {
    if (busy_ || !IsWindowVisible(window_)) return false;
    if (message.message == WM_MOUSEWHEEL && message.hwnd != list_ &&
        (message.hwnd == window_ || IsChild(window_, message.hwnd)) &&
        WindowFromPoint(POINT{GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)}) == list_) {
        SendMessageW(list_, message.message, message.wParam, message.lParam);
        return true;
    }
    if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
    const auto key = message.wParam;
    const auto focus = GetFocus();
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (key == VK_ESCAPE) {
        if (searchOpen_) {
            closeSearch();
            rebuildList();
            focusList();
            return true;
        }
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
        openSearch();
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
        alignHistory();
        dpi_ = HIWORD(wParam);
        fonts();
        const auto& target = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, target.left, target.top, target.right - target.left,
            target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        info->ptMinTrackSize.x = u(680);
        info->ptMinTrackSize.y = u(442);
        return 0;
    }
    case WM_SIZE:
        if (search_ && wParam != SIZE_MINIMIZED) {
            layout();
            preview();
        }
        return 0;
    case WM_SHOWWINDOW:
        if (!wParam) historyViewport_.releaseBuffer();
        break;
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
        const auto color = control == feedback_ ? brand::preview : panel;
        SetTextColor(dc, control == feedback_ ? muted : ink);
        SetBkColor(dc, color);
        SetDCBrushColor(dc, color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_MEASUREITEM: {
        auto* item = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item->CtlID == listId) {
            item->itemHeight = u(historyRowHeight);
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
            show(!IsWindowVisible(window_) || IsIconic(window_));
            return 0;
        }
        if (auto target = outsideWindow(window_)) previous_ = target;
        if (id == queueHotkey) pasteQueue();
        else if (id > pasteSlotHotkey && id <= pasteSlotHotkey + 9) pasteSlot(id - pasteSlotHotkey);
        else if (id > saveSlotHotkey && id <= saveSlotHotkey + 9) bindCurrent(id - saveSlotHotkey);
        return 0;
    }
    case revealMessage:
        show(false);
        return 0;
    case trayMessage:
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) show(true);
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
        if (id == searchId && event == EN_CHANGE && searchOpen_) rebuildList();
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
        for (auto font : {font_, strong_, small_}) if (font) DeleteObject(font);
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
    app.show(false);
    MSG message{};
    int result;
    while ((result = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        if (app.handleInput(message)) continue;
        if (IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    return result == -1 ? 1 : static_cast<int>(message.wParam);
}

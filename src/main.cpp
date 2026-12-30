#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>

// Instantiate the accessibility service GUIDs in this translation unit.
#include <initguid.h>
#include <oleacc.h>
#undef INITGUID
#include <guiddef.h>

#include "brand.h"
#include "controls.h"
#include "content_jobs.h"
#include "clipboard.h"
#include "database_privacy.h"
#include "database_check.h"
#include "dialog.h"
#include "dusk_icons.h"
#include "favorites.h"
#include "group_tree.h"
#include "group_scroll.h"
#include "history_writer.h"
#include "clipboard_monitor.h"
#include "list_scroll.h"
#include <unordered_map>
#include "markdown.h"
#include "note_snapshot.h"
#include "note_watch.h"
#include "paste_target.h"
#include "pocket_layout.h"
#include "rail_motion.h"
#include "sea_badges.h"
#include "store.h"
#include "search.h"
#include "thumbnails.h"
#include "text_preview.h"
#include "update_install.h"
#include "update_work.h"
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
#include <type_traits>
#include <utility>
#include <vector>

namespace clipnest {
namespace {

using namespace brand;

// Share the singleton identity with builds published under the previous name.
constexpr wchar_t windowClass[] = L"ClipNest.Palette.1";
constexpr wchar_t railClass[] = L"CopiPop.Rail";
constexpr wchar_t instanceMutex[] = L"Local\\ClipNest.Palette.1";
constexpr UINT trayMessage = WM_APP + 1;
constexpr UINT revealMessage = WM_APP + 2;
constexpr UINT updateReadyMessage = WM_APP + 3;
constexpr UINT thumbnailsReadyMessage = WM_APP + 4;
constexpr UINT imageReadyMessage = WM_APP + 5, searchReadyMessage = WM_APP + 6;
constexpr UINT historyReadyMessage = WM_APP + 7, notesReadyMessage = WM_APP + 8;
constexpr UINT captureFailureMessage = WM_APP + 9, textReadyMessage = WM_APP + 10;
constexpr int privacyId = 297, pauseId = 298, clearTemporaryId = 299;
constexpr int textPreviousId = 295, textNextId = 296;
constexpr UINT_PTR captureTimer = 1;
constexpr UINT_PTR pasteTimer = 2;
constexpr UINT_PTR updateCheckTimer = 3;
constexpr UINT_PTR updateApplyTimer = 4;
constexpr UINT updateCheckInterval = 30 * 60 * 1000;
constexpr int thumbnailSize = 37;
constexpr int closeSearchId = 281, optionsId = 282;
constexpr int defaultWidth = 1156, defaultHeight = 704;
constexpr int expandId = 226, minimizeId = 227, maximizeId = 228, closeId = 229;
constexpr int newMarkdownId = 219, editMarkdownId = 220;
constexpr UINT_PTR feedbackTimer = 5, resultTimer = 8;
constexpr UINT_PTR notesTimer = 6;
constexpr UINT_PTR dragTimer = 7;
constexpr UINT_PTR railTimer = 9;
constexpr int railHostId = 107;
constexpr int openNotesId = 270, changeNotesId = 271, locateNoteId = 272, syncNotesId = 273;
constexpr int createGroupId = 274, renameGroupId = 275, deleteGroupId = 276;
constexpr int groupTreeId = 277, childGroupId = 279, addGroupId = 280;
constexpr int queueHotkey = 2, pasteSlotHotkey = 10, saveSlotHotkey = 30;
constexpr OpenHotkey backKey{MOD_CONTROL | MOD_ALT | MOD_SHIFT, 'B'};
constexpr int retryQueueId = 291, backQueueId = 292, skipQueueId = 293, clearQueueId = 294;
enum class OutputMode { Paste, Copy, CopyAndHide };
constexpr int settingsId = 287, featureId = 288, recoveryId = 289, undoFavoriteId = 290;
enum class Page { Resume, History, Favorites };
constexpr int searchId = 101, listId = 106;
constexpr int emptyActionId = 283, filterSummaryId = 284, filtersId = 285, showFavoritesId = 286;
constexpr int newId = 201, moreId = 202, pasteId = 203, plainId = 204, editId = 205, pinId = 206;
constexpr int copyId = 207, joinId = 208, queueId = 209, eraseId = 210, exportId = 211,
              importId = 212, helpId = 213, exitId = 214, showHistoryId = 215,
              newestId = 216, oldestId = 217, titleSortId = 218, upgradeId = 221,
              historyId = 222, favoritesId = 223, searchMenuId = 224, clearFiltersId = 225,
              bindId = 230, unbindId = 250, typeFilterId = 300, timeFilterId = 320, folderMenuId = 400;

struct FilterKind { const wchar_t* name; Kind kind; };
constexpr std::array<FilterKind, 8> kinds{{
    {L"文本", Kind::Text}, {L"链接", Kind::Link}, {L"图片", Kind::Image}, {L"文件", Kind::Files},
    {L"富文本", Kind::RichText}, {L"邮箱", Kind::Email}, {L"颜色", Kind::Color}, {L"Markdown", Kind::Markdown}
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


std::wstring trim(std::wstring value) {
    const auto start = value.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos) return {};
    return value.substr(start, value.find_last_not_of(L" \t\r\n") - start + 1);
}

std::wstring oneLine(std::wstring_view value, size_t limit = 175) {
    std::wstring result(value.substr(0, limit));
    if (!result.empty() && IS_HIGH_SURROGATE(result.back())) result.pop_back();
    for (auto& ch : result) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
    return result;
}

std::wstring bodyTitle(std::wstring_view body, Kind kind) {
    const auto start = body.find_first_not_of(L" \r\n\t");
    if (start == body.npos) return {};
    body.remove_prefix(start);
    auto title = trim(oneLine(body.substr(0, body.find_first_of(L"\r\n")), 90));
    if (kind == Kind::Markdown) {
        const auto hashes = title.find_first_not_of(L'#');
        if (hashes >= 1 && hashes <= 6 && title[hashes] == L' ') title = trim(title.substr(hashes + 1));
    }
    return title;
}


std::wstring formatTime(int64_t copied, const wchar_t* pattern) {
    if (copied <= 0 || copied > 32535215999LL) return {};
    const auto raw = static_cast<std::time_t>(copied);
    std::tm local{};
    if (localtime_s(&local, &raw)) return {};
    wchar_t output[48]{};
    return std::wcsftime(output, std::size(output), pattern, &local) ? output : L"";
}

std::wstring expandSnippet(std::wstring_view text) {
    const auto now = std::time(nullptr);
    const auto date = formatTime(now, L"%Y-%m-%d");
    const auto time = formatTime(now, L"%H:%M");
    std::wstring result;
    result.reserve(text.size());
    size_t start = 0, pos = 0;
    while ((pos = text.find(L"{{", pos)) != text.npos) {
        const auto key = text.substr(pos, 8);
        const auto* value = key == L"{{date}}" ? &date : key == L"{{time}}" ? &time : nullptr;
        if (!value) { ++pos; continue; }
        result.append(text.substr(start, pos - start)).append(*value);
        if (result.size() >= 16 * 1024 * 1024) return {};
        start = pos += key.size();
    }
    result.append(text.substr(start));
    return result;
}

using ui::drawText;
using ui::fill;
using ui::rounded;

// GDI region coordinates are relative to the device, including on partial repaints.
void clipRounded(HDC dc, int x, int y, int width, int height, int diameter) {
    POINT origin{x, y};
    LPtoDP(dc, &origin, 1);
    if (auto mask = CreateRoundRectRgn(origin.x, origin.y, origin.x + width + 1, origin.y + height + 1,
                                       diameter, diameter)) {
        ExtSelectClipRgn(dc, mask, RGN_AND);
        DeleteObject(mask);
    }
}

void blitPixels(HDC dc, int x, int y, int width, int height, const RGBQUAD* pixels) {
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    SetDIBitsToDevice(dc, x, y, width, height, 0, 0, 0, height, pixels, &info, DIB_RGB_COLORS);
}

// The navigation buttons sit on a known, opaque rail. Composite just their
// backgrounds here; text and icons are still drawn at native resolution.
void drawNavigationSurface(HDC dc, const RECT& bounds, int dpi, COLORREF face, COLORREF focus, bool first) {
    const int width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    if (width <= 0 || height <= 0) return;
    const auto rgb = [](COLORREF c) -> RGBQUAD { return {GetBValue(c), GetGValue(c), GetRValue(c), 0}; };
    std::vector<RGBQUAD> pixels(static_cast<size_t>(width) * height, rgb(bayRail));
    const auto layer = [&](int inset, int diameter, COLORREF color, bool mount = false) {
        const int span = width - 2 * inset, rows = height - 2 * inset;
        if (span <= 0 || rows <= 0) return;
        const int d = std::clamp(diameter, 0, std::min(span, rows));
        const auto solid = rgb(color);
        // Sample only the arc. Half-pixel radii at fractional scales are
        // retained by measuring distances in half-subpixel units.
        constexpr int samples = 32, total = samples * samples;
        const int radius = d * samples;
        // Both buttons share one white capsule. Their adjacent edges are
        // flat, including during the slide, but the selection stays round.
        for (int dyRow = 0; dyRow < rows; ++dyRow) {
            const int back = rows - 1 - dyRow;
            const int y = mount ? (first ? dyRow : back) : (std::min)(dyRow, back);
            auto* row = pixels.data()+(inset + dyRow)*width + inset;
            // An odd diameter places the tangent inside the last corner
            // pixel on both axes, including the inner edge of the focus ring.
            const int corner = 2 * y < d ? (d + 1) / 2 : 0;
            int x = 0;
            for (; x < corner; ++x) {
                const int dx = radius - 2 * x * samples, dy = radius - 2 * y * samples;
                if (dx * dx + dy * dy <= radius * radius) break;
                const int nearX = std::max(0, dx - 2 * samples);
                const int nearY = std::max(0, dy - 2 * samples);
                if (nearX * nearX + nearY * nearY >= radius * radius) continue;
                int covered = 0;
                for (int j = 1; j < 2 * samples; j += 2) {
                    const int limit = radius * radius - (dy - j) * (dy - j);
                    for (int i = 1; i < 2 * samples; i += 2)
                        covered += (dx - i) * (dx - i) <= limit;
                }
                const auto blend = [covered](int bg, int fg) {
                    return static_cast<BYTE>((bg * (total - covered) + fg * covered + total / 2) / total);
                };
                const auto bg = row[x];
                row[x] = row[span - 1 - x] = {blend(bg.rgbBlue, solid.rgbBlue), blend(bg.rgbGreen, solid.rgbGreen),
                                              blend(bg.rgbRed, solid.rgbRed), 0};
            }
            if (x < span - x) std::fill(row + x, row + span - x, solid);
        }
    };
    const int pad = MulDiv(6, dpi, 96);
    layer(0, height, panel, true);
    if (face != panel) layer(pad, height - 2 * pad, face);
    if (focus != CLR_INVALID) {
        const int inset = pad + MulDiv(2, dpi, 96);
        layer(inset, height - 2 * inset, focus);
        layer(inset + 1, height - 2 * inset - 2, face);
    }
    blitPixels(dc, bounds.left, bounds.top, width, height, pixels.data());
}

constexpr UINT centered = DT_SINGLELINE | DT_CENTER | DT_VCENTER | DT_NOPREFIX;


ui::Icon kindIcon(Kind kind) {
    switch (kind) {
    case Kind::Markdown: return ui::Icon::Markdown;
    case Kind::RichText: return ui::Icon::RichText;
    case Kind::Link:     return ui::Icon::Link;
    case Kind::Color:    return ui::Icon::Color;
    case Kind::Image:    return ui::Icon::Image;
    case Kind::Files:    return ui::Icon::Files;
    case Kind::Email:    return ui::Icon::Mail;
    default:             return ui::Icon::Text;
    }
}

sea::Badge badgeFor(Kind kind) {
    const auto badge = [kind](COLORREF surface, COLORREF tone) -> sea::Badge {
        return {surface, tone, L"", true, sea::BadgeMark::Vector, kindIcon(kind)};
    };
    switch (kind) {
    case Kind::Image: case Kind::Text: return badge(mintKey, mintKeyInk);
    case Kind::Link: case Kind::Email: return badge(blueKey, blueKeyInk);
    case Kind::Files: case Kind::Color: return badge(bayGroup, gold);
    default: return badge(bayGroup, iconInk);
    }
}

std::wstring imageDescription(const ImageInfo& image) {
    wchar_t size[48]{};
    if (image.bytes >= 1024 * 1024)
        swprintf_s(size, L"%.2f MB", image.bytes / 1048576.0);
    else swprintf_s(size, L"%.1f KB", image.bytes / 1024.0);
    return std::to_wstring(image.width) + L" × " + std::to_wstring(image.height) + L"  ·  " + size;
}

struct HistoryRow {
    uint64_t id;
    std::wstring title, subtitle, stamp;
    bool pinned;
    Kind kind;
    sea::Badge badge;
    uint64_t revision;
};

struct HistoryViewport {
    int rowOffset = 0;
    int height = 0;
    int wheelRemainder = 0;
    int hover = -1;
    HDC buffer = nullptr;
    HBITMAP bitmap = nullptr;

    ~HistoryViewport() { releaseBuffer(); }

    void releaseBuffer() {
        if (buffer) DeleteDC(std::exchange(buffer, nullptr));
        if (bitmap) DeleteObject(std::exchange(bitmap, nullptr));
    }
};

// Each optical size is a separate frame of resource 101. Do not stretch a
// shared 32px icon down to the notification area or up to a high-DPI rail.
struct ReleaseIcon {
    void operator()(HICON icon) const noexcept { DestroyIcon(icon); }
};
using OwnedIcon = std::unique_ptr<std::remove_pointer_t<HICON>, ReleaseIcon>;

OwnedIcon appIcon(int pixels) {
    HICON icon = nullptr;
    if (FAILED(LoadIconWithScaleDown(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101),
                                     pixels, pixels, &icon))) return {};
    return OwnedIcon(icon);
}

class App {
public:
    explicit App(std::filesystem::path folder) : store_(folder), thumbnails_(std::move(folder)) {}
    bool open() { return store_.open(); }
    void startMonitoring();
    auto encryptionRequest() const { return pendingEncryption_; }
    HWND create(HINSTANCE instance);
    int nextMessage(MSG& message);
    bool handleInput(const MSG& message);
    void show(Page page = Page::Resume);

private:
    friend struct AppTests;
    static LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK historyProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                        UINT_PTR subclass, DWORD_PTR context);
    LRESULT process(UINT message, WPARAM wParam, LPARAM lParam);
    int u(int px) const { return MulDiv(px, dpi_, 96); }
    HWND child(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int id = 0, HWND parent = nullptr);
    bool initialize();
    void refreshIcons();
    void fonts();
    void layout();
    static LRESULT CALLBACK railProc(HWND rail, UINT message, WPARAM wParam, LPARAM lParam);
    void layoutRail();
    void positionRail();
    void advanceRail(RailMotion::Time now = RailMotion::Clock::now());
    bool pollRailMessage(MSG& message);
    void drawRail(HDC dc);
    COLORREF railTint(COLORREF tone, COLORREF base = bayRail) const;
    bool overRail(POINT screen) const;
    bool pointerOnRail() const;
    void trackRail(const MSG& message);
    void cancelRailTimer();
    void scheduleRail(bool inside);
    void setRailOpen(bool open, bool animate = false);
    bool railControl(HWND control) const;
    void draw(HDC dc);
    void setExpanded(bool expanded);
    void paintScrollThumb(HDC dc, const RECT& area);
    void scrollToPointer(int y);
    bool drawItem(const DRAWITEMSTRUCT& draw);
    void drawHistoryRow(HDC dc, const RECT& area, size_t index, bool highlighted, bool focused = false);
    void drawSearchLabel(HDC dc, HFONT font, COLORREF color, const std::wstring& text, RECT area) const;
    bool scrollHistory(WPARAM wParam);
    void paintHistory(HDC print = nullptr);
    void alignHistory(int pointerY = -1);
    void notifyTray(bool add);
    void updateOpenKeyLabels(bool update);
    std::wstring applyOpenKeys(const OpenHotkeys& next);
    void status(std::wstring value, bool problem = false);
    void rebuildCollections();
    void refreshLibrary();
    void selectPage(Page page, bool newest = false);
    void hideAndReturnFocus();
    void rememberFavorites();
    void restoreFavoriteScroll();
    void refreshTree();
    void groupMenu(POINT screen);
    LRESULT treeNotify(const NMHDR& header);
    void trackGroupDrag(POINT point, bool release);
    void endGroupDrag();
    void watchNotes();
    bool syncNotes(bool force);
    bool applyNotes(bool force, bool retry, NoteSnapshot* snapshot);
    void rebuildList(uint64_t select = 0);
    void openSearch();
    void closeSearch();
    void resetFilters();
    void updateFilters();
    void selectRow(int index, bool keepMultiple = false);
    int hitRow(POINT pt) const;
    void focusList();
    void preview();
    void layoutText();
    void updateTextNavigation();
    void navigateText(int delta, bool byPage);
    void revealMatch();
    const Clip* find(uint64_t id) const;
    uint64_t current() const;
    std::vector<uint64_t> selectedIds() const;
    void navigate(int delta);
    void capture(bool notification = true);
    void privacyTick();
    bool applyPolicy(const PrivacyPolicy& next);
    void privacySettings(HWND owner);
    void clearPrivatePreview();
    void refreshPrivacy();
    uint64_t newestClip() const;
    const Clip* display(uint64_t id) const;
    const Clip* maskClip(const Clip& saved);
    void captureFailed(ClipboardMonitor::Failure reason);
    void collectHistory(bool drain = false);
    void doCommand(int command);
    void actions(HWND anchor, bool forSelection, bool tray = false, bool onlyFilters = false);
    void edit(bool create, bool markdown = false);
    void pasteSelection(bool plain, bool merge);
    void copyClip(uint64_t id, bool hideAfterCopy);
    void publish(Payload payload, DWORD observed, PasteTarget target, uint64_t queued = 0,
                 OutputMode mode = OutputMode::Paste);
    void queueMenu(HMENU menu) const;
    void queueStep(int direction);
    void rememberTarget(HWND candidate);
    void cancelPaste();
    bool payloadFor(uint64_t id, bool plain, Payload& payload, bool queued = false);
    void outputStatus(std::wstring text, bool problem, bool queued = false);
    void finishPaste();
    void bindCurrent(unsigned slot);
    void pasteSlot(unsigned slot, PasteTarget target);
    void pasteQueue(PasteTarget target);
    void report(bool ok, const wchar_t* success, const wchar_t* failure);
    void checkUpdates();
    void downloadUpgrade();
    void handleUpdateResult();

    Store store_;
    PrivacySession privacy_;
    PrivacyPolicy policy_;
    std::optional<DatabaseEncryption> pendingEncryption_;
    std::vector<Clip> temporary_;
    std::unordered_map<uint64_t, Clip> masked_;
    uint64_t maskRevision_ = 0;
    ULONGLONG nextRetentionCheck_ = 0;
    HistoryWriter writer_;
    ClipboardMonitor monitor_;
    CaptureStream fallbackReader_;
    bool refreshPending_ = false;
    std::optional<uint64_t> followFirst_;
    NoteWatch notesWatch_;
    LatestJob<NoteSnapshot> noteReader_;
    std::shared_ptr<const NoteIndex> noteIndex_;
    bool monitoringNotes_ = false, scanPending_ = false, scanRetry_ = false, needsScan_ = false;
    ULONGLONG notesRetryAt_ = 0;
    ImageThumbnails thumbnails_;
    HWND window_ = nullptr;
    HWND search_ = nullptr, list_ = nullptr, body_ = nullptr, feedback_ = nullptr;
    HWND markdown_ = nullptr, edit_ = nullptr, tips_ = nullptr;
    HWND clearSearch_ = nullptr, filters_ = nullptr, filterSummary_ = nullptr;
    HWND emptyAction_ = nullptr, queueButton_ = nullptr;
    bool hasQuery_ = false;
    std::wstring activeFilters_, emptyHint_, lastPreview_;
    ClipSearch searchIndex_;
    LongTextSearch longSearch_;
    LatestJob<PreviewBitmap> imageLoader_;
    bool imagePending_ = false;
    Clip selectedPreview_;
    TextPreview textPreview_;
    bool possibleTail_ = false, movedInText_ = false, highlightMode_ = false;
    HWND textPrevious_ = nullptr, textNext_ = nullptr;
    std::wstring navigationLabel_;
    bool navigationButtons_ = false;
    uint64_t lastPreviewId_ = 0;
    int markdownWidth_ = 0, measuredWidth_ = 0, measuredHeight_ = 0, measuredDpi_ = 0;
    bool rendered_ = false, sourceMode_ = false, multiple_ = false;
    std::optional<bool> lastMultiMode_, lastPinned_;
    bool feedbackProblem_ = false;
    std::wstring feedbackText_;
    HWND findButton_ = nullptr, addNote_ = nullptr, copy_ = nullptr, options_ = nullptr;
    HWND history_ = nullptr, favorites_ = nullptr, more_ = nullptr, paste_ = nullptr, pin_ = nullptr;
    HWND upgrade_ = nullptr, expand_ = nullptr, feature_ = nullptr;
    std::array<HWND, kinds.size() + 1> typeButtons_{};
    std::array<size_t, kinds.size() + 1> typeCounts_{};
    std::set<uint64_t> featured_;
    size_t featuredCount_ = 0;
    HWND minimize_ = nullptr, maximize_ = nullptr, close_ = nullptr;
    PasteTarget previous_;
    ui::ResultTip resultTip_;
    bool backRegistered_ = false;
    HFONT font_ = nullptr, strong_ = nullptr, small_ = nullptr, heading_ = nullptr;
    HFONT wordmark_ = nullptr, glyph_ = nullptr, glyphSmall_ = nullptr, bodyFont_ = nullptr;
    HFONT section_ = nullptr, rowFont_ = nullptr, tileFont_ = nullptr;
    OwnedIcon railIcon_, windowIcon_, smallIcon_, trayIcon_;
    HBITMAP image_ = nullptr;
    uint64_t imageId_ = 0;
    ImageInfo imageInfo_{};
    UINT taskbarCreated_ = 0;
    NOTIFYICONDATAW tray_{};
    OpenHotkeys openKeys_ = defaultOpenKeys;
    std::array<bool, 2> registeredKeys_{};
    RECT listBox_{}, previewBox_{}, imageBox_{}, rail_{}, sidebar_{}, searchBox_{};
    ui::PocketLayout pocket_;
    RECT card_{};
    int groupTop_ = 0, footerTop_ = 0, toolbarBottom_ = 0, actionsLeft_ = 0;
    size_t pinnedCount_ = 0;
    uint64_t lastUnpinned_ = 0;
    bool searching_ = false;
    RECT scrollThumb_{};
    int thumbGrab_ = -1;
    int dpi_ = 96;
    bool busy_ = false, closing_ = false, listen_ = false, hotkeysHealthy_ = true, contentDirty_ = false;
    bool expanded_ = false, favoritesOnly_ = false;
    std::optional<FavoriteView> lastFavorites_;
    GroupTree tree_;
    GroupScroll groupScroll_;
    HWND addGroup_ = nullptr;
    HWND railHost_ = nullptr;
    RailMotion railMotion_;
    RailFrameClock railFrames_;
    bool railOpen_ = false, railPending_ = false, railKeyboard_ = false;
    bool rootOnly_ = false, favoriteLayout_ = true;
    struct GroupDrag {
        POINT start{};
        std::vector<uint64_t> clips;
        std::wstring group;
        int row = -1;
        bool active = false;
        HTREEITEM hover = nullptr;
        ULONGLONG since = 0;
    };
    std::optional<GroupDrag> groupDrag_;
    int sort_ = newestId;
    size_t typeFilter_ = 0, timeFilter_ = 0;
    std::wstring folder_, sourceFilter_;
    std::wstring previewTitle_, previewDetails_;
    Kind previewKind_ = Kind::Text;
    std::vector<std::wstring> folders_, sources_;
    std::vector<HistoryRow> visible_;
    std::wstring rowDate_;
    bool rowsAreFavorites_ = false;
    HistoryViewport historyViewport_;
    std::vector<uint64_t> queue_;
    size_t queuePosition_ = 0;
    struct PendingPaste {
        Payload payload;
        PasteTarget target;
        DWORD sequence;
        ULONGLONG deadline;
        uint64_t queued;
        OutputMode mode;
        bool fromPanel;
    };
    std::optional<PendingPaste> pending_;
    UpdateTask updateTask_ = UpdateTask::Idle;
    std::optional<UpdateRelease> availableUpdate_;
    std::shared_ptr<UpdateWork> updateWork_ = std::make_shared<UpdateWork>();
};


LRESULT CALLBACK previewInput(HWND view, UINT message, WPARAM wParam, LPARAM lParam,
                              UINT_PTR subclass, DWORD_PTR) {
    if (message == WM_LBUTTONDBLCLK) {
        const HWND owner = GetParent(view);
        if (GetWindowLongW(GetDlgItem(owner, editId), GWL_STYLE) & WS_VISIBLE)
            PostMessageW(owner, WM_COMMAND, editId, 0);
        return 0;
    }
    if (message == WM_NCDESTROY) RemoveWindowSubclass(view, previewInput, subclass);
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS)
        InvalidateRect(GetParent(view), nullptr, FALSE);
    const auto result = DefSubclassProc(view, message, wParam, lParam);
    // Keep the native selection and keyboard focus without drawing an insertion caret.
    if (GetFocus() == view) {
        GUITHREADINFO gui{sizeof(gui)};
        if (GetGUIThreadInfo(GetCurrentThreadId(), &gui) && gui.hwndCaret == view)
            DestroyCaret();
    }
    return result;
}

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
    // A composited child needs a private window class without CS_PARENTDC.
    WNDCLASSW rail{};
    rail.style = CS_DBLCLKS;
    rail.hInstance = instance;
    rail.hCursor = cls.hCursor;
    rail.lpszClassName = railClass;
    rail.lpfnWndProc = railProc;
    if (!RegisterClassW(&rail) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return nullptr;
    if (!RegisterClassExW(&cls)) return nullptr;
    previous_ = PasteTarget::from(GetForegroundWindow(), nullptr);
    constexpr DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const UINT dpi = GetDpiForSystem();
    auto work = MONITORINFO{sizeof(MONITORINFO)};
    POINT cursor{};
    GetCursorPos(&cursor);
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTOPRIMARY), &work);
    const int width = (std::min)(MulDiv(defaultWidth, dpi, 96), static_cast<int>(work.rcWork.right - work.rcWork.left));
    const int height = (std::min)(MulDiv(defaultHeight, dpi, 96), static_cast<int>(work.rcWork.bottom - work.rcWork.top));
    auto window = CreateWindowExW(WS_EX_CONTROLPARENT, windowClass, L"CopiPop", style,
        work.rcWork.left + (work.rcWork.right - work.rcWork.left - width) / 2,
        work.rcWork.top + (work.rcWork.bottom - work.rcWork.top - height) / 2,
        width, height, nullptr, nullptr, instance, this);
    if (window) ui::themeCaption(window);
    // The monitor under the pointer can have a different scale from the primary.
    if (window && dpi_ != static_cast<int>(dpi)) {
        const int workW = work.rcWork.right - work.rcWork.left, workH = work.rcWork.bottom - work.rcWork.top;
        const int actualW = (std::min)(u(defaultWidth), workW), actualH = (std::min)(u(defaultHeight), workH);
        SetWindowPos(window, nullptr, work.rcWork.left + (workW - actualW) / 2,
            work.rcWork.top + (workH - actualH) / 2, actualW, actualH, SWP_NOACTIVATE | SWP_NOZORDER);
    }
    return window;
}

HWND App::child(DWORD ex, const wchar_t* cls, const wchar_t* title, DWORD style, int id, HWND parent) {
    auto handle = CreateWindowExW(ex, cls, title, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style,
        0, 0, 0, 0, parent ? parent : window_,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), GetModuleHandleW(nullptr), nullptr);
    if (handle && lstrcmpW(cls, L"BUTTON") == 0) SetWindowSubclass(handle, ui::trackButton, id, 0);
    return handle;
}

void App::refreshIcons() {
    // Keep the old handle valid until Windows stops using it.
    const auto replace = [&](OwnedIcon& current, WPARAM kind, int metric) {
        if (auto next = appIcon(GetSystemMetricsForDpi(metric, dpi_))) {
            SendMessageW(window_, WM_SETICON, kind, reinterpret_cast<LPARAM>(next.get()));
            current = std::move(next);
        }
    };
    replace(windowIcon_, ICON_BIG, SM_CXICON);
    replace(smallIcon_, ICON_SMALL, SM_CXSMICON);
    if (auto next = appIcon(u(30))) railIcon_ = std::move(next);
}

bool App::initialize() {
    policy_ = store_.privacy();
    privacy_.configure(policy_);
    dpi_ = static_cast<int>(GetDpiForWindow(window_));
    refreshIcons();
    // One native clipping parent floats above the list and search controls.
    railHost_ = child(WS_EX_CONTROLPARENT | WS_EX_COMPOSITED, railClass, L"", WS_CLIPCHILDREN, railHostId);
    if (!railHost_) return false;
    search_ = child(0, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, searchId);
    SendMessageW(search_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索剪贴板"));
    SendMessageW(search_, EM_SETLIMITTEXT, 256, 0);
    ui::accessibleName(search_, L"搜索剪贴板");
    history_ = child(0, L"BUTTON", L"历史", WS_TABSTOP | BS_OWNERDRAW, historyId, railHost_);
    favorites_ = child(0, L"BUTTON", L"收藏", WS_TABSTOP | BS_OWNERDRAW, favoritesId, railHost_);
    filters_ = child(0, L"BUTTON", L"筛选与排序", WS_TABSTOP | BS_OWNERDRAW, filtersId);
    more_ = child(0, L"BUTTON", L"更多", WS_TABSTOP | BS_OWNERDRAW, moreId);
    filterSummary_ = child(0, L"BUTTON", L"清除筛选", WS_TABSTOP | BS_OWNERDRAW, filterSummaryId);
    options_ = child(0, L"BUTTON", L"快捷键设置", WS_TABSTOP | BS_OWNERDRAW, optionsId, railHost_);
    findButton_ = child(0, L"BUTTON", L"查找 (Ctrl+F)", WS_TABSTOP | BS_OWNERDRAW, searchMenuId);
    clearSearch_ = child(0, L"BUTTON", L"退出查找 (Esc)", WS_TABSTOP | BS_OWNERDRAW, closeSearchId);
    addNote_ = child(0, L"BUTTON", L"新建 Markdown (Ctrl+M)", WS_TABSTOP | BS_OWNERDRAW, newMarkdownId);
    addGroup_ = child(0, L"BUTTON", L"新建分组", WS_TABSTOP | BS_OWNERDRAW, addGroupId, railHost_);
    tree_.window = child(0, WC_TREEVIEWW, L"收藏分组", WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT |
        TVS_FULLROWSELECT | TVS_SHOWSELALWAYS | TVS_NOHSCROLL | TVS_NOTOOLTIPS, groupTreeId, railHost_);
    ui::themeScrollbars(tree_.window);
    TreeView_SetBkColor(tree_.window, bayRail);
    TreeView_SetExtendedStyle(tree_.window, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    for (size_t i = 0; i < typeButtons_.size(); ++i)
        typeButtons_[i] = child(0, L"BUTTON", i ? kinds[i-1].name : L"全部类型",
            WS_TABSTOP | BS_OWNERDRAW, typeFilterId + static_cast<int>(i), railHost_);
    list_ = child(0, L"LISTBOX", L"", WS_TABSTOP | LBS_NOTIFY | LBS_OWNERDRAWFIXED |
        LBS_HASSTRINGS | LBS_EXTENDEDSEL | LBS_NOINTEGRALHEIGHT, listId);
    SetWindowSubclass(list_, historyProc, listId, reinterpret_cast<DWORD_PTR>(this));
    ui::accessibleName(list_, L"剪贴记录");
    body_ = child(0, L"EDIT", L"", WS_TABSTOP | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL | ES_NOHIDESEL);
    ui::themeScrollbars(body_);
    ui::accessibleName(body_, L"正文预览");
    SetWindowSubclass(body_, previewInput, editId, 0);
    textPrevious_ = child(0, L"BUTTON", L"上一处匹配 (Shift+F3)", WS_TABSTOP | BS_OWNERDRAW, textPreviousId);
    textNext_ = child(0, L"BUTTON", L"下一处匹配 (F3)", WS_TABSTOP | BS_OWNERDRAW, textNextId);
    ShowWindow(textPrevious_, SW_HIDE);
    ShowWindow(textNext_, SW_HIDE);
    feedback_ = child(0, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_NOTIFY);
    ShowWindow(feedback_, SW_HIDE);
    upgrade_ = child(0, L"BUTTON", L"升级并重启", WS_TABSTOP | BS_OWNERDRAW, upgradeId);
    ShowWindow(upgrade_, SW_HIDE);
    emptyAction_ = child(0, L"BUTTON", L"新建短语", WS_TABSTOP | BS_OWNERDRAW, emptyActionId);
    queueButton_ = child(0, L"BUTTON", L"设为顺序粘贴队列", WS_TABSTOP | BS_OWNERDRAW, queueId);
    paste_ = child(0, L"BUTTON", L"粘贴", WS_TABSTOP | BS_OWNERDRAW, pasteId);
    copy_ = child(0, L"BUTTON", L"复制", WS_TABSTOP | BS_OWNERDRAW, copyId);
    pin_ = child(0, L"BUTTON", L"收藏", WS_TABSTOP | BS_OWNERDRAW, pinId);
    edit_ = child(0, L"BUTTON", L"编辑 (Ctrl+E)", WS_TABSTOP | BS_OWNERDRAW, editId);
    feature_ = child(0, L"BUTTON", L"置顶", WS_TABSTOP | BS_OWNERDRAW, featureId);
    expand_ = child(0, L"BUTTON", L"放大预览", WS_TABSTOP | BS_OWNERDRAW, expandId);
    minimize_ = child(0, L"BUTTON", L"最小化", BS_OWNERDRAW, minimizeId);
    maximize_ = child(0, L"BUTTON", L"最大化", BS_OWNERDRAW, maximizeId);
    close_ = child(0, L"BUTTON", L"关闭", BS_OWNERDRAW, closeId);
    tips_ = ui::createTips(window_, u(350));
    for (auto control : {more_, options_, feature_, filters_, findButton_, clearSearch_, addNote_, edit_, expand_,
                         addGroup_, minimize_, maximize_, close_, pin_, paste_, filterSummary_, feedback_}) {
        ui::tip(tips_, control, controlText(control).c_str());
    }
    ui::tip(tips_, copy_, L"复制 (Ctrl+C)");
    for (auto button : {textPrevious_, textNext_}) ui::tip(tips_, button, controlText(button).c_str());
    openKeys_ = store_.openHotkeys();
    updateOpenKeyLabels(false);
    ui::tip(tips_, queueButton_, L"设为顺序粘贴队列 (Ctrl+Alt+B 逐条粘贴)");
    fonts();
    layout();
    rebuildCollections();
    rebuildList();
    return true;
}

// Keep desktop integration separate from constructing the native controls.
// A failed window creation must not leave listeners or shortcuts behind.
void App::startMonitoring() {
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    listen_ = monitor_.start(window_, historyReadyMessage, captureFailureMessage, writer_, store_.folder(), &privacy_) ||
              AddClipboardFormatListener(window_) != FALSE;

    constexpr UINT common = MOD_CONTROL | MOD_ALT | MOD_NOREPEAT;
    for (size_t i = 0; i < openKeys_.size(); ++i) {
        const auto key = openKeys_[i];
        registeredKeys_[i] = RegisterHotKey(window_, key.id(), key.modifiers | MOD_NOREPEAT, key.key) != FALSE;
    }
    hotkeysHealthy_ &= RegisterHotKey(window_, queueHotkey, common, 'B') != FALSE;
    // Existing custom page shortcuts always take priority over queue navigation.
    if (openKeys_[0].id() != backKey.id() && openKeys_[1].id() != backKey.id())
        backRegistered_ = RegisterHotKey(window_, backKey.id(), common | MOD_SHIFT, 'B') != FALSE;
    for (int slot = 1; slot <= 9; ++slot) {
        hotkeysHealthy_ &= RegisterHotKey(window_, pasteSlotHotkey + slot, common | MOD_SHIFT, '0' + slot) != FALSE;
        hotkeysHealthy_ &= RegisterHotKey(window_, saveSlotHotkey + slot, common | MOD_SHIFT, VK_F1 + slot - 1) != FALSE;
    }
    if (!listen_) status(L"未能开启剪贴板监听。", true);
    else if (!registeredKeys_[0] || !registeredKeys_[1])
        status(hotkeyName(openKeys_[registeredKeys_[0] ? 1 : 0]) + L" 不可用，请在设置中更换快捷键。", true);
    else if (!hotkeysHealthy_) status(L"部分全局快捷键已被其他软件占用，可以从托盘打开。", true);
    notifyTray(true);
    SetTimer(window_, updateCheckTimer, 1500, nullptr);
    watchNotes();
    syncNotes(false);
    if (store_.recoveryConflict()) status(L"恢复时检测到外部修改，已保留冲突文件。请检查收藏目录中的 .copipop-*.tmp。", true);
    SetTimer(window_, notesTimer, 1000, nullptr);
}

void App::watchNotes() {
    monitoringNotes_ = true;
    noteReader_.cancel();
    scanPending_ = false;
    needsScan_ = true;
    noteIndex_.reset();
    notesWatch_.open(store_.favoritesFolder());
}

bool App::syncNotes(bool force) {
    if (busy_ || groupDrag_) return false;
    const bool retry = store_.pendingRemovals() || (notesRetryAt_ && GetTickCount64() >= notesRetryAt_);
    if (force || !monitoringNotes_) {
        noteReader_.cancel();
        scanPending_ = needsScan_ = false;
        notesWatch_.poll();
        return applyNotes(force, retry, nullptr);
    }
    if (scanPending_) {
        auto ready = noteReader_.take();
        if (!ready) return true;
        scanPending_ = false;
        if (!notesWatch_.signalled() && notesWatch_.active())
            return applyNotes(false, scanRetry_, &*ready);
        // A second save arrived during the read. Invalidate both deltas.
        needsScan_ = true;
    }
    const auto changes = notesWatch_.poll();
    if (!needsScan_ && !changes && !retry) return true;
    const bool full = std::exchange(needsScan_, false) || retry || !changes;
    if (notesWatch_.active() && !store_.recoveryPending()) {
        const auto paths = full ? NoteWatch::Paths{} : *changes;
        scanRetry_ = retry;
        scanPending_ = noteReader_.start(window_, notesReadyMessage,
            [root = store_.favoritesFolder(), previous = noteIndex_, paths](const LatestJob<NoteSnapshot>::Ticket& ticket) {
                return scanNotes(root, previous, paths, [&] { return ticket.cancelled(); });
            });
        if (scanPending_) return true;
    }
    // First run, recovery and volumes without native file notifications.
    return applyNotes(false, retry, nullptr);
}

bool App::applyNotes(bool force, bool retry, NoteSnapshot* snapshot) {
    bool changed = false;
    const bool ok = store_.syncFavorites(changed, force, snapshot);
    noteIndex_ = ok && snapshot ? snapshot->index : nullptr;
    if (monitoringNotes_ && (!notesWatch_.active() || !ok)) {
        notesWatch_.open(store_.favoritesFolder());
        // Cover the gap between scanning a new folder and arming its watch.
        needsScan_ = ok && notesWatch_.active();
    }
    notesRetryAt_ = ok && (!monitoringNotes_ || notesWatch_.active()) ? 0 : GetTickCount64() + 5000;
    if (changed) {
        if (IsWindowVisible(window_)) refreshLibrary();
        else contentDirty_ = true;
    }
    if ((force || changed) && store_.heldCount())
        status(L"多个收藏文件缺失，已暂停移除。请打开「更多 → 收藏恢复」核对。", true);
    else if (!ok && (force || !retry) && !store_.pendingRemovals() && !store_.syncProblem().empty())
        status(store_.syncProblem(), true);
    else if (!ok && (force || !retry) && !store_.pendingRemovals())
        status(store_.recoveryPending() ? L"收藏恢复尚未完成，已暂停文件同步。请检查目录是否可用。" :
               L"部分收藏文件无法同步，请检查文件夹、容量或 UTF-8 编码。", true);
    if (force && store_.pendingRemovals()) status(L"正在确认收藏文件是否已删除。");
    return ok && !store_.pendingRemovals();
}

void App::fonts() {
    const auto make = [this](HFONT& font, int size, int weight, const wchar_t* face) {
        auto fresh = CreateFontW(-u(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
        if (fresh && font) DeleteObject(font);
        if (fresh) font = fresh;
    };
    make(font_, textSize, FW_NORMAL, textFace);
    make(strong_, textSize, FW_BOLD, textFace);
    make(small_, 12, FW_NORMAL, textFace);
    make(heading_, 24, FW_BOLD, textFace);
    make(section_, 20, FW_BOLD, textFace);
    make(rowFont_, 15, FW_SEMIBOLD, textFace);
    make(wordmark_, 19, FW_BOLD, L"Segoe UI");
    make(tileFont_, 20, FW_NORMAL, iconFace);
    make(glyph_, 17, FW_NORMAL, iconFace);
    make(glyphSmall_, 12, FW_NORMAL, iconFace);
    make(bodyFont_, readingSize, FW_NORMAL, textFace);
    for (HWND control : {search_, history_, favorites_, more_, list_, body_, feedback_, upgrade_, paste_, pin_, expand_}) {
        auto font = control == feedback_ ? small_ : (control == body_ ? bodyFont_ : font_);
        SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
    }
    SendMessageW(search_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    SendMessageW(body_, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(u(2), u(8)));
    SendMessageW(list_, LB_SETITEMHEIGHT, 0, u(pocket_.rowDip()));
    SendMessageW(tree_.window, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
    TreeView_SetIndent(tree_.window, u(16));
    TreeView_SetItemHeight(tree_.window, u(40));
}

LRESULT CALLBACK App::railProc(HWND rail, UINT message, WPARAM wParam, LPARAM lParam) {
    const HWND owner = GetParent(rail);
    auto* app = reinterpret_cast<App*>(GetWindowLongPtrW(owner, GWLP_USERDATA));
    if (!app) return DefWindowProcW(rail, message, wParam, lParam);
    auto& scroll = app->groupScroll_;
    switch (message) {
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (app->favoritesOnly_ && app->railOpen_ && !app->railMotion_.running() &&
            scroll.press({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)})) {
            app->cancelRailTimer();
            return 0;
        }
        break;
    case WM_MOUSEMOVE:
        scroll.move({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
        break;
    case WM_MOUSELEAVE:
        scroll.leave();
        break;
    case WM_LBUTTONUP:
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (scroll.dragging()) {
            scroll.finish();
            app->scheduleRail(app->pointerOnRail());
            return 0;
        }
        break;
    case WM_DRAWITEM:
    case WM_COMMAND:
    case WM_NOTIFY:
    case WM_CONTEXTMENU:
    case WM_NCHITTEST:
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
    case WM_NCRBUTTONUP:
        // Route frame gestures to the owner. HTTRANSPARENT would expose the search edit below.
        return SendMessageW(owner, message, wParam, lParam);
    case WM_ERASEBKGND:
        return 1;
    case WM_PRINTCLIENT:
        if (wParam) app->drawRail(reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        auto dc = BeginPaint(rail, &paint);
        app->drawRail(dc);
        EndPaint(rail, &paint);
        return 0;
    }
    }
    return DefWindowProcW(rail, message, wParam, lParam);
}

// Check the child's own style even when its parent is hidden in the tray.
void showControl(HWND control, bool visible) {
    if (visible != ((GetWindowLongW(control, GWL_STYLE) & WS_VISIBLE) != 0))
        ShowWindow(control, visible ? SW_SHOWNA : SW_HIDE);
}

void App::layoutRail() {
    const int h = sidebar_.bottom;
    const bool details = railOpen_ || railMotion_.running();
    const int width = details ? pocket_.openWidth : pocket_.strip;
    const int pad = pocket_.railPad;
    const int groupPad = u(pocket_.openWidth < u(190) ? 8 : 13);
    groupTop_ = pocket_.navTop + 2 * pocket_.navHeight + u(pocket_.compact ? 9 : 13);
    footerTop_ = h - u(pocket_.compact ? 59 : 68);
    const int treeTop = groupTop_ + u(pocket_.compact ? 38 : 43);
    const int typeHeight = std::clamp((footerTop_ - treeTop) / static_cast<int>(typeButtons_.size()),
                                     u(26), u(39));
    // Children keep their final widths during the slide, so labels never wrap mid-animation.
    const auto place = [](HWND child, int x, int y, int w, int h, bool visible = true) {
        MoveWindow(child, x, y, w, (std::max)(1, h), FALSE);
        showControl(child, visible);
    };
    place(history_, pad, pocket_.navTop, width - 2 * pad, pocket_.navHeight);
    place(favorites_, pad, pocket_.navTop + pocket_.navHeight, width - 2 * pad, pocket_.navHeight);
    const int settingsPad = (pocket_.strip - pocket_.settingsHeight) / 2;
    place(options_, settingsPad, footerTop_ + u(4), width - 2 * settingsPad, pocket_.settingsHeight);
    place(addGroup_, pocket_.openWidth - groupPad - u(32), groupTop_ + u(4), u(32), u(32), details && favoritesOnly_);
    const int treeWidth = pocket_.openWidth - groupPad;
    const int treeHeight = (std::max)(1, footerTop_ - treeTop - u(5));
    if (!details || !favoritesOnly_) {
        groupScroll_.finish();
        groupScroll_.leave();
    }
    groupScroll_.layout(tree_.window, groupPad, treeTop, treeWidth, treeHeight, dpi_);
    place(tree_.window, groupPad, treeTop, treeWidth, treeHeight, details && favoritesOnly_);
    for (size_t i = 0; i < typeButtons_.size(); ++i) {
        const int y = treeTop + static_cast<int>(i) * typeHeight;
        place(typeButtons_[i], groupPad, y, pocket_.openWidth - 2 * groupPad, typeHeight - u(2),
              details && !favoritesOnly_ && y + typeHeight <= footerTop_);
    }
    positionRail();
}

void App::advanceRail(RailMotion::Time now) {
    if (!railMotion_.running()) return;
    railMotion_.advance(now);
    if (railMotion_.running()) positionRail();
    else {
        railFrames_.stop();
        layoutRail();
    }
}

void App::positionRail() {
    const int compact = pocket_.strip;
    const int width = compact + static_cast<int>(std::lround((pocket_.openWidth - compact) * railMotion_.position()));
    const bool visible = (GetWindowLongW(railHost_, GWL_STYLE) & WS_VISIBLE) != 0;
    const bool show = !expanded_;
    if (width != rail_.right || sidebar_.bottom != rail_.bottom || visible != show) {
        rail_ = {0, 0, width, sidebar_.bottom};
        const UINT visibility = visible == show ? 0 : (show ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
        SetWindowPos(railHost_, HWND_TOP, 0, 0, width, rail_.bottom, SWP_NOACTIVATE | visibility);
    }
    RedrawWindow(railHost_, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE | RDW_ALLCHILDREN);
}

COLORREF App::railTint(COLORREF tone, COLORREF base) const {
    if (!railMotion_.running()) return tone;
    const double opacity = std::clamp((railMotion_.position() - 0.08) / 0.84, 0.0, 1.0);
    const auto blend = [opacity](int src, int dest) { return std::lround(dest + (src - dest) * opacity); };
    return RGB(blend(GetRValue(tone), GetRValue(base)), blend(GetGValue(tone), GetGValue(base)),
               blend(GetBValue(tone), GetBValue(base)));
}

void App::drawRail(HDC dc) {
    const int stroke = (std::max)(1, u(1));
    fill(dc, rail_, bayRail);
    if (railOpen_ || railMotion_.running())
        fill(dc, RECT{rail_.right - stroke, 0, rail_.right, rail_.bottom}, railTint(bayEdge));
    const int brandY = pocket_.navTop / 2;
    DrawIconEx(dc, (pocket_.strip - u(30)) / 2, brandY - u(15), railIcon_.get(), u(30), u(30), 0, nullptr, DI_NORMAL);
    if (!railOpen_ && !railMotion_.running()) return;
    if (favoritesOnly_) {
        const auto thumb = groupScroll_.thumb();
        if (!IsRectEmpty(&thumb)) {
            const auto color = railTint(groupScroll_.dragging() ? selectedInk :
                                        groupScroll_.hot() ? iconInk : outline);
            ui::drawFace(dc, thumb, thumb.right - thumb.left, color, color);
        }
    }
    drawText(dc, pocket_.openWidth < u(190) ? strong_ : wordmark_, railTint(ink), L"CopiPop",
             RECT{pocket_.strip / 2 + u(27), 0, pocket_.openWidth - u(8), 2 * brandY});
    const int x = u(pocket_.openWidth < u(175) ? 9 : 14);
    for (const int top : {footerTop_, groupTop_})
        fill(dc, RECT{x, top, pocket_.openWidth - x, top + stroke}, railTint(bayRule));
    drawText(dc, small_, railTint(muted), favoritesOnly_ ? L"收藏分组" : L"按类型筛选",
             RECT{x + u(12), groupTop_, pocket_.openWidth - u(44), groupTop_ + u(pocket_.compact ? 38 : 43)});
}

void App::layout() {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    const int w = bounds.right, h = bounds.bottom;
    if (favoriteLayout_ != favoritesOnly_) {
        ui::accessibleName(history_, favoritesOnly_ ? L"历史" : L"历史，当前视图");
        ui::accessibleName(favorites_, favoritesOnly_ ? L"收藏，当前视图" : L"收藏");
    }
    favoriteLayout_ = favoritesOnly_;
    const ui::PocketLayout next(w, h, dpi_, expanded_);
    const bool compact = next.compact;
    if (compact != pocket_.compact) {
        alignHistory();
        SendMessageW(list_, LB_SETITEMHEIGHT, 0, u(next.rowDip()));
    }
    pocket_ = next;
    const int split = pocket_.split;
    const auto move = [](HWND control, int x, int y, int width, int height) {
        MoveWindow(control, x, y, (std::max)(1, width), (std::max)(1, height), TRUE);
    };
    const auto place = [&](HWND control, const RECT& r) {
        move(control, r.left, r.top, r.right - r.left, r.bottom - r.top);
    };
    sidebar_ = RECT{0, 0, split, h};
    layoutRail();
    const int listPad = u(13);
    const int header = u(compact ? 54 : 58);
    const int barTop = pocket_.library.top + u(1);
    listBox_ = RECT{pocket_.strip + listPad, barTop + header, split - listPad, pocket_.library.bottom - u(13)};
    const int barCenter = barTop + header / 2;
    searchBox_ = RECT{listBox_.left, barCenter - u(18), listBox_.right, barCenter + u(18)};
    const bool showFilters = !expanded_ && !searching_ && listBox_.right - listBox_.left >= u(210);
    const int ctl = u(compact ? 29 : 32), step = ctl + u(compact ? 2 : 4);
    const int buttonX = listBox_.right - ctl - u(3), buttonY = barCenter - u(16);
    move(filters_, buttonX - 2 * step, buttonY, ctl, u(32));
    showControl(filters_, showFilters);
    move(findButton_, buttonX - step, buttonY, ctl, u(32));
    move(addNote_, buttonX, buttonY, ctl, u(32));
    move(search_, searchBox_.left + u(33), barCenter - u(10), searchBox_.right - searchBox_.left - u(69), u(21));
    move(clearSearch_, searchBox_.right - u(32), barCenter - u(14), u(27), u(28));
    showControl(findButton_, !expanded_ && !searching_);
    showControl(addNote_, !expanded_ && !searching_);
    showControl(search_, !expanded_ && searching_);
    showControl(clearSearch_, !expanded_ && searching_);
    const bool summary = !activeFilters_.empty() && !expanded_;
    if (summary) {
        SIZE size{};
        if (auto dc = GetDC(window_)) {
            const auto old = SelectObject(dc, small_);
            GetTextExtentPoint32W(dc, activeFilters_.c_str(), static_cast<int>(activeFilters_.size()), &size);
            SelectObject(dc, old);
            ReleaseDC(window_, dc);
        }
        const int start = listBox_.left + u(compact ? 2 : 8);
        const int width = std::min<int>(listBox_.right - start, size.cx + u(72));
        move(filterSummary_, start, listBox_.top + u(3), width, u(compact ? 26 : 28));
        listBox_.top += u(compact ? 32 : 34);
    }
    showControl(filterSummary_, summary);
    if (!searching_) listBox_.top += u(compact ? 38 : 42);
    place(list_, listBox_);
    showControl(list_, !expanded_ && !visible_.empty());

    // Leave the reading area uninterrupted. Actions are anchored below the
    // document (including the search navigator), never on top of the text.
    previewBox_ = RECT{split, 0, w, h};
    card_ = pocket_.paper;
    imageBox_ = pocket_.content;
    toolbarBottom_ = pocket_.toolsBottom;
    layoutText();
    move(upgrade_, w - u(248), u(3), u(110), u(26));
    move(minimize_, w - u(126), u(1), u(40), u(28));
    move(maximize_, w - u(86), u(1), u(40), u(28));
    move(close_, w - u(46), u(1), u(40), u(28));
    place(emptyAction_, pocket_.emptyAction);
    place(paste_, pocket_.paste);
    for (auto control : {copy_, queueButton_}) place(control, pocket_.copy);

    const int side = u(compact ? 30 : 33);
    const int toolY = (card_.top + toolbarBottom_ - side) / 2;
    int x = card_.right - u(compact ? 12 : 17);
    const auto tool = [&](HWND control) {
        x -= side;
        move(control, x, toolY, side, side);
        x -= u(compact ? 1 : 2);
    };
    tool(pin_);
    if (favoritesOnly_) tool(feature_);
    tool(edit_);
    tool(expand_);
    tool(more_);
    actionsLeft_ = x;
    const int left = imageBox_.left;
    if (expanded_)
        move(feedback_, left, toolY + u(5), actionsLeft_ - left - u(5), u(24));
    else
        move(feedback_, left, imageBox_.top - u(33), imageBox_.right - left, u(25));
    InvalidateRect(window_, nullptr, FALSE);
}

bool App::overRail(POINT screen) const {
    return !expanded_ && !IsIconic(window_) && ScreenToClient(window_, &screen) && PtInRect(&rail_, screen);
}

bool App::pointerOnRail() const {
    POINT screen{};
    if (!GetCursorPos(&screen) || !overRail(screen)) return false;
    // A menu or another application's window may cover this part of the panel.
    const HWND hit = WindowFromPoint(screen);
    return hit == window_ || IsChild(window_, hit);
}

bool App::railControl(HWND control) const {
    return control == tree_.window || control == addGroup_ ||
           std::find(typeButtons_.begin(), typeButtons_.end(), control) != typeButtons_.end();
}

void App::trackRail(const MSG& message) {
    if (expanded_ || groupDrag_ || groupScroll_.dragging()) return;
    switch (message.message) {
    case WM_MOUSEMOVE:
    case WM_NCMOUSEMOVE: {
        if (message.hwnd != window_ && !IsChild(window_, message.hwnd)) return;
        const bool inside = overRail(message.pt);
        if (inside) {
            railKeyboard_ = false;
            // Buttons track leave themselves. Include the draggable header and tree scrollbar.
            if (message.hwnd == window_ || message.hwnd == railHost_ || message.hwnd == tree_.window) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, message.hwnd};
                if (message.message == WM_NCMOUSEMOVE) track.dwFlags |= TME_NONCLIENT;
                TrackMouseEvent(&track);
            }
        }
        scheduleRail(inside);
        break;
    }
    case WM_MOUSELEAVE:
    case WM_NCMOUSELEAVE:
        if (message.hwnd == window_ || IsChild(window_, message.hwnd)) scheduleRail(pointerOnRail());
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_KEYUP:
        // A mouse click is dispatched before the clicked control receives focus.
        if (railKeyboard_ && (message.message != WM_KEYUP || !railControl(GetFocus()))) {
            railKeyboard_ = false;
            scheduleRail(pointerOnRail());
        }
        break;
    }
}

void App::cancelRailTimer() {
    if (std::exchange(railPending_, false)) KillTimer(window_, railTimer);
}

void App::scheduleRail(bool inside) {
    // Start once per boundary crossing. Moving between children must not restart the delay.
    if (inside == railOpen_ || expanded_ || groupDrag_ || groupScroll_.dragging() || railKeyboard_) cancelRailTimer();
    else if (!railPending_) {
        const UINT delay = railMotion_.running() ? 45 : (inside ? 95 : 165);
        railPending_ = SetTimer(window_, railTimer, delay, nullptr) != 0;
    }
}

void App::setRailOpen(bool open, bool animate) {
    cancelRailTimer();
    railKeyboard_ = false;
    if ((open == railOpen_ && (!railMotion_.running() || animate)) || (open && expanded_)) return;
    if (!open && railControl(GetFocus()) && GetActiveWindow() == window_) focusList();
    railOpen_ = open;
    BOOL effects = TRUE;
    if (animate) SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &effects, 0);
    railMotion_.start(open, animate && effects);
    if (railMotion_.running()) railFrames_.start(window_);
    else railFrames_.stop();
    if (IsIconic(window_)) return; // WM_SIZE lays out the compact rail on restore.
    layoutRail();
    if (open) refreshTree();
}

void App::setExpanded(bool expanded) {
    if (expanded == expanded_ || (expanded && !current())) return;
    if (expanded) setRailOpen(false);
    expanded_ = expanded;
    SetWindowTextW(expand_, expanded ? L"还原预览" : L"放大预览");
    ui::tip(tips_, expand_, expanded ? L"还原预览" : L"放大预览", true);
    layout();
    preview();
    if (expanded) SetFocus(expand_);
    else focusList();
}

void App::draw(HDC dc) {
    RECT bounds{};
    GetClientRect(window_, &bounds);
    fill(dc, bounds, bayRail);
    const int left = imageBox_.left, right = imageBox_.right;
    const bool compact = pocket_.compact;
    // The notch projects into the gutter, so the two panes read as a pair.
    const bool pageVisible = RectVisible(dc, &previewBox_) != FALSE;
    if (pageVisible) {
        RECT shadow = card_;
        OffsetRect(&shadow, 0, u(2));
        ui::drawFace(dc, shadow, u(54), bayEdge, bayEdge, ui::FaceStyle::Page);
        ui::drawFace(dc, card_, u(54), panel, panel, ui::FaceStyle::Page);
        if (!policy_.active() && !expanded_)
            drawText(dc, small_, brand::danger, policy_.recording ? L"记录已暂停" : L"记录已关闭",
                     RECT{left, 0, right - u(135), u(32)});
    }
    if (!expanded_ && RectVisible(dc, &pocket_.library)) {
        ui::drawFace(dc, pocket_.library, u(46), fieldSurface, bayEdge);
        const int cy = (searchBox_.top + searchBox_.bottom) / 2;
        if (searching_) {
            ui::drawFace(dc, searchBox_, u(32), panel, GetFocus() == search_ ? accentInk : line);
            ui::drawIcon(dc, ui::Icon::Search, {searchBox_.left, searchBox_.top,
                         searchBox_.left + u(35), searchBox_.bottom}, u(17), muted);
        } else {
            const std::wstring label = !folder_.empty() ? std::filesystem::path(folder_).filename().wstring() :
                rootOnly_ ? L"未分组" : favoritesOnly_ ? L"全部收藏" : L"历史记录";
            const bool narrow = listBox_.right - listBox_.left < u(265);
            const auto face = narrow ? strong_ : section_;
            const auto count = std::to_wstring(visible_.size());
            SIZE size{};
            const auto old = SelectObject(dc, face);
            GetTextExtentPoint32W(dc, label.c_str(), static_cast<int>(label.size()), &size);
            SelectObject(dc, old);
            const int x = listBox_.left + u(compact ? 2 : 8);
            const int badgeWidth = u(15 + static_cast<int>(count.size()) * 8);
            const int tools = u(compact ? 109 : 121);
            const int end = std::min<int>(x + size.cx + u(2), listBox_.right - tools - badgeWidth);
            drawText(dc, face, ink, label, {x, cy - u(17), end, cy + u(17)});
            const RECT tag{end + u(7), cy - u(10), end + u(7) + badgeWidth, cy + u(11)};
            ui::drawFace(dc, tag, u(22), mintKey, mintKey);
            drawText(dc, small_, mintKeyInk, count, tag, centered);
            if (!visible_.empty()) {
                const int center = listBox_.top - u(compact ? 22 : 24);
                const std::wstring group = featuredCount_ ? L"已置顶 " + std::to_wstring(featuredCount_) :
                    !favoritesOnly_ && sort_ == newestId ? L"最近复制" : L"全部条目";
                if (featuredCount_) ui::drawIcon(dc, ui::Icon::Pin, {x, center - u(10), x + u(16), center + u(10)}, u(14), muted);
                const int start = x + u(featuredCount_ ? 20 : 0);
                drawText(dc, small_, muted, group, {start, center - u(10), listBox_.right, center + u(10)});
                const int rule = start + u(featuredCount_ ? 80 : 62);
                fill(dc, {rule, center, listBox_.right - u(8), center + 1}, bayEdge);
            }
        }
        if (visible_.empty()) {
            const int mid = (listBox_.top + listBox_.bottom) / 2;
            const int center = (listBox_.left + listBox_.right) / 2;
            const RECT tag{center - u(34), mid - u(49), center + u(34), mid + u(17)};
            ui::drawFace(dc, tag, u(56), bayRail, bayEdge);
            const bool noHits = hasQuery_ || typeFilter_ || timeFilter_ || !sourceFilter_.empty();
            ui::drawIcon(dc, noHits ? ui::Icon::Search : ui::Icon::PocketCat, tag, u(noHits ? 29 : 48), ink, accent);
            const auto help = noHits ? L"没有匹配项" : favoritesOnly_ ? L"这组还没有收藏" : L"暂无记录";
            drawText(dc, strong_, ink, help, {listBox_.left, mid + u(24), listBox_.right, mid + u(50)}, centered);
        }
    }
    if (!pageVisible) return;
    const int barTop = card_.top;
    // Keep the shortcut visible when it fits without crowding the action keys.
    if (emptyHint_.empty() && !multiple_ && pocket_.copy.left - left >= u(110)) {
        const int y = (pocket_.paste.top + pocket_.paste.bottom) / 2;
        const RECT key{left + u(18), y - u(12), left + u(68), y + u(12)};
        drawText(dc, small_, muted, L"按", {left, key.top, key.left, key.bottom});
        ui::drawFace(dc, key, u(14), fieldSurface, bayEdge);
        drawText(dc, small_, muted, L"Enter", key, centered);
        drawText(dc, small_, muted, L"粘贴", {key.right + u(6), key.top, pocket_.copy.left, key.bottom});
    }
    if (expanded_) {
        if (feedbackText_.empty()) drawSearchLabel(dc, strong_, ink, previewTitle_,
            RECT{left,barTop,actionsLeft_-u(8),toolbarBottom_});
    } else {
        if (actionsLeft_ - left >= u(72)) {
            ui::drawIcon(dc, favoritesOnly_ ? ui::Icon::Favorite : ui::Icon::History,
                         {left, barTop, left + u(18), toolbarBottom_}, u(17), gold, gold);
            drawText(dc, strong_, ink, favoritesOnly_ ? L"收藏" : L"历史",
                     RECT{left+u(24),barTop,left+u(55),toolbarBottom_});
            if (actionsLeft_ - left >= u(118)) {
                const auto where = !folder_.empty() ? std::filesystem::path(folder_).filename().wstring() :
                    favoritesOnly_ ? (rootOnly_ ? L"未分组" : L"全部收藏") :
                    typeFilter_ ? kinds[typeFilter_-1].name : L"全部类型";
                ui::drawIcon(dc, ui::Icon::Branch, {left+u(55),barTop,left+u(70),toolbarBottom_}, u(13), muted);
                drawText(dc, small_, muted, where, RECT{left+u(76),barTop,actionsLeft_-u(7),toolbarBottom_});
            }
        }
        if (emptyHint_.empty()) {
            const int titleY = toolbarBottom_ + u(compact ? 24 : 20);
            drawSearchLabel(dc, compact ? section_ : heading_, ink, previewTitle_,
                RECT{left,titleY-u(18),right,titleY+u(18)});
            if (!previewDetails_.empty() && feedbackText_.empty()) {
                const int y = toolbarBottom_ + u(52);
                ui::drawIcon(dc, kindIcon(previewKind_), {left,y-u(11),left+u(19),y+u(11)}, u(17));
                drawSearchLabel(dc, small_, muted, previewDetails_, RECT{left+u(25),y-u(11),right,y+u(11)});
            }
        }
    }
    if (!navigationLabel_.empty()) {
        const int labelRight = right - u(navigationButtons_ ? 61 : 0);
        drawText(dc, small_, selectedInk, navigationLabel_,
            RECT{left, imageBox_.top, labelRight, imageBox_.top + u(27)});
    }
    if (image_) {
        BITMAP bitmap{};
        if (GetObjectW(image_, sizeof(bitmap), &bitmap) == sizeof(bitmap)) {
            HDC source = CreateCompatibleDC(dc);
            if (source) {
                auto original = SelectObject(source, image_);
                const auto scale = (std::min)({1.0, double(right - left) / bitmap.bmWidth,
                    double(imageBox_.bottom - imageBox_.top) / bitmap.bmHeight});
                const int width = std::max(1, static_cast<int>(bitmap.bmWidth * scale + 0.5));
                const int height = std::max(1, static_cast<int>(bitmap.bmHeight * scale + 0.5));
                const int x = left + (right - left - width) / 2;
                const int y = imageBox_.top + (imageBox_.bottom - imageBox_.top - height) / 2;
                const auto radius = std::min({u(paneDiameter), width / 4, height / 4});
                const int saved = SaveDC(dc);
                if (saved && radius > 1) clipRounded(dc, x, y, width, height, radius);
                SetStretchBltMode(dc, HALFTONE);
                SetBrushOrgEx(dc, 0, 0, nullptr);
                StretchBlt(dc, x, y, width, height, source, 0, 0, bitmap.bmWidth, bitmap.bmHeight, SRCCOPY);
                if (saved) RestoreDC(dc, saved);
                SelectObject(source, original);
                DeleteDC(source);
            }
        }
    } else if (!emptyHint_.empty()) {
        const int mid = (imageBox_.top + imageBox_.bottom) / 2;
        const RECT symbolBox{left, mid-u(67), right, mid-u(38)};
        ui::drawIcon(dc, hasQuery_ ? ui::Icon::Search : ui::Icon::Inbox, symbolBox, u(30), muted);
        drawText(dc, heading_, ink, previewTitle_, RECT{left, mid-u(32), right, mid+u(2)}, centered);
        drawText(dc, small_, muted, emptyHint_, RECT{left, mid+u(10), right, mid+u(69)},
            DT_CENTER | DT_WORDBREAK | DT_NOPREFIX);
    } else if (GetFocus() == body_ || (markdown_ && GetFocus() == markdown_)) {
        RECT frame = imageBox_;
        InflateRect(&frame, u(6), u(5));
        ui::drawFace(dc, frame, u(fieldDiameter), panel, accentInk);
    }
}

bool App::drawItem(const DRAWITEMSTRUCT& item) {
    HDC dc = item.hDC;
    RECT r = item.rcItem;
    const bool focused = (item.itemState & ODS_FOCUS) && !(item.itemState & ODS_NOFOCUSRECT);
    if (item.CtlType == ODT_BUTTON) {
        const auto id = item.CtlID;
        const bool active = favoritesOnly_ == (id == favoritesId);
        const bool disabled = (item.itemState & ODS_DISABLED) != 0;
        const bool pressed = (item.itemState & ODS_SELECTED) != 0;
        POINT pointer{};
        GetCursorPos(&pointer);
        ScreenToClient(item.hwndItem, &pointer);
        const bool hover = !disabled && PtInRect(&r, pointer);
        const int mid = (r.left + r.right) / 2;
        if (id == historyId || id == favoritesId) {
            const auto color = pressed ? tabTrack : active ? bayNavigation : hover ? hoverSurface : panel;
            RECT surface = r;
            if (railMotion_.running()) {
                fill(dc, r, bayRail);
                surface.right = rail_.right - 2 * pocket_.railPad;
            }
            drawNavigationSurface(dc, surface, dpi_, color, focused ? (active ? selectedInk : accentInk) : CLR_INVALID,
                                  id == historyId);
            const auto tone = active || pressed ? selectedInk : ink;
            ui::drawIcon(dc, id == historyId ? ui::Icon::History : ui::Icon::Favorite,
                         {0, 0, pocket_.strip - 2 * pocket_.railPad, r.bottom}, u(21),
                         active || pressed ? selectedInk : iconInk, active || pressed ? gold : iconDetail);
            if (railOpen_ || railMotion_.running()) {
                const int saved = SaveDC(dc);
                if (saved) IntersectClipRect(dc, 0, 0, surface.right - u(6), r.bottom);
                const auto text = id == historyId ? L"历史" : L"收藏";
                drawText(dc, active ? strong_ : rowFont_, railTint(tone, color), text, RECT{u(50), 0, r.right - u(42), r.bottom});
                const auto count = id == historyId ? store_.items().size() + temporary_.size() : pinnedCount_;
                drawText(dc, small_, railTint(active || pressed ? selectedInk : muted, color), std::to_wstring(count),
                    RECT{r.right-u(50),0,r.right-u(13),r.bottom}, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                if (saved) RestoreDC(dc, saved);
            }
            return true; // The focus ring is composited with the navigation surface.
        } else if (id >= typeFilterId && id < typeFilterId + typeButtons_.size()) {
            const auto index = id - typeFilterId;
            const bool chosen = typeFilter_ == index;
            fill(dc, r, bayRail);
            if (chosen || hover || pressed) {
                const auto tint = railTint(chosen ? bayGroup : hoverSurface);
                rounded(dc, r, u(16), tint, tint);
            }
            const auto tone = railTint(chosen ? accentInk : muted);
            ui::drawIcon(dc, index ? kindIcon(kinds[index-1].kind) : ui::Icon::All,
                         {u(12),0,u(33),r.bottom}, u(17), railTint(chosen ? accentInk : iconInk), railTint(iconDetail));
            drawText(dc, chosen ? strong_ : font_, railTint(chosen ? accentInk : ink),
                index ? kinds[index-1].name : L"全部类型", RECT{u(40),0,r.right-u(36),r.bottom});
            drawText(dc, small_, tone, std::to_wstring(typeCounts_[index]),
                RECT{r.right-u(40),0,r.right-u(11),r.bottom}, DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        } else if (id == addGroupId || id == optionsId) {
            fill(dc, r, bayRail);
            if (id == addGroupId) {
                if (hover || pressed) ui::drawFace(dc, r, u(30), hoverSurface, hoverSurface);
                ui::drawIcon(dc, ui::Icon::FolderAdd, r, u(18), railTint(iconInk), railTint(iconDetail));
            } else {
                const int pad = (pocket_.strip - pocket_.settingsHeight) / 2;
                if (railMotion_.running()) r.right = rail_.right - 2 * pad;
                const auto base = pressed ? tabTrack : hover ? hoverSurface : fieldSurface;
                ui::drawFace(dc, r, r.bottom, base, base);
                ui::drawIcon(dc, ui::Icon::Settings, {0, 0, pocket_.settingsHeight, r.bottom}, u(20), iconInk);
                if (railOpen_ || railMotion_.running())
                    drawText(dc, font_, railTint(ink, base), L"快捷键设置", {u(43), 0, r.right - u(9), r.bottom});
            }
        } else if (id == filterSummaryId) {
            fill(dc, r, fieldSurface);
            const auto base = pressed ? tabTrack : hover ? hoverSurface : blueKey;
            const auto tone = hover || pressed ? selectedInk : blueKeyInk;
            ui::drawFace(dc, r, r.bottom, base, base);
            const auto icon = typeFilter_ ? kindIcon(kinds[typeFilter_ - 1].kind) :
                              timeFilter_ ? ui::Icon::History : !sourceFilter_.empty() ? ui::Icon::Filter : ui::Icon::Folder;
            ui::drawIcon(dc, icon, {u(9), 0, u(24), r.bottom}, u(15), tone, tone);
            drawText(dc, small_, tone, activeFilters_, {u(31), 0, r.right - u(30), r.bottom});
            ui::drawIcon(dc, ui::Icon::Close, {r.right - u(28), 0, r.right - u(5), r.bottom}, u(14), tone);
        } else if (id == pasteId || id == copyId || id == queueId || id == upgradeId || id == emptyActionId) {
            fill(dc, r, id == upgradeId ? bayRail : panel);
            const bool secondary = id == copyId || id == queueId;
            const auto color = disabled ? background : id == upgradeId ? (pressed ? apricotPressed : apricot)
                : secondary ? (pressed ? tabTrack : hover ? hoverSurface : bayRail)
                : pressed ? accentPressed : hover ? accentHover : accent;
            RECT front = r;
            if (id == pasteId && !disabled && !pressed) {
                ui::drawFace(dc, r, r.bottom, accentPressed, accentPressed);
                front.bottom -= u(2);
            }
            ui::drawFace(dc, front, front.bottom, color, color);
            const auto tone = disabled ? muted : secondary ? ink : onAccent;
            if (id == pasteId || secondary) {
                const bool merged = id == pasteId && multiple_;
                const bool raised = hover && !pressed && !disabled;
                const auto mark = id == copyId ? ui::Icon::Copy : id == queueId ? ui::Icon::Queue :
                                  raised ? ui::Icon::PawRaised : ui::Icon::Paw;
                const auto text = id == copyId ? L"复制" : id == queueId ? L"队列" : merged ? L"合并粘贴" : L"粘贴";
                if (merged && pocket_.compact) drawText(dc, strong_, tone, text, r, centered);
                else {
                    const int side = u(id == pasteId ? (raised ? 21 : 18) : 16);
                    const int gap = u(id == pasteId ? 10 : 7);
                    const int left = mid-(side + gap + u(merged ? 58 : 30)) / 2;
                    const int glyph = pressed && id == pasteId ? u(15) : side;
                    ui::drawIcon(dc, mark, {left, 0, left + side, r.bottom}, glyph, tone, tone);
                    drawText(dc, strong_, tone, text, {left + side + gap, 0, r.right - u(4), r.bottom}, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
                }
            } else drawText(dc, strong_, tone, controlText(item.hwndItem), r, centered);
        } else {
            const bool caption = id == minimizeId || id == maximizeId || id == closeId;
            const bool library = id == filtersId || id == newMarkdownId || id == searchMenuId;
            fill(dc, r, caption ? bayRail : library ? fieldSurface : panel);
            const bool starred = id == pinId && lastPinned_.value_or(false);
            const bool selectedTool = (id == featureId && featured_.count(current())) ||
                                      (id == filtersId && !activeFilters_.empty());
            const bool circle = id == pinId || id == newMarkdownId;
            const auto fillTool = [&](COLORREF base) {
                ui::drawFace(dc, r, circle ? r.bottom : u(20), base, base);
            };
            if (hover || pressed) fillTool(id == closeId ? danger : pressed ? tabTrack : hoverSurface);
            else if (id == newMarkdownId) fillTool(mintKey);
            else if (id == pinId) fillTool(starred ? blueKey : stripe);
            else if (selectedTool) fillTool(bayGroup);
            const auto color = disabled ? muted : id == closeId && (hover || pressed) ? panel :
                               starred ? gold : selectedTool || hover ? accentInk :
                               id == newMarkdownId ? mintKeyInk : iconInk;
            ui::Icon icon = ui::Icon::More;
            const wchar_t* symbol = nullptr;
            switch (id) {
            case textPreviousId: symbol = L"\uE70E"; break;
            case textNextId: symbol = L"\uE70D"; break;
            case filtersId: icon = ui::Icon::Filter; break;
            case searchMenuId: icon = ui::Icon::Search; break;
            case newMarkdownId: icon = ui::Icon::Plus; break;
            case editId: icon = ui::Icon::Edit; break;
            case featureId: icon = ui::Icon::Pin; break;
            case pinId: icon = starred ? ui::Icon::Favorite : ui::Icon::FavoriteOutline; break;
            case expandId: icon = expanded_ ? ui::Icon::Collapse : ui::Icon::Expand; break;
            case closeId: case closeSearchId: icon = ui::Icon::Close; break;
            case minimizeId: symbol = L"\uE921"; break;
            case maximizeId: symbol = IsZoomed(window_) ? L"\uE923" : L"\uE922"; break;
            }
            if (symbol) drawText(dc, caption ? glyphSmall_ : glyph_, color, symbol, r, centered);
            else ui::drawIcon(dc, icon, r, u(id == pinId ? 19 : caption ? 15 : 17), color, starred ? gold : iconDetail);
        }
    } else if (item.CtlID == listId) {
        // Native selection and focus messages can arrive several times per
        // click. Composite the final state once through paintHistory's buffer.
        OffsetRect(&r, 0, -historyViewport_.rowOffset);
        InvalidateRect(list_, IsRectEmpty(&r) ? nullptr : &r, FALSE);
        return true;
    } else return false;
    if (focused) {
        const bool primary = item.CtlID == pasteId || item.CtlID == emptyActionId;
        const bool pill = primary || item.CtlID == copyId || item.CtlID == queueId || item.CtlID == optionsId ||
                          item.CtlID == filterSummaryId || item.CtlID == pinId || item.CtlID == newMarkdownId;
        ui::focusRing(dc, r, u(2), pill ? r.bottom - u(4) : u(16), primary ? onAccent : accentInk);
    }
    return true;
}

void App::drawSearchLabel(HDC dc, HFONT font, COLORREF color, const std::wstring& text, RECT area) const {
    const auto& terms = searchIndex_.terms();
    if (!terms.empty() && !text.empty() && area.right > area.left) {
        const auto source = fold(text);
        const auto old = SelectObject(dc, font);
        // Use cumulative extents so the marks stay aligned with proportional
        // fonts. Keep the ellipsis outside the highlight.
        SIZE size{}, dots{};
        int fit = 0;
        std::vector<int> widths(source.size() + 1);
        if (GetTextExtentExPointW(dc, text.data(), static_cast<int>(text.size()), area.right - area.left,
                                  &fit, widths.data() + 1, &size)) {
            if (fit < static_cast<int>(text.size())) GetTextExtentPoint32W(dc, L"...", 3, &dots);
            const auto top = (area.top + area.bottom - size.cy) / 2;
            const auto edge = area.right - dots.cx;
            for (const auto& term : terms) {
                for (auto at = source.find(term); at != source.npos && at < static_cast<size_t>(fit);
                     at = source.find(term, at + term.size())) {
                    const auto end = (std::min)(at + term.size(), static_cast<size_t>(fit));
                    const auto x = area.left + widths[at];
                    const auto right = (std::min)(edge, area.left + widths[end]);
                    if (x < right) fill(dc, RECT{x,top,right,top+size.cy}, searchHit);
                }
            }
        }
        SelectObject(dc, old);
    }
    drawText(dc, font, color, text, area);
}

void App::drawHistoryRow(HDC dc, const RECT& area, size_t index, bool highlighted, bool focused) {
    fill(dc, area, fieldSurface);
    if (index >= visible_.size()) return;
    const auto& row = visible_[index];
    const bool scrolling = static_cast<int>(visible_.size())*u(pocket_.rowDip()) > listBox_.bottom - listBox_.top;
    RECT card = area;
    InflateRect(&card, 0, -u(4));
    if (scrolling) card.right -= u(6);
    const int middle = (area.top + area.bottom) / 2;
    const bool hover = historyViewport_.hover == static_cast<int>(index);
    if (highlighted || hover || focused) {
        const auto surface = highlighted ? selected : hover ? hoverSurface : fieldSurface;
        const auto edge = focused ? accentInk : highlighted ? bayEdge : surface;
        ui::drawFace(dc, card, u(42), surface, edge, ui::FaceStyle::Pocket);
    }
    const bool narrow = card.right - card.left < u(252);
    // Keep images recognizable at all times, including while decoding. The
    // cat marks a selected favorite without replacing its Markdown or payload.
    const bool cat = favoritesOnly_ && highlighted && row.kind != Kind::Image;
    const int size = u(cat ? (pocket_.compact ? 36 : 48) : thumbnailSize);
    const int x = area.left + u(narrow ? 9 : 14), y = middle - size / 2;
    const RECT tile{x, y, x + size, y + size};
    if (cat) {
        ui::drawIcon(dc, ui::Icon::PocketCat, tile, size, ink, accent);
    } else {
        bool image = false;
        if (row.kind == Kind::Image) {
            const int saved = SaveDC(dc);
            if (saved) {
                clipRounded(dc, x, y, size, size, u(22));
                image = thumbnails_.draw(dc, tile, row.id);
                RestoreDC(dc, saved);
            }
        }
        if (highlighted && row.kind != Kind::Image) {
            RECT ears = tile;
            OffsetRect(&ears, 0, -u(hover ? 8 : 6));
            ui::drawIcon(dc, ui::Icon::Ears, ears, size, panel, apricot);
        }
        if (!image) sea::paintBadge(dc, tile, row.badge, highlighted, tileFont_, strong_, railIcon_.get());
    }
    int right = card.right - u(narrow ? 9 : 14);
    const bool saved = row.pinned && !favoritesOnly_;
    const bool pinned = index < featuredCount_;
    const auto hint = highlighted ? selectedMuted : muted;
    const bool stamp = !narrow && !row.stamp.empty();
    if (saved || pinned) {
        const int cy = middle - u(stamp ? 10 : 0);
        ui::drawIcon(dc, saved ? ui::Icon::Favorite : ui::Icon::Pin,
                     {right - u(18), cy - u(9), right, cy + u(9)}, u(15), gold, gold);
        if (pinned && index + 1 == featuredCount_ && index + 1 < visible_.size())
            fill(dc, {card.left + u(9), area.bottom - u(1), card.right - u(9), area.bottom}, bayEdge);
    }
    if (stamp) {
        const int cy = middle + u((saved || pinned) ? 11 : 0);
        drawText(dc, small_, hint, row.stamp, {right - u(45), cy - u(11), right, cy + u(11)},
                 DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        right -= u(52);
    } else if (saved || pinned) right -= u(21);
    const int left = tile.right + u(narrow ? 9 : 12);
    drawSearchLabel(dc, rowFont_, highlighted ? selectedInk : ink, row.title, {left, middle - u(24), right, middle});
    drawSearchLabel(dc, small_, hint, row.subtitle, {left, middle + u(3), right, middle + u(23)});
}

// Keep native selection and keyboard navigation. Only the scrollbar is custom.
void App::paintScrollThumb(HDC dc, const RECT& bounds) {
    const int page = bounds.bottom, row = u(pocket_.rowDip());
    const int total = static_cast<int>(visible_.size()) * row;
    if (page <= 0 || page >= total) {
        scrollThumb_ = {};
        return;
    }
    const int height = std::clamp(MulDiv(page, page, total), (std::min)(page, u(29)), page);
    const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0)) * row + historyViewport_.rowOffset;
    const int y = MulDiv((std::min)(top, total - page), page - height, total - page);
    scrollThumb_ = RECT{bounds.right - u(4),y,bounds.right,y+height};
    const auto color = thumbGrab_ < 0 ? outline : muted;
    rounded(dc, scrollThumb_, u(4), color, color);
}

void App::scrollToPointer(int y) {
    RECT bounds{};
    GetClientRect(list_, &bounds);
    const int page = bounds.bottom;
    const int track = page - (scrollThumb_.bottom - scrollThumb_.top);
    const int row = u(pocket_.rowDip()), limit = static_cast<int>(visible_.size()) * row - page;
    if (limit <= 0 || track <= 0) return;
    const int pos = MulDiv(std::clamp(y - thumbGrab_, 0, track), limit, track);
    historyViewport_.rowOffset = pos % row;
    SendMessageW(list_, LB_SETTOPINDEX, pos / row, 0);
    InvalidateRect(list_, nullptr, FALSE);
}

int App::hitRow(POINT pt) const {
    RECT bounds{};
    GetClientRect(list_, &bounds);
    if (!PtInRect(&bounds, pt)) return -1;
    const auto top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const auto index = top + (pt.y + historyViewport_.rowOffset) / u(pocket_.rowDip());
    return index >= 0 && static_cast<size_t>(index) < visible_.size() ? index : -1;
}

void App::selectRow(int index, bool keepMultiple) {
    if (index < 0 || static_cast<size_t>(index) >= visible_.size()) return;
    const auto caret = SendMessageW(list_, LB_GETCARETINDEX, 0, 0);
    const auto count = SendMessageW(list_, LB_GETSELCOUNT, 0, 0);
    const bool isSelected = SendMessageW(list_, LB_GETSEL, index, 0) > 0;
    // Keep a multiple selection alive until the pointer distinguishes a click
    // from a drag. A simple click on the current row must not reload its note.
    const bool change = !isSelected || (count > 1 && !keepMultiple);
    if (change && count > 0) {
        const auto previous = count == 1 && caret >= 0 && SendMessageW(list_, LB_GETSEL, caret, 0) > 0
            ? caret : -1;
        SendMessageW(list_, LB_SETSEL, FALSE, previous);
    }
    if (caret != index) SendMessageW(list_, LB_SETCARETINDEX, index, keepMultiple ? TRUE : FALSE);
    if (SendMessageW(list_, LB_GETANCHORINDEX, 0, 0) != index)
        SendMessageW(list_, LB_SETANCHORINDEX, index, 0);
    if (change) {
        SendMessageW(list_, LB_SETSEL, TRUE, index);
        preview();
    }
}

LRESULT CALLBACK App::historyProc(HWND list, UINT message, WPARAM wParam, LPARAM lParam,
                                  UINT_PTR subclass, DWORD_PTR context) {
    auto& app = *reinterpret_cast<App*>(context);
    switch (message) {
    case WM_MOUSEWHEEL:
        if (app.scrollHistory(wParam)) return 0;
        app.alignHistory();
        break;
    case WM_PRINTCLIENT:
        if (wParam) app.paintHistory(reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_PAINT:
        app.paintHistory();
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE:
        if (app.thumbGrab_ >= 0) {
            app.scrollToPointer(GET_Y_LPARAM(lParam));
            return 0;
        } else {
            const int row = app.hitRow({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            if (std::exchange(app.historyViewport_.hover, row) != row) {
                TRACKMOUSEEVENT tracking{sizeof tracking, TME_LEAVE, list, 0};
                TrackMouseEvent(&tracking);
                InvalidateRect(list, nullptr, FALSE);
            }
        }
        break;
    case WM_MOUSELEAVE:
        if (std::exchange(app.historyViewport_.hover, -1) >= 0) InvalidateRect(list, nullptr, FALSE);
        break;
    case WM_LBUTTONUP:
        if (app.thumbGrab_ >= 0) {
            ReleaseCapture();
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
        if (app.thumbGrab_ >= 0) {
            app.thumbGrab_ = -1;
            InvalidateRect(list, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
        if (!IsRectEmpty(&app.scrollThumb_) && GET_X_LPARAM(lParam) >= app.scrollThumb_.left - app.u(3)) {
            const auto& thumb = app.scrollThumb_;
            const int y = GET_Y_LPARAM(lParam);
            app.historyViewport_.hover = -1;
            app.thumbGrab_ = (y >= thumb.top && y < thumb.bottom) ? y - thumb.top : (thumb.bottom - thumb.top) / 2;
            SetCapture(list);
            app.scrollToPointer(y);
            return 0;
        }
        if (message == WM_LBUTTONDBLCLK) {
            const auto index = app.hitRow({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            if (!app.busy_ && index >= 0) {
                if (app.favoritesOnly_) app.copyClip(app.visible_[index].id, true);
                else {
                    if (SendMessageW(list, LB_GETSEL, index, 0) <= 0) app.selectRow(index);
                    app.pasteSelection(false, false);
                }
            }
            return 0;
        }
        if (message == WM_LBUTTONDOWN) {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            const auto index = app.hitRow(point);
            if (index < 0) return 0;
            if (app.favoritesOnly_ && !app.busy_ && !(wParam & (MK_CONTROL | MK_SHIFT))) {
                SetFocus(list);
                app.selectRow(index, true);
                MapWindowPoints(list, app.window_, &point, 1);
                auto& drag = app.groupDrag_.emplace();
                drag.start = point;
                drag.row = index;
                drag.clips = app.selectedIds();
                SetCapture(app.window_);
                return 0;
            }
        }
        [[fallthrough]];
    case WM_RBUTTONDOWN:
        app.alignHistory(GET_Y_LPARAM(lParam));
        break;
    case WM_KEYDOWN:
    case WM_NCLBUTTONDOWN:
    case WM_VSCROLL:
        app.alignHistory();
        break;
    case WM_SIZE:
        // A width-only resize on hover must keep the current fractional scroll position.
        if (std::exchange(app.historyViewport_.height, HIWORD(lParam)) != HIWORD(lParam)) app.alignHistory();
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

    const int rowHeight = u(pocket_.rowDip());
    const int limit = (std::max)(0, static_cast<int>(visible_.size()) * rowHeight - page);
    const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const int shown = top * rowHeight + historyViewport_.rowOffset;
    const int delta = -GET_WHEEL_DELTA_WPARAM(wParam);
    const auto step = lines == WHEEL_PAGESCROLL || (keys & (MK_CONTROL | MK_SHIFT)) ? page :
        static_cast<int>((std::min)(static_cast<int64_t>(lines) * rowHeight, static_cast<int64_t>(INT_MAX)));
    const int position = wheelPosition(shown, limit, step, delta, historyViewport_.wheelRemainder);
    if (position != shown) {
        historyViewport_.hover = -1;
        historyViewport_.rowOffset = position % rowHeight;
        if (position / rowHeight != top) SendMessageW(list_, LB_SETTOPINDEX, position / rowHeight, 0);
        InvalidateRect(list_, nullptr, FALSE);
    }
    return true;
}

void App::paintHistory(HDC print) {
    thumbnails_.collect();
    PAINTSTRUCT paint{};
    HDC target = print ? print : BeginPaint(list_, &paint);
    RECT bounds{};
    GetClientRect(list_, &bounds);
    auto& viewport = historyViewport_;
    if (!print && IsRectEmpty(&paint.rcPaint)) {
        EndPaint(list_, &paint);
        return;
    }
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
    fill(dc, bounds, fieldSurface);
    const int rowHeight = u(pocket_.rowDip());
    const int top = static_cast<int>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const auto caret = GetFocus() == list_ ? SendMessageW(list_, LB_GETCARETINDEX, 0, 0) : -1;
    std::vector<uint64_t> visibleImages;
    for (int index = top, y = -viewport.rowOffset;
         index < static_cast<int>(visible_.size()) && y < bounds.bottom; ++index, y += rowHeight) {
        RECT area{0, y, bounds.right, y + rowHeight};
        if (print || RectVisible(target, &area)) {
            const bool highlighted = SendMessageW(list_, LB_GETSEL, index, 0) > 0;
            const bool focused = index == caret && !(SendMessageW(list_, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
            drawHistoryRow(dc, area, static_cast<size_t>(index), highlighted, focused);
        }
        if (visible_[index].kind == Kind::Image) visibleImages.push_back(visible_[index].id);
    }
    paintScrollThumb(dc, bounds);
    if (viewport.buffer) BitBlt(target, 0, 0, bounds.right, bounds.bottom, viewport.buffer, 0, 0, SRCCOPY);
    if (!print) EndPaint(list_, &paint);
    thumbnails_.request(window_, thumbnailsReadyMessage, u(thumbnailSize), visibleImages);
}

void App::alignHistory(int pointerY) {
    historyViewport_.wheelRemainder = 0;
    const int offset = std::exchange(historyViewport_.rowOffset, 0);
    if (!offset) return;
    const int rowHeight = u(pocket_.rowDip());
    // Keep the visible item under a click when returning to the native row grid.
    if (pointerY >= 0 && pointerY % rowHeight + offset >= rowHeight) {
        const auto top = SendMessageW(list_, LB_GETTOPINDEX, 0, 0);
        SendMessageW(list_, LB_SETTOPINDEX, top + 1, 0);
    }
    InvalidateRect(list_, nullptr, FALSE);
}

void App::updateOpenKeyLabels(bool update) {
    const auto history = hotkeyName(openKeys_[0]), favorites = hotkeyName(openKeys_[1]);
    ui::tip(tips_, history_, (L"打开历史 (" + history + L")").c_str(), update);
    ui::tip(tips_, favorites_, (L"打开收藏，再按快捷键收起 (" + favorites + L")").c_str(), update);
    const auto recording = policy_.active() ? L"" : policy_.recording ? L" · 已暂停" : L" · 已关闭记录";
    wcsncpy_s(tray_.szTip, (L"CopiPop" + std::wstring(recording) + L" · 历史 " + history +
                            L" · 收藏 " + favorites).c_str(), _TRUNCATE);
    if (update && tray_.hWnd) Shell_NotifyIconW(NIM_MODIFY, &tray_);
}

std::wstring App::applyOpenKeys(const OpenHotkeys& next) {
    if (const auto error = hotkeyError(next)) return error;
    // Keep existing registrations until both new chords and the database write
    // succeed. Reusing a chord also allows swapping the two pages without a gap.
    std::array<bool, 2> acquired{};
    std::wstring error;
    for (size_t i = 0; i < next.size(); ++i) {
        const auto key = next[i];
        if ((backRegistered_ && key.id() == backKey.id()) ||
            (registeredKeys_[0] && key.id() == openKeys_[0].id()) ||
            (registeredKeys_[1] && key.id() == openKeys_[1].id())) continue;
        if (!RegisterHotKey(window_, key.id(), key.modifiers | MOD_NOREPEAT, key.key)) {
            error = hotkeyName(key) + L" 已被占用或系统保留，请换一个组合。";
            break;
        }
        acquired[i] = true;
    }
    if (error.empty() && !store_.saveOpenHotkeys(next)) error = L"无法保存设置，请检查数据目录是否可写。";
    if (!error.empty()) {
        for (size_t i = 0; i < next.size(); ++i)
            if (acquired[i]) UnregisterHotKey(window_, next[i].id());
        return error;
    }
    for (size_t i = 0; i < openKeys_.size(); ++i) {
        const int id = openKeys_[i].id();
        if (registeredKeys_[i] && id != next[0].id() && id != next[1].id()) {
            if (id == backKey.id() && listen_) backRegistered_ = true;
            else UnregisterHotKey(window_, id);
        }
    }
    if (next[0].id() == backKey.id() || next[1].id() == backKey.id()) backRegistered_ = false;
    openKeys_ = next;
    registeredKeys_.fill(true);
    updateOpenKeyLabels(true);
    return {};
}

void App::notifyTray(bool add) {
    if (!add) {
        Shell_NotifyIconW(NIM_DELETE, &tray_);
        return;
    }
    tray_.cbSize = sizeof(tray_);
    tray_.hWnd = window_;
    tray_.uID = 1;
    tray_.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    tray_.uCallbackMessage = trayMessage;
    // The notification area stays on the system display when the palette moves.
    if (auto next = appIcon(GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForSystem())))
        trayIcon_ = std::move(next);
    tray_.hIcon = trayIcon_.get();
    Shell_NotifyIconW(NIM_ADD, &tray_);
}

void App::status(std::wstring value, bool problem) {
    KillTimer(window_, feedbackTimer);
    if (!value.empty()) SetTimer(window_, feedbackTimer, problem ? 8500 : 5000, nullptr);
    if (feedbackText_ == value && feedbackProblem_ == problem) return;
    feedbackText_ = std::move(value);
    feedbackProblem_ = problem;
    SetWindowTextW(feedback_, feedbackText_.c_str());
    ui::tip(tips_, feedback_, feedbackText_.c_str(), true);
    ShowWindow(feedback_, feedbackText_.empty() ? SW_HIDE : SW_SHOWNA);
    if (!IsIconic(window_) && IsWindowVisible(window_)) {
        layout();
        preview();
    }
    if (!feedbackText_.empty()) NotifyWinEvent(EVENT_OBJECT_LIVEREGIONCHANGED, feedback_, OBJID_CLIENT, CHILDID_SELF);
}

uint64_t App::newestClip() const {
    const auto& saved = store_.items();
    const auto recent = privacy_.labels();
    if (!recent.empty() && (saved.empty() || recent.front().copied >= saved.front().copied)) return recent.front().id;
    return saved.empty() ? 0 : saved.front().id;
}

const Clip* App::maskClip(const Clip& saved) {
    auto& label = masked_[saved.id];
    label.id = saved.id;
    label.revision = saved.revision;
    label.kind = saved.kind == Kind::Image ? Kind::Text : saved.kind;
    label.source = saved.source;
    label.pinned = saved.pinned;
    label.copied = saved.copied;
    label.group = saved.group;
    // Keep a safe name searchable, but a first-line title may itself contain a secret.
    label.title = saved.title.empty() || sensitiveText(saved.title) ? L"敏感内容" : saved.title;
    label.text = L"预览已隐藏，可在隐私设置中更改。";
    return &label;
}

const Clip* App::display(uint64_t id) const {
    const auto masked = masked_.find(id);
    return masked == masked_.end() ? find(id) : &masked->second;
}

const Clip* App::find(uint64_t id) const {
    if (PrivacySession::temporary(id)) {
        for (const auto& item : temporary_) if (item.id == id) return &item;
        return nullptr;
    }
    return store_.find(id);
}

uint64_t App::current() const {
    auto index = SendMessageW(list_, LB_GETCARETINDEX, 0, 0);
    if (index < 0 || SendMessageW(list_, LB_GETSEL, index, 0) <= 0) {
        int first = -1;
        if (SendMessageW(list_, LB_GETSELITEMS, 1, reinterpret_cast<LPARAM>(&first)) != 1) return 0;
        index = first;
    }
    return index >= 0 && static_cast<size_t>(index) < visible_.size() ? visible_[static_cast<size_t>(index)].id : 0;
}

std::vector<uint64_t> App::selectedIds() const {
    const auto count = SendMessageW(list_, LB_GETSELCOUNT, 0, 0);
    if (count <= 0) return {};
    std::vector<int> indices(static_cast<size_t>(count));
    const auto read = SendMessageW(list_, LB_GETSELITEMS, count, reinterpret_cast<LPARAM>(indices.data()));
    std::vector<uint64_t> ids;
    for (LRESULT i = 0; i < read; ++i) {
        const auto index = static_cast<size_t>(indices[static_cast<size_t>(i)]);
        if (index < visible_.size()) ids.push_back(visible_[index].id);
    }
    return ids;
}

void App::refreshTree() {
    if (!favoritesOnly_ || !railOpen_ || expanded_) return;
    tree_.refresh(store_.groups(), store_.items(), rootOnly_ ? GroupTree::rootOnly : folder_);
    SetWindowTextW(addGroup_, folder_.empty() ? L"新建分组" : L"添加子分类");
    ui::tip(tips_, addGroup_, folder_.empty() ? L"新建分组" : L"添加子分类", true);
}

LRESULT App::treeNotify(const NMHDR& header) {
    if (header.code == NM_CUSTOMDRAW) {
        const auto& paint = reinterpret_cast<const NMTVCUSTOMDRAW&>(header).nmcd;
        if (paint.dwDrawStage == CDDS_PREPAINT) {
            groupScroll_.sync();
            return CDRF_NOTIFYITEMDRAW;
        }
        if (paint.dwDrawStage != CDDS_ITEMPREPAINT) return CDRF_DODEFAULT;
        const auto node = reinterpret_cast<HTREEITEM>(paint.dwItemSpec);
        const auto* row = tree_.row(node);
        if (!row) return CDRF_DODEFAULT;
        RECT area{}, label{};
        GetClientRect(tree_.window, &area);
        if (groupScroll_.contentWidth())
            area.right = (std::min<int>)(area.right, groupScroll_.contentWidth());
        if (!TreeView_GetItemRect(tree_.window, node, &label, TRUE)) return CDRF_DODEFAULT;
        area.top = label.top + u(2);
        area.bottom = label.bottom - u(2);
        HDC dc = paint.hdc;
        const bool active = TreeView_GetSelection(tree_.window) == node;
        const bool drop = TreeView_GetDropHilight(tree_.window) == node;
        const auto tone = railTint(drop ? onAccent : active ? accentInk : ink);
        fill(dc, area, bayRail);
        if (active || drop) {
            const auto tint = railTint(drop ? accent : bayGroup);
            rounded(dc, area, u(17), tint, tint);
        }
        if (active && !drop && GetFocus() == tree_.window)
            ui::focusRing(dc, area, u(1), u(12), accentInk);
        const int indent = TreeView_GetIndent(tree_.window);
        const int x = (std::min)(static_cast<int>(label.left), static_cast<int>(area.right)-u(72));
        if (TreeView_GetChild(tree_.window, node)) {
            const bool open = (TreeView_GetItemState(tree_.window, node, TVIS_EXPANDED) & TVIS_EXPANDED) != 0;
            ui::drawIcon(dc, open ? ui::Icon::Chevron : ui::Icon::Branch,
                         {x-indent,area.top,x,area.bottom}, u(13), tone);
        }
        const bool nested = TreeView_GetParent(tree_.window, node) != nullptr;
        const bool compact = nested || area.right - x < u(122);
        if (!compact) {
            const auto symbol = row->key.empty() ? ui::Icon::Favorite :
                row->key == GroupTree::rootOnly ? ui::Icon::Unfiled :
                row->label.find(L"快捷键") != std::wstring::npos ? ui::Icon::Keyboard : ui::Icon::Folder;
            ui::drawIcon(dc, symbol, {x,area.top,x+u(19),area.bottom}, u(17),
                         railTint(drop ? onAccent : active ? accentInk : iconInk), railTint(drop ? onAccent : iconDetail));
        }
        const int countWidth = u(row->count >= 1000 ? 42 : row->count >= 100 ? 34 : 26);
        drawText(dc, active ? strong_ : font_, tone, row->label,
                 RECT{x+u(compact ? 2 : 23), area.top, area.right-countWidth-u(3), area.bottom});
        drawText(dc, small_, railTint(drop ? onAccent : active ? accentInk : muted), std::to_wstring(row->count),
                 RECT{area.right-countWidth, area.top, area.right-u(5), area.bottom},
                 DT_RIGHT | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        return CDRF_SKIPDEFAULT;
    }
    if (tree_.rebuilding || !favoritesOnly_ || busy_) return 0;
    if (header.code == TVN_SELCHANGEDW || header.code == TVN_BEGINDRAGW) {
        const auto& info = reinterpret_cast<const NMTREEVIEWW&>(header);
        const auto* item = tree_.row(info.itemNew.hItem);
        if (!item) return 0;
        if (header.code == TVN_BEGINDRAGW) {
            if (item->key.empty() || item->key == GroupTree::rootOnly) return 0;
            auto& drag = groupDrag_.emplace();
            drag.group = item->key;
            drag.active = true;
            SetCapture(window_);
            return 0;
        }
        rootOnly_ = item->key == GroupTree::rootOnly;
        folder_ = rootOnly_ ? L"" : item->key;
        rebuildList();
    }
    return 0;
}

void App::groupMenu(POINT screen) {
    auto node = TreeView_GetSelection(tree_.window);
    if (screen.x == -1 && screen.y == -1) {
        RECT box{};
        if (!node || !TreeView_GetItemRect(tree_.window, node, &box, TRUE)) return;
        screen = {box.left,box.bottom};
        ClientToScreen(tree_.window, &screen);
    } else {
        POINT pt = screen;
        ScreenToClient(tree_.window, &pt);
        node = tree_.hit(pt);
        if (node) TreeView_SelectItem(tree_.window, node);
    }
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, createGroupId, L"新建顶级分组…");
    if (node && !folder_.empty()) {
        AppendMenuW(menu, MF_STRING, childGroupId, L"添加子分类…");
        AppendMenuW(menu, MF_STRING, renameGroupId, L"重命名分组…");
        AppendMenuW(menu, MF_STRING, deleteGroupId, L"删除分组…");
    }
    busy_ = true;
    const int command = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
        screen.x, screen.y, 0, window_, nullptr);
    busy_ = false;
    DestroyMenu(menu);
    if (command) doCommand(command);
}

void App::endGroupDrag() {
    groupDrag_.reset();
    KillTimer(window_, dragTimer);
    TreeView_SelectDropTarget(tree_.window, nullptr);
    if (GetCapture() == window_) ReleaseCapture();
    scheduleRail(pointerOnRail());
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

void App::trackGroupDrag(POINT point, bool release) {
    if (!groupDrag_) return;
    auto& drag = *groupDrag_;
    if (!drag.active && (abs(point.x - drag.start.x) >= GetSystemMetrics(SM_CXDRAG) ||
                         abs(point.y - drag.start.y) >= GetSystemMetrics(SM_CYDRAG))) drag.active = true;
    if (!drag.active) {
        if (release) {
            const int row = drag.row;
            const bool collapse = drag.clips.size() > 1;
            endGroupDrag();
            if (collapse) selectRow(row);
        }
        return;
    }
    if (!railOpen_ || railMotion_.running()) {
        // Never accept a drop on a still-covered row. Entering the rail fixes the target in place.
        if (release) { endGroupDrag(); return; }
        if (!PtInRect(&rail_, point)) {
            SetCursor(LoadCursorW(nullptr, IDC_NO));
            return;
        }
        setRailOpen(true);
    }
    MapWindowPoints(window_, tree_.window, &point, 1);
    const auto node = tree_.hit(point);
    const auto* row = tree_.row(node);
    const std::wstring target = !row || row->key == GroupTree::rootOnly ? L"" : row->key;
    const bool allowed = row && (drag.group.empty() || (target != drag.group &&
        target.find(drag.group + L"\\") != 0 && std::filesystem::path(drag.group).parent_path() != target));
    if (!release) {
        if (drag.hover != node) {
            drag.hover = node;
            drag.since = GetTickCount64();
            TreeView_SelectDropTarget(tree_.window, allowed ? node : nullptr);
            InvalidateRect(tree_.window, nullptr, FALSE);
            SetTimer(window_, dragTimer, 120, nullptr);
        }
        SetCursor(LoadCursorW(nullptr, allowed ? IDC_HAND : IDC_NO));
        return;
    }
    const auto source = drag.group;
    const auto ids = drag.clips;
    endGroupDrag();
    if (!allowed || !syncNotes(true)) return;
    if (!source.empty()) {
        if (!store_.moveGroup(source, target)) { status(L"无法移动分组，请检查同名文件夹或路径。", true); return; }
        folder_ = (std::filesystem::path(target) / std::filesystem::path(source).filename()).wstring();
        rootOnly_ = false;
        if (!syncNotes(true)) return;
        status(L"分组已移动。");
    } else {
        if (!store_.moveFavorites(ids, target)) { status(L"未能移动收藏，请检查文件是否被占用。", true); return; }
        folder_ = target;
        rootOnly_ = target.empty();
        rebuildCollections();
        rebuildList(ids.front());
        status(L"已移动 " + std::to_wstring(ids.size()) + L" 条收藏。");
    }
}

void App::rebuildCollections() {
    std::set<std::wstring> groups, sourceNames;
    groups.insert(store_.groups().begin(), store_.groups().end());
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
    if (expanded_) setExpanded(false);
    if (!searching_) {
        searching_ = true;
        layout();
    }
    SetFocus(search_);
    SendMessageW(search_, EM_SETSEL, 0, -1);
}

void App::closeSearch() {
    if (searching_) {
        searching_ = false;
        layout();
    }
    if (GetWindowTextLengthW(search_)) SetWindowTextW(search_, L"");
}

void App::resetFilters() {
    rootOnly_ = false;
    typeFilter_ = timeFilter_ = 0;
    sourceFilter_.clear();
    folder_.clear();
}

void App::updateFilters() {
    const bool query = !trim(controlText(search_)).empty();
    std::wstring next;
    const auto add = [&](const std::wstring& name) {
        if (!next.empty()) next += L"  ·  ";
        next += name;
    };
    if (typeFilter_) add(kinds[typeFilter_ - 1].name);
    if (timeFilter_) add(timeNames[timeFilter_]);
    if (!sourceFilter_.empty()) add(sourceName(sourceFilter_));
    if (rootOnly_) add(L"未分组");
    if (!folder_.empty()) add(folder_);
    const bool reflow = favoriteLayout_ != favoritesOnly_ || activeFilters_ != next;
    hasQuery_ = query;
    if (activeFilters_ != next) {
        activeFilters_ = std::move(next);
        const auto label = L"清除筛选  " + activeFilters_;
        SetWindowTextW(filterSummary_, label.c_str());
        ui::tip(tips_, filterSummary_, label.c_str(), true);
        InvalidateRect(filters_, nullptr, FALSE);
    }
    if (reflow) layout();
}

void App::focusList() {
    SetFocus(visible_.empty() ? (favoritesOnly_ ? favorites_ : history_) : list_);
}

void App::rebuildList(uint64_t focus) {
    if (!favoritesOnly_ || !folder_.empty()) rootOnly_ = false;
    updateFilters();
    if (!groupDrag_) refreshTree();
    alignHistory();
    // An explicit target (e.g. a just-created clip) takes precedence over the old caret.
    auto original = focus ? std::vector<uint64_t>{focus} : selectedIds();
    std::sort(original.begin(), original.end());
    if (!focus) focus = current();
    const auto query = fold(trim(controlText(search_)));
    searchIndex_.begin(query, store_.revision());
    longSearch_.begin(window_, searchReadyMessage, store_, query);
    const auto now = std::time(nullptr);
    const int64_t threshold = timeFilter_ ? now - timeRanges[timeFilter_] : 0;
    std::vector<const Clip*> matches;
    pinnedCount_ = 0;
    typeCounts_.fill(0);
    temporary_ = privacy_.labels();
    typeCounts_[0] = store_.items().size() + temporary_.size();
    if (policy_.hide && maskRevision_ != store_.revision()) {
        // Store preserves the revision of unchanged rows. Only recheck new or edited summaries.
        for (auto it = masked_.begin(); it != masked_.end();) {
            const auto* saved = store_.find(it->first);
            if (!saved || saved->revision != it->second.revision) it = masked_.erase(it);
            else ++it;
        }
        for (const auto& saved : store_.items()) {
            if (saved.revision <= maskRevision_) continue;
            if (sensitiveText(saved.title) || sensitiveText(saved.text) ||
                sensitiveText(saved.tags) || sensitiveText(saved.keyword)) maskClip(saved);
        }
        maskRevision_ = store_.revision();
    }
    const auto consider = [&](const Clip& item) {
        if (item.pinned) ++pinnedCount_;
        // kinds[] is in persisted Kind order, with the aggregate button at index zero.
        const auto type = static_cast<size_t>(item.kind) + 1;
        if (type < typeCounts_.size()) ++typeCounts_[type];
        if ((favoritesOnly_ && !item.pinned) || (rootOnly_ && !item.group.empty()) ||
            (!folder_.empty() && folder_ != item.group) ||
            (typeFilter_ && kinds[typeFilter_ - 1].kind != item.kind) ||
            (!sourceFilter_.empty() && sourceFilter_ != item.source) ||
            (threshold && item.copied < threshold) ||
            (!searchIndex_.matches(item) && (masked_.count(item.id) || !longSearch_.matches(item.id)))) return;
        matches.push_back(&item);
    };
    for (const auto& item : temporary_) consider(item);
    for (const auto& item : store_.items()) consider(masked_.count(item.id) ? masked_.at(item.id) : item);
    if (!temporary_.empty()) std::stable_sort(matches.begin(),matches.end(),
        [](const Clip* a,const Clip* b) { return a->copied > b->copied; });
    if (sort_ == oldestId) {
        std::reverse(matches.begin(), matches.end());
    } else if (sort_ == titleSortId) {
        std::stable_sort(matches.begin(), matches.end(), [](const Clip* left, const Clip* right) {
            return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE | SORT_DIGITSASNUMBERS,
                left->title.c_str(), -1, right->title.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
        });
    }
    // Sort within each section, keeping the native list free of synthetic heading rows.
    featuredCount_ = 0;
    featured_.clear();
    if (favoritesOnly_) {
        featured_ = store_.favoritePins();
        if (!featured_.empty()) {
            const auto rest = std::stable_partition(matches.begin(), matches.end(),
                [this](const Clip* item) { return featured_.count(item->id) != 0; });
            featuredCount_ = static_cast<size_t>(rest - matches.begin());
        }
    }
    // Keep native rows in order whenever possible. In the common case one
    // insert and at most one removal replace a complete reset of the listbox.
    std::unordered_map<uint64_t, size_t> desired;
    desired.reserve(matches.size());
    for (size_t i = 0; i < matches.size(); ++i) desired.emplace(matches[i]->id, i);
    std::vector<int> kept(matches.size(), -1);
    size_t cursor = 0, retained = 0;
    for (size_t i = 0; i < visible_.size(); ++i) {
        const auto found = desired.find(visible_[i].id);
        if (found == desired.end() || found->second < cursor || visible_[i].title != matches[found->second]->title) continue;
        kept[found->second] = static_cast<int>(i);
        cursor = found->second + 1;
        ++retained;
    }
    SendMessageW(list_, WM_SETREDRAW, FALSE, 0);
    const auto edits = visible_.size() + matches.size() - 2 * retained;
    const bool reset = edits > 64 || SendMessageW(list_, LB_GETCOUNT, 0, 0) != static_cast<LRESULT>(visible_.size());
    if (reset) {
        SendMessageW(list_, LB_RESETCONTENT, 0, 0);
        SendMessageW(list_, LB_INITSTORAGE, matches.size(), 0);
    } else {
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        for (size_t i = visible_.size(); i-- > 0;) {
            const auto found = desired.find(visible_[i].id);
            if (found == desired.end() || kept[found->second] != static_cast<int>(i))
                SendMessageW(list_, LB_DELETESTRING, i, 0);
        }
    }
    std::vector<HistoryRow> rows;
    rows.reserve(matches.size());
    const auto today = formatTime(now, L"%Y-%m-%d");
    const bool reuse = today == rowDate_ && favoritesOnly_ == rowsAreFavorites_;
    rowDate_ = today;
    rowsAreFavorites_ = favoritesOnly_;
    for (size_t i = 0; i < matches.size(); ++i) {
        const auto* item = matches[i];
        const auto index = static_cast<int>(i);
        if ((reset || kept[i] < 0) &&
            SendMessageW(list_, LB_INSERTSTRING, i, reinterpret_cast<LPARAM>(item->title.c_str())) < 0) break;
        if (std::binary_search(original.begin(), original.end(), item->id))
            SendMessageW(list_, LB_SETSEL, TRUE, index);
        if (reuse && kept[i] >= 0 && visible_[kept[i]].revision == item->revision) {
            rows.push_back(std::move(visible_[kept[i]]));
            continue;
        }
        std::wstring stamp, subtitle;
        if (item->copied) {
            const bool recent = formatTime(item->copied, L"%Y-%m-%d") == today;
            stamp = formatTime(item->copied, recent ? L"%H:%M" : L"%m-%d");
        }
        if (favoritesOnly_ && (item->kind == Kind::Markdown || item->kind == Kind::Text || item->kind == Kind::RichText)) {
            subtitle = sea::subtitle(*item);
        } else {
            if (item->source == L"Markdown") subtitle = item->group.empty() ? L"收藏文件" : item->group;
            else subtitle = item->source.empty() ? kindName(item->kind) : L"来自 " + sourceName(item->source);
        }
        const auto badge = item->kind == Kind::Markdown ? sea::noteBadge(*item) : badgeFor(item->kind);
        rows.push_back({item->id, item->title, std::move(subtitle), std::move(stamp),
                        item->pinned, item->kind, badge, item->revision});
    }
    historyViewport_.hover = -1;
    visible_.swap(rows);
    if (!visible_.empty()) {
        const auto focused = std::find_if(visible_.begin(), visible_.end(),
                                          [focus](const HistoryRow& row) { return row.id == focus; });
        const auto index = focused == visible_.end() ? 0 : focused - visible_.begin();
        SendMessageW(list_, LB_SETCARETINDEX, index, FALSE);
        if (SendMessageW(list_, LB_GETSELCOUNT, 0, 0) <= 0) SendMessageW(list_, LB_SETSEL, TRUE, index);
    }
    SendMessageW(list_, WM_SETREDRAW, TRUE, 0);
    if (expanded_ && visible_.empty()) setExpanded(false);
    ShowWindow(list_, expanded_ || visible_.empty() ? SW_HIDE : SW_SHOWNA);
    scrollThumb_ = {};
    InvalidateRect(list_, nullptr, TRUE);
    InvalidateRect(window_, &sidebar_, FALSE);
    InvalidateRect(history_, nullptr, FALSE);
    InvalidateRect(favorites_, nullptr, FALSE);
    if (!favoritesOnly_) {
        for (auto button : typeButtons_) InvalidateRect(button, nullptr, FALSE);
    }
    preview();
}

void App::layoutText() {
    const int top = imageBox_.top + u(navigationLabel_.empty() ? 0 : 33);
    const int width = (std::max)(1L, imageBox_.right - imageBox_.left);
    const int height = (std::max)(1L, imageBox_.bottom - top);
    MoveWindow(body_, imageBox_.left, top, width, height, TRUE);
    if (navigationButtons_) {
        MoveWindow(textPrevious_, imageBox_.right - u(57), imageBox_.top, u(27), u(27), TRUE);
        MoveWindow(textNext_, imageBox_.right - u(28), imageBox_.top, u(27), u(27), TRUE);
    }
    for (auto button : {textPrevious_, textNext_}) showControl(button, navigationButtons_);
}

void App::updateTextNavigation() {
    const auto& pages = textPreview_.pages();
    const bool hadLabel = !navigationLabel_.empty();
    const bool buttons = pages.total() > 1 || pages.count() > 1;
    const bool compact = imageBox_.right - imageBox_.left < u(383);
    navigationLabel_.clear();
    if (textPreview_.pending()) navigationLabel_ = L"正在读取全文，当前仅显示开头…";
    else if (textPreview_.failed()) navigationLabel_ = L"全文暂不可用，当前仅显示开头。";
    else {
        if (pages.total()) {
            navigationLabel_ = pages.ordinal() ? L"匹配 " + std::to_wstring(pages.ordinal()) + L"/" +
                std::to_wstring(pages.total()) : L"本页无匹配";
            if (pages.count() < 2 && !compact)
                navigationLabel_ += previewKind_ == Kind::Markdown ? L"  ·  Markdown 源码" : L"  ·  正文";
        }
        if (pages.count() > 1) {
            if (pages.total()) navigationLabel_ += L"  ·  ";
            navigationLabel_ += std::to_wstring(pages.page() + 1) + L"/" + std::to_wstring(pages.count()) + L" 页";
            if (!compact || !pages.total()) navigationLabel_ += L"  ·  复制全文";
        } else if (pages.total() > 1) navigationLabel_ += L"  ·  F3";
    }
    if (buttons) {
        const auto label = [&](HWND button, const wchar_t* text) {
            if (controlText(button) == text) return;
            SetWindowTextW(button, text);
            ui::tip(tips_, button, text, true);
        };
        label(textPrevious_, pages.total() > 1 ? L"上一处匹配 (Shift+F3)" : L"上一页 (Ctrl+Page Up)");
        label(textNext_, pages.total() > 1 ? L"下一处匹配 (F3)" : L"下一页 (Ctrl+Page Down)");
    }
    const bool hasLabel = !navigationLabel_.empty();
    if (hadLabel != hasLabel || buttons != navigationButtons_) {
        navigationButtons_ = buttons;
        layoutText();
    }
}

void App::navigateText(int delta, bool byPage) {
    if (!textPreview_.step(delta, byPage)) return;
    movedInText_ = true;
    preview();
}

void App::revealMatch() {
    const auto hit = textPreview_.pages().active();
    const HWND field = rendered_ ? markdown_ : body_;
    if (!hit.length) {
        SendMessageW(field, EM_SETSEL, 0, 0);
        SendMessageW(field, WM_VSCROLL, SB_TOP, 0);
        return;
    }
    // RichEdit has one character per paragraph break, while the fallback
    // multiline EDIT uses two. Offsets in the source retain original EOLs.
    size_t offset = 0;
    for (size_t i = 0; i < hit.start; ++i) {
        const auto ch = lastPreview_[i];
        if (ch == L'\r' || ch == L'\n') {
            if (ch == L'\r' && lastPreview_[i + 1] == L'\n') ++i;
            offset += rendered_ ? 1 : 2;
        } else ++offset;
    }
    SendMessageW(field, EM_SETSEL, offset, offset + hit.length);
    SendMessageW(field, EM_SCROLLCARET, 0, 0);
}

void App::preview() {
    const Clip* clip = display(current());
    const bool temporary = clip && PrivacySession::temporary(clip->id);
    if (PrivacySession::temporary(lastPreviewId_) && (!clip || clip->id != lastPreviewId_))
        clearPrivatePreview();
    const auto ids = selectedIds();
    const bool have = clip != nullptr;
    multiple_ = ids.size() > 1;
    EnableWindow(paste_, have);
    showControl(paste_, have);
    showControl(copy_, have && !multiple_);
    showControl(queueButton_, multiple_);
    showControl(emptyAction_, !have);
    if (lastMultiMode_ != multiple_) {
        lastMultiMode_ = multiple_;
        SetWindowTextW(paste_, multiple_ ? L"合并粘贴" : L"粘贴");
        ui::tip(tips_, paste_, multiple_ ? L"合并文字后粘贴" : L"粘贴 (Enter) · 纯文本 (Ctrl+Enter)", true);
    }
    EnableWindow(copy_, have && !multiple_);
    showControl(expand_, have);
    EnableWindow(pin_, have && !temporary && ids.size() == 1);
    EnableWindow(edit_, !temporary);
    showControl(pin_, have && ids.size() == 1);
    showControl(edit_, have && ids.size() == 1);
    const bool canFeature = favoritesOnly_ && have && ids.size() == 1;
    showControl(feature_, canFeature);
    if (canFeature) {
        const auto action = featured_.count(clip->id) ? L"取消置顶" : L"置顶";
        if (controlText(feature_) != action) {
            SetWindowTextW(feature_, action);
            ui::tip(tips_, feature_, action, true);
            InvalidateRect(feature_, nullptr, FALSE);
        }
    }
    if (have && lastPinned_ != clip->pinned) {
        lastPinned_ = clip->pinned;
        SetWindowTextW(pin_, clip->pinned ? L"取消收藏" : L"收藏");
        ui::tip(tips_, pin_, clip->pinned ? L"取消收藏，同时移除对应文件" : L"收藏", true);
    }
    const auto imageId = clip && ids.size() == 1 && clip->kind == Kind::Image ? clip->id : 0;
    // Keep only the current bounded bitmap. Window resizing scales the decoded
    // pixels without reading the database or decoding the source on every frame.
    if (imageId != imageId_) {
        if (image_) DeleteObject(std::exchange(image_, nullptr));
        imageId_ = imageId;
        imageLoader_.cancel();
        imagePending_ = imageId && imageLoader_.start(window_, imageReadyMessage,
            [folder = store_.folder(), imageId](const LatestJob<PreviewBitmap>::Ticket& ticket) {
                return decodeSelection(folder, imageId, ticket);
            });
    }
    const Clip* detail = clip;
    if (clip && clip->abbreviated && !multiple_) {
        if (selectedPreview_.id != clip->id || selectedPreview_.revision != clip->revision) {
            selectedPreview_ = {};
            possibleTail_ = false;
            if (store_.readPreview(clip->id, selectedPreview_, &possibleTail_)) selectedPreview_.revision = clip->revision;
        }
        if (selectedPreview_.id) detail = &selectedPreview_;
    } else {
        if (selectedPreview_.id) selectedPreview_ = {};
        possibleTail_ = false;
    }
    if (detail && !multiple_ && !detail->abbreviated && detail->kind != Kind::Image)
        textPreview_.prepare(window_, textReadyMessage, store_, *detail, possibleTail_, searchIndex_.terms());
    else textPreview_.clear();
    // Old entries may only reveal a credential beyond the 384-character list prefix.
    if (policy_.hide && clip && !multiple_ && !temporary && !masked_.count(clip->id) &&
        ((detail != clip && sensitiveText(detail->text)) || textPreview_.sensitive())) {
        detail = clip = maskClip(*clip);
        // The list and search cache may still contain the original body prefix.
        searchIndex_.forget(clip->id);
        if (favoritesOnly_) {
            const auto row = std::find_if(visible_.begin(), visible_.end(),
                [clip](const HistoryRow& item) { return item.id == clip->id; });
            if (row != visible_.end()) {
                row->subtitle = clip->text;
                InvalidateRect(list_, nullptr, FALSE);
            }
        }
        clearPrivatePreview();
        selectedPreview_ = {};
        possibleTail_ = false;
    }
    const auto page = detail ? textPreview_.visible(*detail) : std::wstring_view{};
    const auto& pages = textPreview_.pages();
    const bool highlight = !pages.hits().empty();
    const bool changedText = textPreview_.changed();
    const bool moved = std::exchange(movedInText_, false);
    emptyHint_.clear();
    previewTitle_.clear();
    previewDetails_.clear();
    previewKind_ = Kind::Text;
    std::wstring text;
    if (clip && ids.size() <= 1) {
        previewTitle_ = clip->title;
        previewKind_ = clip->kind;
        previewDetails_ = image_ ? imageDescription(imageInfo_) : kindName(clip->kind);
        if (clip->copied) {
            const bool today = formatTime(clip->copied, L"%Y-%m-%d") == formatTime(std::time(nullptr), L"%Y-%m-%d");
            const bool compact = !expanded_ && imageBox_.right - imageBox_.left < u(382);
            if (compact && image_) previewDetails_ = kindName(clip->kind);
            const auto stamp = compact ? (today ? L"%H:%M" : L"%m-%d %H:%M") :
                                        (today ? L"今天 %H:%M" : L"%Y-%m-%d %H:%M");
            previewDetails_ += L"  ·  " + formatTime(clip->copied, stamp);
        }
        if (!clip->group.empty() && (!favoritesOnly_ || folder_.empty())) {
            const auto group = imageBox_.right - imageBox_.left < u(382) ?
                std::filesystem::path(clip->group).filename().wstring() : clip->group;
            previewDetails_ += L"  ·  " + group;
        }
        else if (clip->group.empty() && !clip->source.empty() && clip->source != L"Markdown") previewDetails_ += L"  ·  " + sourceName(clip->source);
        text = page;
        if (temporary && !policy_.hide) {
            Payload content;
            if (privacy_.load(clip->id,content)) {
                text = plainText(content);
                if (text.size() > 4096) text = text.substr(0,4096) + L"…（部分预览）";
            }
        }
        if (detail->abbreviated) text += L"\r\n（暂时无法读取完整预览）";
        if (imageId && !image_) text = imagePending_ ? L"正在载入图片…" : L"此图片暂时无法预览，仍可尝试粘贴。";
        if (!clip->tags.empty()) text += L"\r\n标签  " + clip->tags;
        if (!clip->keyword.empty()) text += L"\r\n缩写  " + clip->keyword;
    } else if (ids.size() > 1) {
        previewTitle_ = L"已选中 " + std::to_wstring(ids.size()) + L" 条";
        previewDetails_ = imageBox_.right - imageBox_.left < u(382) ? L"合并或顺序粘贴" : L"可合并成一段，或加入顺序粘贴队列";
        for (const auto id : ids) {
            if (const auto* entry = display(id)) text += oneLine(entry->title) + L"\r\n";
        }
    } else {
        const wchar_t* action = L"新建短语";
        if (!visible_.empty()) {
            previewTitle_ = L"未选中记录";
            emptyHint_ = L"在左侧选一条记录，查看完整内容。";
            action = L"选择第一条";
        } else if (hasQuery_ || !activeFilters_.empty()) {
            previewTitle_ = longSearch_.pending() ? L"正在搜索长文本…" : L"没有匹配的记录";
            emptyHint_ = longSearch_.pending() ? L"可以继续输入关键词。" : L"换个关键词，或清除当前搜索和筛选。";
            action = L"清除搜索和筛选";
        } else if (favoritesOnly_) {
            previewTitle_ = rootOnly_ || !folder_.empty() ? L"这个分组还没有内容" : L"还没有收藏";
            emptyHint_ = L"点击记录上的星标，或新建一条常用短语。";
        } else {
            previewTitle_ = L"剪贴历史为空";
            emptyHint_ = L"复制文字或图片后，按 " + hotkeyName(openKeys_[0]) + L" 随时查看。";
        }
        if (controlText(emptyAction_) != action) SetWindowTextW(emptyAction_, action);
    }
    const auto nextId = have && !multiple_ ? clip->id : 0;
    updateTextNavigation();
    // A native EDIT can spend seconds repeatedly wrapping an unbroken 64K
    // line. Use the existing RichEdit control for long plain text as well.
    const bool markdown = clip && ids.size() == 1 && clip->kind == Kind::Markdown;
    const bool sourceMode = highlight || pages.count() > 1 || (!markdown && text.size() > 4096);
    const bool sameContent = nextId == lastPreviewId_ && text == lastPreview_ && highlight == highlightMode_ &&
                             sourceMode == sourceMode_ && (!highlight || !changedText);
    bool rendered = false;
    if (markdown || sourceMode) {
        if (!markdown_) {
            markdown_ = createMarkdownPreview(window_, panel);
            if (markdown_) {
                ui::accessibleName(markdown_, L"Markdown 预览");
                SetWindowSubclass(markdown_, previewInput, editId, 0);
            }
        }
        if (markdown_) {
            RECT r{};
            GetWindowRect(body_, &r);
            MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&r), 2);
            RECT currentBox{};
            GetWindowRect(markdown_, &currentBox);
            MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&currentBox), 2);
            if (!EqualRect(&currentBox, &r))
                MoveWindow(markdown_, r.left, r.top, r.right - r.left, r.bottom - r.top, FALSE);
            const bool reflow = !sourceMode && markdownWidth_ != r.right - r.left && page.find(L'|') != page.npos;
            markdownWidth_ = r.right - r.left;
            rendered = sameContent && rendered_ && !reflow;
            if (!rendered) {
                ui::accessibleName(markdown_, highlight ? L"正文匹配预览" : sourceMode ? L"正文预览" : L"Markdown 预览");
                if (!sourceMode) rendered = renderMarkdown(markdown_, page, std::wstring_view(text).substr(page.size()));
                if (!rendered) rendered = renderMatches(markdown_, text, pages.hits());
            }
        }
    }
    if (markdown_) showControl(markdown_, rendered);
    if (!rendered && (!sameContent || rendered_)) setMultilineText(body_, text);
    lastPreviewId_ = nextId;
    lastPreview_ = std::move(text);
    rendered_ = rendered;
    highlightMode_ = highlight;
    sourceMode_ = sourceMode;
    RECT bounds{};
    GetWindowRect(body_, &bounds);
    const auto width = bounds.right - bounds.left, height = bounds.bottom - bounds.top;
    // Toggling the EDIT scrollbar forces two full word-wrap passes on long
    // text. Keep the measured result while only the history list changes.
    if (!rendered && !image_ && have && (!sameContent || measuredWidth_ != width ||
        measuredHeight_ != height || measuredDpi_ != dpi_)) {
        measuredWidth_ = width;
        measuredHeight_ = height;
        measuredDpi_ = dpi_;
        // Measure at the full text width so short snippets don't show a disabled scrollbar.
        ShowScrollBar(body_, SB_VERT, FALSE);
        RECT textArea{};
        SendMessageW(body_, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&textArea));
        HDC dc = GetDC(body_);
        auto oldFont = SelectObject(dc, bodyFont_);
        TEXTMETRICW metric{};
        GetTextMetricsW(dc, &metric);
        SelectObject(dc, oldFont);
        ReleaseDC(body_, dc);
        const auto lines = SendMessageW(body_, EM_GETLINECOUNT, 0, 0);
        if (lines * metric.tmHeight > textArea.bottom - textArea.top)
            ShowScrollBar(body_, SB_VERT, TRUE);
    }
    showControl(body_, !rendered && !image_ && have);
    if (moved || (highlight && (!sameContent || changedText))) revealMatch();
    InvalidateRect(window_, &previewBox_, FALSE);
}

void App::navigate(int delta) {
    if (visible_.empty()) return;
    alignHistory();
    const auto old = SendMessageW(list_, LB_GETCARETINDEX, 0, 0);
    const auto index = std::clamp(static_cast<int>(old) + delta, 0, static_cast<int>(visible_.size()) - 1);
    selectRow(index);
}

void App::report(bool ok, const wchar_t* success, const wchar_t* failure) {
    status(ok ? success : failure, !ok);
}

void App::checkUpdates() {
    if (updateTask_ != UpdateTask::Idle) return;
    if (UpdateWork::start(window_, updateReadyMessage, updateWork_,
        [](UpdateWork& work) { work.check(versionText); })) updateTask_ = UpdateTask::Check;
}

void App::downloadUpgrade() {
    if (!availableUpdate_ || updateTask_ != UpdateTask::Idle) return;
    updateTask_ = UpdateTask::Download;
    EnableWindow(upgrade_, FALSE);
    SetWindowTextW(upgrade_, L"正在下载…");
    status(L"正在下载更新，完成后会重新启动。");
    if (!UpdateWork::start(window_, updateReadyMessage, updateWork_,
        [release = *availableUpdate_](UpdateWork& work) { work.download(release); })) handleUpdateResult();
}

void App::handleUpdateResult() {
    if (updateTask_ == UpdateTask::Check) {
        availableUpdate_ = updateWork_->takeRelease();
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
    const auto file = updateWork_->takeFile();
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
    status(L"更新未完成，请检查网络、签名及程序目录写入权限。", true);
}

void App::collectHistory(bool drain) {
    if (!drain && (busy_ || groupDrag_)) return;
    const auto batch = writer_.collect(drain);
    if (batch.saved || batch.changes.full || refreshPending_) {
        refreshPending_ = !store_.applyChanges(batch.changes);
        if (refreshPending_) status(L"记录已保存，正在重试刷新列表。", true);
        else if (!busy_ && !groupDrag_ && IsWindowVisible(window_)) {
            // If Ctrl+C was followed immediately by opening History, advance
            // the initial selection only until the user moves or filters it.
            const bool follow = followFirst_ && !favoritesOnly_ && current() == *followFirst_ &&
                selectedIds().size() <= 1 && !hasQuery_ && activeFilters_.empty() &&
                !historyViewport_.rowOffset && !SendMessageW(list_, LB_GETTOPINDEX, 0, 0);
            if (follow && !store_.items().empty()) {
                contentDirty_ = false;
                rebuildCollections();
                rebuildList(store_.items().front().id);
                followFirst_ = current();
            } else {
                followFirst_.reset();
                refreshLibrary();
            }
        } else contentDirty_ = true;
    }
    if (followFirst_ && !monitor_.reading() && !writer_.pending()) followFirst_.reset();
    if (batch.failed) status(std::to_wstring(batch.failed) + L" 条剪贴记录保存失败，请检查容量和目录权限。", true);
}

void App::refreshPrivacy() {
    if (busy_ || groupDrag_ || !IsWindowVisible(window_)) { contentDirty_ = true; return; }
    if (followFirst_ && !favoritesOnly_ && current() == *followFirst_ && !hasQuery_) {
        SendMessageW(list_,LB_SETSEL,FALSE,-1);
        rebuildList(newestClip());
        followFirst_.reset();
    } else refreshLibrary();
}

void App::clearPrivatePreview() {
    SetWindowTextW(body_,L"");
    if (markdown_) SetWindowTextW(markdown_,L"");
    textPreview_.clear();
    previewTitle_.clear();
    lastPreview_.clear();
    lastPreviewId_ = 0;
    rendered_ = false;
}

bool App::applyPolicy(const PrivacyPolicy& next) {
    if (!store_.savePrivacy(next)) return false;
    policy_ = next;
    privacy_.configure(next);
    if (privacy_.expire()) cancelPaste();
    clearPrivatePreview();
    masked_.clear();
    searchIndex_.begin(L"",store_.revision());
    rowDate_.clear();
    maskRevision_ = 0;
    nextRetentionCheck_ = 0;
    updateOpenKeyLabels(true);
    InvalidateRect(window_,nullptr,FALSE);
    return true;
}

void App::privacySettings(HWND owner) {
    const bool nested = std::exchange(busy_,true);
    const auto db = DatabaseEncryption::inspect(store_.folder()/L"clipnest.sqlite3");
    const bool checked = pendingEncryption_ ? pendingEncryption_->encrypted : db && db->encrypted;
    const bool saved = editPrivacy(owner,policy_,db.has_value(),checked,
        [&](const PrivacyPolicy& next, bool encrypt) {
            if (!applyPolicy(next)) return false;
            pendingEncryption_.reset();
            if (db && encrypt != db->encrypted) {
                pendingEncryption_ = db;
                pendingEncryption_->encrypted = encrypt;
            }
            return true;
        });
    busy_ = nested;
    if (saved) {
        refreshPrivacy();
        status(pendingEncryption_ ? L"设置已保存，正常退出后更改数据库加密。" : L"隐私设置已保存。");
    }
}

void App::privacyTick() {
    const auto now = std::time(nullptr);
    if (policy_.pausedUntil && policy_.pausedUntil <= now) {
        policy_.pausedUntil = 0;
        updateOpenKeyLabels(true);
        InvalidateRect(window_,nullptr,FALSE);
    }
    if (privacy_.expire()) {
        if (PrivacySession::temporary(lastPreviewId_)) clearPrivatePreview();
        if (pending_ && std::any_of(pending_->payload.begin(),pending_->payload.end(),
            [](const Part& p) { return p.format == Format::NoHistory; })) cancelPaste();
        refreshPrivacy();
    }
    if (busy_ || groupDrag_) return;
    if (policy_.days && GetTickCount64() >= nextRetentionCheck_) {
        nextRetentionCheck_ = GetTickCount64()+60000;
        int removed = 0;
        if (!store_.expireHistory(now,removed)) status(L"定期清理未完成，稍后重试。",true);
        else if (removed) refreshPrivacy();
    }
}

void App::captureFailed(ClipboardMonitor::Failure reason) {
    outputStatus(reason == ClipboardMonitor::Failure::Busy ?
        L"剪贴板持续被占用，本次内容未记录，请重新复制。" : L"本次内容未保存，请检查可用空间后重新复制。", true);
}

void App::capture(bool notification) {
    if (monitor_.window()) return;
    Clip clip;
    Payload payload;
    const auto result = fallbackReader_.read(window_, captureTimer, notification, clip, payload, &privacy_);
    if (result == CaptureStream::Result::Temporary) refreshPrivacy();
    if (result == CaptureStream::Result::TimedOut) captureFailed(ClipboardMonitor::Failure::Busy);
    if (result != CaptureStream::Result::Captured) return;
    if (writer_.submit(window_, historyReadyMessage, store_.folder(), clip, payload)) return;
    collectHistory(true);
    if (!store_.capture(std::move(clip), std::move(payload))) captureFailed(ClipboardMonitor::Failure::Storage);
    else if (!busy_ && !groupDrag_ && IsWindowVisible(window_)) refreshLibrary();
    else contentDirty_ = true;
}

void App::edit(bool create, bool markdown) {
    if (!create && PrivacySession::temporary(current())) {
        status(L"临时内容不能编辑或保存到磁盘。",true);
        return;
    }
    if (!create && masked_.count(current())) {
        busy_ = true;
        const auto answer = MessageBoxW(window_,L"编辑器将显示完整内容。继续打开？",L"隐私保护",
                                       MB_YESNO | MB_DEFBUTTON2 | MB_ICONWARNING);
        busy_ = false;
        if (answer != IDYES) return;
    }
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
        editable = item.kind != Kind::Image && item.kind != Kind::Files;
        if (markdown && !editable) return;
        if (editable) {
            Payload payload;
            if (!store_.load(item.id, payload)) {
                status(L"无法读取剪贴正文。", true);
                return;
            }
            body = plainText(payload);
            if (item.kind == Kind::RichText && body.empty()) {
                if (markdown) {
                    status(L"该富文本没有可用的纯文本正文。");
                    return;
                }
                editable = false;
            } else if (item.kind == Kind::RichText && markdown) {
                // Only the explicit "new Markdown copy" command creates a separate editable clip.
                create = true;
                item.id = 0;
                item.keyword.clear();
                item.title += L" · Markdown";
                item.copied = std::time(nullptr);
                item.source = manualSource;
            }
        } else {
            body = item.text;
        }
    }

    const auto originalKind = item.kind;
    const auto originalTitle = item.title;
    if (markdown) item.kind = Kind::Markdown;
    auto focus = item.id;
    bool preserveRich = false;
    const auto persist = [&](Clip draft, const std::wstring& nextBody) {
        draft.title = trim(std::move(draft.title));
        draft.group = trim(std::move(draft.group));
        draft.tags = trim(std::move(draft.tags));
        draft.keyword = trim(std::move(draft.keyword));
        const bool changed = editable && nextBody != body;
        preserveRich = !create && changed && originalKind == Kind::RichText;
        if (draft.title.empty() || (changed && !create && draft.title == originalTitle &&
            originalTitle == bodyTitle(body, originalKind)))
            draft.title = bodyTitle(nextBody, draft.kind);
        if (draft.title.empty()) draft.title = kindName(draft.kind);
        if (create || changed) {
            draft.text = nextBody.substr(0, 16384);
            if (!draft.text.empty() && IS_HIGH_SURROGATE(draft.text.back())) draft.text.pop_back();
            if (draft.kind != Kind::Markdown) draft.kind = Kind::Text;
        }
        if (preserveRich) draft.copied = std::time(nullptr);
        const bool ok = create ? store_.add(draft, makeTextPayload(nextBody), &focus) :
            (changed ? store_.replace(draft, makeTextPayload(nextBody), preserveRich) : store_.update(draft));
        if (ok) item = std::move(draft);
        return ok;
    };
    busy_ = true;
    const bool accepted = editClip(window_, item, body, editable, create, persist);
    busy_ = false;
    if (!accepted) return;
    if (create && !item.pinned && favoritesOnly_) rememberFavorites();
    if (!folder_.empty() && item.pinned) folder_ = item.group;
    rebuildCollections();
    if (typeFilter_ && item.kind != originalKind) typeFilter_ = 0;
    if (create) {
        // Newly saved snippets must not disappear behind a filter or an
        // unassigned-only view that no longer includes them.
        const bool keepFolder = !folder_.empty() || rootOnly_;
        resetFilters();
        if (keepFolder && item.pinned) {
            folder_ = item.group;
            rootOnly_ = favoritesOnly_ && folder_.empty();
        }
        if (!item.pinned) favoritesOnly_ = false;
        closeSearch();
    }
    SendMessageW(list_, LB_SETSEL, FALSE, -1);
    rebuildList(focus);
    status(preserveRich ? L"已保存，原富文本保留在历史中。" : L"已保存。");
}

void App::outputStatus(std::wstring text, bool problem, bool queued) {
    if (queued && queuePosition_ < queue_.size()) {
        text = L"队列 " + std::to_wstring(queuePosition_ + 1) + L"/" + std::to_wstring(queue_.size()) +
               (problem ? L" 等待重试 · " : L" · ") + text;
    }
    KillTimer(window_, resultTimer);
    resultTip_.hide();
    if (!IsWindowVisible(window_) || IsIconic(window_) || GetForegroundWindow() != window_) {
        if (resultTip_.show(window_, text, u(420), u(22)) &&
            !SetTimer(window_, resultTimer, problem ? 3900 : 1500, nullptr)) resultTip_.hide();
    }
    status(std::move(text), problem);
}

bool App::payloadFor(uint64_t id, bool plain, Payload& payload, bool queued) {
    const auto fail = [&](const wchar_t* reason) {
        payload.clear();
        outputStatus(reason, true, queued);
        return false;
    };
    const auto* item = find(id);
    if (!item) return fail(queued ? L"记录已移除，可在队列菜单跳过。" : L"记录已移除，请重新选择。");
    const bool temporary = PrivacySession::temporary(id);
    if (temporary && !privacy_.load(id,payload)) return fail(L"临时内容已过期。");
    const auto read = temporary ? PayloadRead::Loaded : store_.outputSnapshot(id, payload);
    if (read == PayloadRead::Changed) {
        // A synchronous refresh can invalidate item and the visible row.
        syncNotes(true);
        return fail(L"收藏文件已变更，请核对预览后重试。");
    }
    if (read == PayloadRead::Busy) return fail(L"记录正在保存，请稍后重试。");
    if (read != PayloadRead::Loaded)
        return fail(item->pinned ? L"暂时无法读取收藏，请检查文件或同步状态。" : L"暂时无法读取记录，请重试。");
    if (!temporary && policy_.detect && PrivacySession::sensitive(payload)) restrictClipboard(payload);
    const bool templateText = (!item->keyword.empty() || item->source == manualSource) &&
        item->kind != Kind::Image && item->kind != Kind::Files;
    if (plain || templateText) {
        auto text = plainText(payload);
        if (text.empty() && checkOutput(payload) != OutputIssue::Empty) return fail(L"该格式不支持纯文本输出。");
        if (templateText) {
            auto expanded = expandSnippet(text);
            if (expanded.empty()) return fail(L"短语内容为空，未写入剪贴板。");
            if (!plain && expanded == text) return true;
            text = std::move(expanded);
        }
        auto converted = makeTextPayload(text);
        if (converted.empty()) return fail(L"文本过长，无法完整复制。");
        preservePrivacy(payload, converted);
        payload = std::move(converted);
    }
    switch (checkOutput(payload)) {
    case OutputIssue::Empty: return fail(L"内容为空，未写入剪贴板。");
    case OutputIssue::MissingFile: return fail(L"原文件已移走或删除。可按 Ctrl+Enter 使用路径。");
    case OutputIssue::InaccessibleFile: return fail(L"无法访问原文件，请检查设备和权限。");
    case OutputIssue::Unsupported: return fail(L"该格式不支持输出。");
    default: return true;
    }
}

void App::copyClip(uint64_t id, bool hideAfterCopy) {
    cancelPaste();
    const auto observed = GetClipboardSequenceNumber();
    Payload payload;
    if (payloadFor(id, false, payload))
        publish(std::move(payload), observed, {}, 0, hideAfterCopy ? OutputMode::CopyAndHide : OutputMode::Copy);
}

void App::cancelPaste() {
    pending_.reset();
    KillTimer(window_, pasteTimer);
}

void App::publish(Payload payload, DWORD observed, PasteTarget target, uint64_t queued, OutputMode mode) {
    cancelPaste();
    if (payload.empty()) {
        outputStatus(L"没有可输出的内容。", true, queued != 0);
        return;
    }
    const bool fromPanel = GetForegroundWindow() == window_ && IsWindowVisible(window_);
    pending_.emplace(PendingPaste{std::move(payload), target, observed, GetTickCount64() + 1400, queued, mode, fromPanel});
    // Copies don't need to wait for the hotkey to be released.
    if (!target.window || mode != OutputMode::Paste) finishPaste();
    if (pending_ && !SetTimer(window_, pasteTimer, 20, nullptr)) {
        cancelPaste();
        outputStatus(L"暂时无法写入剪贴板，请重试。", true, queued != 0);
    }
}

void App::finishPaste() {
    if (!pending_) return;
    const auto queued = pending_->queued;
    const auto fail = [&](const wchar_t* text) {
        cancelPaste();
        outputStatus(text, true, queued != 0);
    };
    if (busy_) return fail(L"正在处理其他操作，已取消本次粘贴。");
    const auto sequence = pending_->sequence;
    if (sequence && GetClipboardSequenceNumber() != sequence)
        return fail(L"剪贴板已有新内容，本次操作已取消。");
    const auto target = pending_->target;
    const auto mode = pending_->mode;
    const bool timeLeft = GetTickCount64() < pending_->deadline;
    if (timeLeft && target.window && ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_SHIFT) |
        GetAsyncKeyState(VK_MENU) | GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN) |
        GetAsyncKeyState('V')) & 0x8000)) return;

    DWORD written = 0;
    switch (writeClipboardChecked(window_, pending_->payload, sequence, written)) {
    case ClipboardWrite::Busy:
        if (timeLeft) return;
        return fail(L"剪贴板持续被占用，请重试。");
    case ClipboardWrite::Changed: return fail(L"剪贴板已更改，本次操作已取消。");
    case ClipboardWrite::Invalid: return fail(L"内容格式无效，无法写入剪贴板。");
    case ClipboardWrite::Failed: return fail(L"剪贴板写入未完成，请重试。");
    case ClipboardWrite::Written: break;
    }
    const bool fromPanel = pending_->fromPanel;
    const bool inTime = GetTickCount64() < pending_->deadline;
    cancelPaste();
    if (mode != OutputMode::Paste) {
        if (mode == OutputMode::CopyAndHide) ShowWindow(window_, SW_HIDE);
        outputStatus(L"已复制。", false);
        return;
    }
    if (!target.valid(window_)) {
        outputStatus(L"已复制，未找到有效目标，请手动粘贴。", true, queued != 0);
        return;
    }
    // Only an explicit action from our own palette may restore the old
    // foreground window. Global hotkeys must keep their original focus.
    if (inTime && fromPanel && GetForegroundWindow() == window_ && IsWindowVisible(window_))
        activatePasteTarget(target.window);
    if (inTime && sequence && target.ready(window_) && sendPaste(target.window, written)) {
        ShowWindow(window_, SW_HIDE);
        std::wstring result = L"已发送粘贴指令。";
        if (queued && queuePosition_ < queue_.size() && queue_[queuePosition_] == queued) {
            ++queuePosition_;
            result = L"队列 " + std::to_wstring(queuePosition_) + L"/" + std::to_wstring(queue_.size()) +
                     L" · " + result;
        }
        outputStatus(std::move(result), false);
        return;
    }
    if (written && written != GetClipboardSequenceNumber())
        outputStatus(L"剪贴板已有新内容，已取消自动粘贴。", true, queued != 0);
    else outputStatus(L"已复制，自动粘贴未完成。可按 Ctrl+V。", true, queued != 0);
}

void App::pasteSelection(bool plain, bool merge) {
    cancelPaste();
    const auto observed = GetClipboardSequenceNumber();
    const auto ids = selectedIds();
    if (ids.empty()) return;
    if (ids.size() > 1 || merge) {
        std::wstring combined;
        Payload restrictions;
        for (const auto id : ids) {
            Payload payload;
            if (!payloadFor(id, true, payload)) return;
            preservePrivacy(payload, restrictions);
            auto text = plainText(payload);
            if (combined.size() + text.size() > 15 * 1024 * 1024) {
                status(L"合并后的内容过大，请减少所选条目。", true);
                return;
            }
            if (!combined.empty()) combined += L"\r\n";
            combined += text;
        }
        auto merged = makeTextPayload(combined);
        preservePrivacy(restrictions, merged);
        publish(std::move(merged), observed, previous_);
        return;
    }
    Payload payload;
    if (payloadFor(ids.front(), plain, payload)) publish(std::move(payload), observed, previous_);
}

void App::bindCurrent(unsigned slot) {
    Clip item;
    Payload payload;
    const auto read = readClipboard(window_, item, payload, true, nullptr, &policy_);
    if (read == CaptureResult::Excluded) {
        outputStatus(L"当前隐私规则或来源应用禁止保存这条内容。", true);
        return;
    }
    if (read != CaptureResult::Captured) {
        status(L"当前剪贴板为空、被占用或不支持此格式。", true);
        return;
    }
    if (policy_.detect && PrivacySession::sensitive(payload)) {
        outputStatus(L"识别到敏感内容，未写入快捷槽位。", true);
        return;
    }
    collectHistory(true);
    item.copied = std::time(nullptr);
    uint64_t id = 0;
    if (!store_.capture(item, std::move(payload), &id)) {
        status(L"无法保存到快捷槽位。", true);
        return;
    }
    report(store_.saveShortcut(slot, id), L"已把当前剪贴板保存到槽位。", L"快捷槽位保存失败。");
    rebuildCollections();
    rebuildList(id);
}

void App::pasteSlot(unsigned slot, PasteTarget target) {
    cancelPaste();
    const auto observed = GetClipboardSequenceNumber();
    Payload payload;
    const auto id = store_.shortcut(slot);
    if (!id) outputStatus(L"该快捷槽位还没有内容。", true);
    else if (payloadFor(id, false, payload)) publish(std::move(payload), observed, target);
}

void App::pasteQueue(PasteTarget target) {
    if (pending_ && pending_->queued) {
        outputStatus(L"正在等待按键释放或剪贴板空闲。", false, true);
        return;
    }
    cancelPaste();
    if (queuePosition_ >= queue_.size()) {
        outputStatus(queue_.empty() ? L"尚未设置顺序粘贴队列。" : L"队列已结束，可返回上一项。", false);
        return;
    }
    const auto observed = GetClipboardSequenceNumber();
    const auto id = queue_[queuePosition_];
    Payload payload;
    if (payloadFor(id, false, payload, true)) publish(std::move(payload), observed, target, id);
}

void App::queueStep(int direction) {
    if (queue_.empty()) { outputStatus(L"尚未设置顺序粘贴队列。", false); return; }
    cancelPaste();
    if (direction < 0 && queuePosition_ > 0) --queuePosition_;
    if (direction > 0 && queuePosition_ < queue_.size()) ++queuePosition_;
    if (queuePosition_ == queue_.size()) outputStatus(L"队列已结束，可返回上一项。", false);
    else outputStatus(L"按 Ctrl+Alt+B 粘贴当前项。", false, true);
}

void App::queueMenu(HMENU menu) const {
    if (queue_.empty()) return;
    const HMENU sub = CreatePopupMenu();
    if (!sub) return;
    const bool available = queuePosition_ < queue_.size();
    const auto name = available ? L"⇥  顺序粘贴 " + std::to_wstring(queuePosition_ + 1) + L"/" +
                      std::to_wstring(queue_.size()) : std::wstring(L"⇥  顺序粘贴（已结束）");
    AppendMenuW(sub, available ? MF_STRING : MF_GRAYED, retryQueueId, L"↻  粘贴或重试当前项\tCtrl+Alt+B");
    AppendMenuW(sub, queuePosition_ ? MF_STRING : MF_GRAYED, backQueueId,
                backRegistered_ ? L"↑  返回上一项\tCtrl+Alt+Shift+B" : L"↑  返回上一项");
    AppendMenuW(sub, available ? MF_STRING : MF_GRAYED, skipQueueId, L"↓  跳过当前项");
    AppendMenuW(sub, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sub, MF_STRING, clearQueueId, L"×  清空队列");
    if (!AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), name.c_str())) DestroyMenu(sub);
}

void App::actions(HWND anchor, bool forSelection, bool tray, bool onlyFilters) {
    if (!tray) syncNotes(false);
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    const auto add = [](HMENU handle, UINT id, const wchar_t* label, bool enabled = true) {
        AppendMenuW(handle, MF_STRING | (enabled ? MF_ENABLED : MF_GRAYED), id, label);
    };
    // The clipboard listener can refresh the library while TrackPopupMenu is running.
    std::vector<std::wstring> menuFolders, menuSources;
    UINT sourceMenuId = folderMenuId;
    const auto privacyItems = [&] {
        add(menu,pauseId,policy_.active() ? L"Ⅱ  暂停记录 15 分钟" : L"▶  恢复记录");
        add(menu,privacyId,L"⚙  隐私与安全…");
        if (!privacy_.labels().empty()) add(menu,clearTemporaryId,L"×  清除临时敏感内容");
    };
    if (tray) {
        add(menu, showHistoryId, (L"打开历史\t" + hotkeyName(openKeys_[0])).c_str());
        add(menu, showFavoritesId, (L"打开收藏\t" + hotkeyName(openKeys_[1])).c_str());
        privacyItems();
        add(menu, settingsId, L"设置…");
        add(menu, helpId, L"快捷键");
    } else if (forSelection) {
        const auto ids = selectedIds();
        add(menu, pasteId, L"粘贴\tEnter", !ids.empty());
        add(menu, plainId, L"以纯文本粘贴\tCtrl+Enter", !ids.empty());
        add(menu, copyId, L"复制到系统剪贴板\tCtrl+C", ids.size() == 1);
        const auto* entry = find(current());
        const bool editable = ids.size() == 1 && entry && !PrivacySession::temporary(entry->id);
        add(menu, editId, L"编辑剪贴\tCtrl+E", editable);
        if (editable && entry->kind != Kind::Files && entry->kind != Kind::Image &&
                entry->kind != Kind::Markdown)
            add(menu, editMarkdownId, entry->kind == Kind::RichText ? L"从纯文本新建 Markdown 副本" : L"用 Markdown 编辑");
        add(menu, pinId, entry && entry->pinned ? L"取消收藏并移除收藏文件" : L"收藏", editable);
        if (entry && entry->pinned && ids.size() == 1) {
            if (favoritesOnly_) add(menu, featureId, featured_.count(entry->id) ? L"取消置顶" : L"置顶");
            add(menu, locateNoteId, L"在文件夹中显示 Markdown 文件");
            if (HMENU sub = CreatePopupMenu()) {
                menuFolders = store_.groups();
                add(sub, folderMenuId, L"未分组（根目录）", !entry->group.empty());
                for (size_t i = 0; i < menuFolders.size(); ++i) {
                    std::wstring label;
                    for (auto ch : menuFolders[i]) { if (ch == L'&') label += ch; label += ch; }
                    add(sub, folderMenuId + 1 + static_cast<UINT>(i), label.c_str(), menuFolders[i] != entry->group);
                }
                AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sub), L"移到分组");
            }
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, joinId, L"合并为一段粘贴", ids.size() > 1);
        add(menu, queueId, L"设为顺序粘贴队列", !ids.empty());
        HMENU slots = CreatePopupMenu();
        if (slots) {
            for (UINT slot = 1; slot <= 9; ++slot) {
                const auto* bound = display(store_.shortcut(slot));
                auto label = std::to_wstring(slot) + L"  ";
                if (!bound) label += L"空";
                else for (auto ch : oneLine(bound->title, 25)) {
                    if (ch == L'&') label += ch;
                    label += ch;
                }
                add(slots, bindId + slot, label.c_str(), editable);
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
        if (!onlyFilters) {
            add(menu, searchMenuId, L"查找\tCtrl+F");
            add(menu, newId, L"新建短语\tCtrl+N");
            add(menu, newMarkdownId, L"新建 Markdown\tCtrl+M");
            privacyItems();
            add(menu, settingsId, L"设置…");
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        }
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
        libraryOptions(folderMenuId, L"分组", L"全部分组", menuFolders, folder_);
        if (!onlyFilters) {
            add(menu, createGroupId, L"新建分组…");
            const auto& directories = store_.groups();
            if (std::find(directories.begin(), directories.end(), folder_) != directories.end()) {
                add(menu, renameGroupId, L"重命名当前分组…");
                add(menu, deleteGroupId, L"删除当前分组…");
            }
        }
        libraryOptions(sourceMenuId, L"来源", L"全部来源", menuSources, sourceFilter_);
        add(menu, clearFiltersId, L"清除筛选", typeFilter_ || timeFilter_ || !folder_.empty() || rootOnly_ || !sourceFilter_.empty());
        if (HMENU sorting = CreatePopupMenu()) {
            add(sorting, newestId, L"最新复制在前");
            add(sorting, oldestId, L"最早复制在前");
            add(sorting, titleSortId, L"按名称排序");
            CheckMenuRadioItem(sorting, newestId, titleSortId, sort_, MF_BYCOMMAND);
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sorting), L"排序方式");
        }
        if (!onlyFilters) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            add(menu, openNotesId, L"打开收藏文件夹");
            add(menu, changeNotesId, L"更换收藏文件夹…");
            add(menu, syncNotesId, L"重新同步收藏文件");
            const auto held = store_.heldCount();
            const auto recoveryCaption = held ? L"收藏恢复…（" + std::to_wstring(held) + L" 条待确认）" :
                std::wstring(L"收藏恢复…（回收站与历史版本）");
            add(menu, recoveryId, recoveryCaption.c_str());
            add(menu, exportId, L"备份收藏和分组");
            add(menu, importId, L"导入素材备份");
            add(menu, helpId, L"快捷键与使用方式");
        }
    }
    if (!onlyFilters) queueMenu(menu);
    if (!forSelection && !onlyFilters) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        add(menu, exitId, L"退出 CopiPop");
    }
    POINT point{};
    if (anchor == filters_ || anchor == more_) {
        RECT bounds{};
        GetWindowRect(anchor, &bounds);
        point = POINT{bounds.left, bounds.bottom + u(4)};
    } else {
        GetCursorPos(&point);
    }
    if (tray) SetForegroundWindow(window_);
    busy_ = true;
    const auto command = static_cast<UINT>(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON |
        TPM_TOPALIGN, point.x, point.y, 0, window_, nullptr));
    busy_ = false;
    DestroyMenu(menu);
    if (tray) PostMessageW(window_, WM_NULL, 0, 0);
    if (!command) return;
    if (forSelection && command >= folderMenuId && command - folderMenuId <= menuFolders.size()) {
        const auto* entry = find(current());
        if (!entry || !entry->pinned) return;
        auto moved = *entry;
        const auto index = command - folderMenuId;
        moved.group = index ? menuFolders[index - 1] : std::wstring{};
        if (!store_.update(moved)) { status(L"移动失败，请检查文件是否被占用。", true); return; }
        if (!folder_.empty()) folder_ = moved.group;
        rebuildCollections();
        rebuildList(moved.id);
        status(L"已移动收藏。");
        return;
    } else if (!tray && !forSelection && command >= folderMenuId && command < sourceMenuId) {
        const auto index = command - folderMenuId;
        folder_ = index ? menuFolders[index - 1] : std::wstring{};
        rootOnly_ = false;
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
    if (command == eraseId) {
        const auto ids = selectedIds();
        const auto count = std::count_if(ids.begin(),ids.end(),PrivacySession::temporary);
        if (count) {
            if (static_cast<size_t>(count) != ids.size()) {
                status(L"请分别清除临时内容和普通历史。",true);
                return;
            }
            cancelPaste();
            for (auto id : ids) privacy_.clear(id);
            refreshPrivacy();
            return;
        }
    }
    if (PrivacySession::temporary(current()) &&
        (command == pinId || (command > bindId && command <= bindId + 9))) {
        status(L"临时内容不能收藏或绑定槽位。",true);
        return;
    }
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
        if (ids.size() == 1) {
            report(store_.saveShortcut(command - bindId, ids.front()), L"已分配快捷槽位。", L"无法保存快捷槽位。");
            rebuildCollections();
            rebuildList(ids.front());
        }
        return;
    }
    if (command > unbindId && command <= unbindId + 9) {
        report(store_.saveShortcut(command - unbindId, 0), L"槽位已清空。", L"无法清空快捷槽位。");
        rebuildCollections();
        rebuildList();
        return;
    }
    switch (command) {
    case historyId:
    case favoritesId:
        selectPage(command == favoritesId ? Page::Favorites : Page::History);
        focusList();
        break;
    case expandId: setExpanded(!expanded_); break;
    case minimizeId: ShowWindow(window_, SW_MINIMIZE); break;
    case maximizeId: ShowWindow(window_, IsZoomed(window_) ? SW_RESTORE : SW_MAXIMIZE); break;
    case closeId: PostMessageW(window_, WM_CLOSE, 0, 0); break;
    case searchMenuId: openSearch(); break;
    case filtersId: actions(filters_, false, false, true); break;
    case emptyActionId:
        if (!visible_.empty()) {
            selectRow(0);
            focusList();
        } else if (hasQuery_ || !activeFilters_.empty()) {
            resetFilters();
            if (hasQuery_) closeSearch();
            else rebuildList();
            focusList();
        } else edit(true);
        break;
    case closeSearchId:
        closeSearch();
        focusList();
        break;
    case filterSummaryId:
    case clearFiltersId:
        resetFilters();
        rebuildList();
        focusList();
        break;
    case upgradeId: downloadUpgrade(); break;
    case newId: edit(true); break;
    case newMarkdownId: edit(true, true); break;
    case editMarkdownId: edit(false, true); break;
    case moreId: actions(more_, false); break;
    case addGroupId: doCommand(folder_.empty() ? createGroupId : childGroupId); break;
    case childGroupId:
    case createGroupId:
    case renameGroupId:
    case deleteGroupId: {
        const auto original = folder_;
        if (command != createGroupId && original.empty()) break;
        const std::filesystem::path relative(original);
        const bool child = command == childGroupId;
        std::wstring name = command == createGroupId || child ? L"" : relative.filename().wstring();
        busy_ = true;
        const bool deleting = command == deleteGroupId;
        const bool accepted = deleting ?
            MessageBoxW(window_, (L"将分组「" + original + L"」及其中所有文件和子文件夹移到回收站？\n"
                         L"该组收藏将取消，已同步的内容保留在历史中。").c_str(),
                         L"删除分组", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) == IDYES :
            editGroup(window_, name, child ? original : relative.parent_path().wstring());
        busy_ = false;
        if (!accepted || !syncNotes(true)) break;
        const auto target = child ? (relative / name).wstring() :
            command == renameGroupId ? (relative.parent_path() / name).wstring() : name;
        busy_ = true;
        const bool ok = deleting ? recycleGroup(window_, groupPath(store_.favoritesFolder(), original)) :
            command == createGroupId || child ? store_.createGroup(target) : store_.renameGroup(original, target);
        busy_ = false;
        if (!ok) { status(L"操作未完成，请检查分组名称、同名目录或文件占用。", true); break; }
        folder_ = deleting ? L"" : target;
        rootOnly_ = false;
        favoritesOnly_ = true;
        syncNotes(true);
        rebuildCollections();
        rebuildList();
        break;
    }
    case textPreviousId: navigateText(-1, textPreview_.pages().total() <= 1); break;
    case textNextId: navigateText(1, textPreview_.pages().total() <= 1); break;
    case pasteId: pasteSelection(false, false); break;
    case plainId: pasteSelection(true, false); break;
    case joinId: pasteSelection(true, true); break;
    case editId: edit(false); break;
    case copyId: {
        const auto ids = selectedIds();
        if (ids.size() == 1) copyClip(ids.front(), false);
        break;
    }
    case retryQueueId: pasteQueue(previous_); break;
    case backQueueId: queueStep(-1); break;
    case skipQueueId: queueStep(1); break;
    case clearQueueId:
        cancelPaste();
        queue_.clear();
        queuePosition_ = 0;
        outputStatus(L"已清空队列，原记录仍保留。", false);
        break;
    case queueId:
        cancelPaste();
        queue_ = selectedIds();
        queuePosition_ = 0;
        if (!queue_.empty()) outputStatus(L"按 Ctrl+Alt+B 逐条粘贴。", false, true);
        break;
    case featureId: {
        const auto id = current();
        if (!favoritesOnly_ || !id || selectedIds().size() != 1) break;
        const bool enable = featured_.count(id) == 0;
        if (!store_.setFavoritePin(id, enable)) { status(L"无法修改置顶状态。", true); break; }
        rebuildList(id);
        focusList();
        break;
    }
    case pinId: {
        const auto* entry = find(current());
        if (!entry || selectedIds().size() != 1) break;
        const auto id = entry->id;
        const bool pin = !entry->pinned;
        const bool ok = store_.toggleFavorite(id);
        if (ok) {
            lastUnpinned_ = pin ? 0 : id;
            rebuildCollections();
            rebuildList(id);
            focusList();
        }
        report(ok, pin ? L"已收藏。" : L"已取消收藏，保留 30 天。Ctrl+Z 撤销。",
               L"无法修改收藏。请检查同名文件、外部修改和目录权限。");
        break;
    }
    case eraseId: {
        const auto ids = selectedIds();
        if (ids.empty()) break;
        busy_ = true;
        const auto pins = std::count_if(ids.begin(), ids.end(), [this](uint64_t id) {
            const auto* clip = find(id);
            return clip && clip->pinned;
        });
        auto question = L"删除选中的 " + std::to_wstring(ids.size()) + L" 条记录？";
        if (pins) question += L"\n将移除 " + std::to_wstring(pins) + L" 个收藏文件，收藏可在「更多 → 收藏恢复」恢复 30 天。";
        if (ids.size() > static_cast<size_t>(pins)) question += L"\n普通历史删除后无法恢复。";
        question += L"\n相关快捷槽位将清空。";
        const auto answer = MessageBoxW(window_, question.c_str(),
            L"删除记录", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
        busy_ = false;
        if (answer == IDYES) {
            const bool ok = store_.eraseMany(ids);
            rebuildCollections();
            rebuildList();
            report(ok, L"已删除所选条目。", L"删除未完成，请检查收藏文件是否被修改或占用。");
        }
        break;
    }
    case undoFavoriteId:
    case recoveryId: {
        const bool undo = command == undoFavoriteId;
        syncNotes(true);
        std::vector<RecoveryItem> chosen;
        bool confirmMissing = false;
        const auto entries = store_.recoveryItems();
        if (undo) {
            for (const auto& item : entries)
                if (item.kind == RecoveryKind::Removed && item.clip == lastUnpinned_ && !item.hidden)
                    chosen.push_back(item);
        } else {
            busy_ = true;
            const bool accepted = chooseRecovery(window_, entries, chosen, confirmMissing);
            busy_ = false;
            if (!accepted) break;
        }
        if (chosen.empty()) break;
        // Explorer can change the folder while this dialog is open.
        syncNotes(true);
        if (!store_.recoverFavorites(chosen, confirmMissing)) {
            status(L"未恢复，请检查同名文件、外部修改或目录权限。现有内容已保留。", true);
            break;
        }
        lastUnpinned_ = 0;
        syncNotes(true);
        rebuildCollections();
        rebuildList(chosen.front().clip);
        status(confirmMissing ? L"所选收藏已转入回收站，保留 30 天。" : L"已恢复所选内容。");
        break;
    }
    case openNotesId:
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", store_.favoritesFolder().c_str(),
                                                   nullptr, nullptr, SW_SHOWNORMAL)) <= 32)
            status(L"无法打开收藏文件夹。", true);
        break;
    case locateNoteId: {
        const auto path = store_.favoriteFile(current());
        if (path.empty()) { status(L"无法定位收藏文件。", true); break; }
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) ||
            FAILED(SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0))) status(L"无法定位收藏文件。", true);
        CoTaskMemFree(pidl);
        break;
    }
    case changeNotesId: {
        busy_ = true;
        const auto path = chooseLibraryFile(window_, false, true);
        const bool confirmed = !path.empty() && MessageBoxW(window_,
            L"将收藏以明文复制到所选目录，并把其中及子文件夹中的 Markdown 文件加入收藏。旧目录保留为备份。继续吗？",
            L"更换收藏文件夹", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES;
        busy_ = false;
        if (confirmed && syncNotes(true)) {
            const bool ok = store_.changeFavoritesFolder(path);
            report(ok, L"已更换收藏文件夹。", L"更换失败，请检查目录权限或同名文件。");
            if (ok) { watchNotes(); syncNotes(true); }
        }
        break;
    }
    case syncNotesId:
        if (syncNotes(true)) {
            if (!store_.heldCount()) status(L"已同步收藏文件。");
        }
        break;
    case exportId:
    case importId: {
        const bool save = command == exportId;
        busy_ = true;
        const auto path = chooseLibraryFile(window_, save);
        busy_ = false;
        if (!path.empty()) {
            const bool ok = save ? syncNotes(true) && store_.exportLibrary(path) : store_.importLibrary(path);
            if (ok && !save) {
                rebuildCollections();
                rebuildList();
            }
            report(ok, save ? L"素材备份已保存。" : L"素材已导入。",
                save ? L"备份失败，请检查目标路径。" : L"导入失败，备份可能损坏或超出存储上限。");
        }
        break;
    }
    case privacyId: privacySettings(window_); break;
    case pauseId: {
        auto next = policy_;
        next.pausedUntil = policy_.active() ? std::time(nullptr)+900 : 0;
        next.recording = true;
        if (!applyPolicy(next)) { status(L"无法保存记录设置。",true); break; }
        refreshPrivacy();
        status(policy_.active() ? L"已恢复记录。" : L"已暂停记录 15 分钟。");
        break;
    }
    case clearTemporaryId:
        cancelPaste();
        privacy_.clear();
        if (PrivacySession::temporary(lastPreviewId_)) clearPrivatePreview();
        refreshPrivacy();
        status(L"已清除临时敏感内容。");
        break;
    case optionsId:
    case settingsId: {
        busy_ = true;
        const bool saved = editOpenKeys(window_, openKeys_, [this](const OpenHotkeys& keys) {
            return applyOpenKeys(keys);
        }, [this](HWND owner) { privacySettings(owner); });
        busy_ = false;
        if (contentDirty_) refreshPrivacy();
        if (saved) status(L"全局快捷键已更新。");
        break;
    }
    case helpId:
        busy_ = true;
        MessageBoxW(window_, (hotkeyName(openKeys_[0]) + L"  打开历史\n" +
            hotkeyName(openKeys_[1]) + L"  打开上次查看的收藏，再按一次收起\n"
            L"Enter  粘贴选中条目    Ctrl+Enter  纯文本粘贴\n"
            L"Ctrl+C  复制单条    Ctrl+A  全选当前列表\n"
            L"Ctrl+F  查找剪贴或输入短语缩写，按 Enter 粘贴\n"
            L"F3 / Shift+F3  下一处 / 上一处正文匹配\n"
            L"Ctrl+Page Up / Page Down  长文翻页，复制和粘贴仍用全文\n"
            L"Ctrl+N  新建短语    Ctrl+M  新建 Markdown\n"
            L"Ctrl+E  编辑选中条目    Ctrl+S  保存\n"
            L"Markdown 编辑时 Ctrl+P  切换预览\n"
            L"Ctrl / Shift 多选，可合并或设为顺序粘贴队列\n"
            L"Ctrl+Alt+B  粘贴队列当前项，未发送时可重试\n"
            L"更多 → 顺序粘贴  返回上一项、跳过或清空（默认 Ctrl+Alt+Shift+B 返回）\n"
            L"Ctrl+Alt+Shift+1–9  粘贴槽位\n"
            L"Ctrl+Alt+Shift+F1–F9  复制系统剪贴板到槽位\n"
            L"从预览标题向其他应用拖动可拖放剪贴\n"
            L"Esc  结束查找，或将窗口收回托盘\n"
            L"托盘菜单可完全退出 CopiPop。").c_str(),
            (std::wstring(L"CopiPop ") + versionLabel).c_str(), MB_OK | MB_ICONINFORMATION);
        busy_ = false;
        break;
    case showHistoryId: show(Page::History); break;
    case showFavoritesId: show(Page::Favorites); break;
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

void App::rememberFavorites() {
    auto& view = lastFavorites_.emplace();
    view.group = folder_;
    view.rootOnly = rootOnly_;
    view.selected = current();
    const auto top = static_cast<size_t>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    if (top < visible_.size()) {
        view.top = visible_[top].id;
        view.offset = MulDiv(historyViewport_.rowOffset, 96, dpi_);
    }
    if (view.selected && !multiple_ && !image_) {
        const auto body = rendered_ ? markdown_ : body_;
        view.preview = static_cast<int>(SendMessageW(body, EM_GETFIRSTVISIBLELINE, 0, 0));
    }
}

void App::restoreFavoriteScroll() {
    const auto& view = *lastFavorites_;
    if (!view.selected || current() != view.selected) return;
    // Anchor to clip IDs so that incoming clipboard items cannot shift the viewport.
    const auto top = std::find_if(visible_.begin(), visible_.end(),
        [&](const HistoryRow& row) { return row.id == view.top; });
    if (top != visible_.end()) {
        RECT bounds{};
        GetClientRect(list_, &bounds);
        const int row = u(pocket_.rowDip());
        const int pixels = std::max<int>(0, static_cast<int>(visible_.size()) * row - bounds.bottom);
        // A native keyboard scroll can leave a partial row of space at the bottom.
        // Keep that exact anchor on reopen, but clamp smooth wheel offsets to the last pixel.
        const int limit = view.offset ? pixels : ((pixels + row - 1) / row) * row;
        const int pos = (std::min)(limit, static_cast<int>(top - visible_.begin()) * row +
            u((std::min)(view.offset, pocket_.rowDip() - 1)));
        historyViewport_.rowOffset = pos % row;
        SendMessageW(list_, LB_SETTOPINDEX, pos / row, 0);
        InvalidateRect(list_, nullptr, FALSE);
    }
    if (!multiple_ && !image_ && !textPreview_.pages().total()) {
        const auto body = rendered_ ? markdown_ : body_;
        const auto first = SendMessageW(body, EM_GETFIRSTVISIBLELINE, 0, 0);
        if (first != view.preview) SendMessageW(body, EM_LINESCROLL, 0, view.preview - first);
    }
}

void App::refreshLibrary() {
    const auto top = static_cast<size_t>(SendMessageW(list_, LB_GETTOPINDEX, 0, 0));
    const auto offset = historyViewport_.rowOffset;
    const auto anchor = !favoritesOnly_ && (top || offset) && top < visible_.size() ? visible_[top].id : 0;
    contentDirty_ = false;
    if (favoritesOnly_) rememberFavorites();
    rebuildCollections();
    rebuildList();
    if (favoritesOnly_) restoreFavoriteScroll();
    else if (anchor) {
        const auto match = std::find_if(visible_.begin(), visible_.end(), [anchor](const HistoryRow& row) {
            return row.id == anchor;
        });
        if (match != visible_.end()) {
            SendMessageW(list_, LB_SETTOPINDEX, match - visible_.begin(), 0);
            historyViewport_.rowOffset = offset;
        }
    }
}

void App::selectPage(Page page, bool newest) {
    const bool favorites = page == Page::Favorites;
    if (favorites) syncNotes(false);
    if (favorites == favoritesOnly_ && !newest) {
        if (contentDirty_) refreshLibrary();
        return;
    }
    if (favoritesOnly_) rememberFavorites();
    setExpanded(false);
    closeSearch();
    resetFilters();
    favoritesOnly_ = favorites;
    if (std::exchange(contentDirty_, false)) rebuildCollections();
    if (favorites) {
        if (!lastFavorites_) lastFavorites_ = store_.favoriteView();
        const auto& group = lastFavorites_->group;
        // A folder can be renamed or removed while the history tab is active.
        if (std::binary_search(folders_.begin(), folders_.end(), group)) folder_ = group;
        rootOnly_ = lastFavorites_->rootOnly;
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        rebuildList(lastFavorites_->selected);
        restoreFavoriteScroll();
    } else if (newest) {
        SendMessageW(list_, LB_SETSEL, FALSE, -1);
        rebuildList(newestClip());
    } else rebuildList();
}

void App::rememberTarget(HWND candidate) {
    if (candidate == window_ || (candidate && GetAncestor(candidate, GA_ROOTOWNER) == window_)) return;
    const auto next = PasteTarget::from(candidate, window_);
    // WM_ACTIVATE can arrive after the old window lost its focused control.
    if (next.window && previous_.window == next.window && previous_.process == next.process &&
        previous_.thread == next.thread && previous_.focus && !next.focus) return;
    previous_ = next;
}

void App::show(Page page) {
    rememberTarget(GetForegroundWindow());
    if (auto popup = GetLastActivePopup(window_); busy_ && popup != window_) {
        SetForegroundWindow(popup);
        return;
    }
    const bool reopening = !IsWindowVisible(window_) || IsIconic(window_);
    if (page == Page::Resume) page = favoritesOnly_ ? Page::Favorites : Page::History;
    const bool newest = page == Page::History && (reopening || favoritesOnly_);
    followFirst_.reset();
    if (newest) collectHistory();
    selectPage(page, newest);
    if (newest && (monitor_.reading() || writer_.pending())) followFirst_ = current();
    ShowWindow(window_, IsIconic(window_) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(window_);
    if (expanded_) SetFocus(expand_);
    else if (GetWindowTextLengthW(search_)) openSearch();
    else focusList();
}

void App::hideAndReturnFocus() {
    ShowWindow(window_, SW_HIDE);
    if (previous_.valid(window_)) activatePasteTarget(previous_.window);
}

bool App::pollRailMessage(MSG& message) {
    if (railFrames_.wait()) advanceRail();
    return PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE) != FALSE;
}

int App::nextMessage(MSG& message) {
    while (railMotion_.running()) {
        if (pollRailMessage(message)) return message.message == WM_QUIT ? 0 : 1;
    }
    return GetMessageW(&message, nullptr, 0, 0);
}

bool App::handleInput(const MSG& message) {
    if (busy_ || !IsWindowVisible(window_)) return false;
    trackRail(message);
    if (message.message == WM_MOUSEWHEEL &&
        (message.hwnd == window_ || IsChild(window_, message.hwnd))) {
        POINT point{GET_X_LPARAM(message.lParam), GET_Y_LPARAM(message.lParam)};
        const auto target = WindowFromPoint(point);
        if (target == tree_.window || target == railHost_) {
            ScreenToClient(railHost_, &point);
            if (message.hwnd != tree_.window && (target == tree_.window || groupScroll_.hit(point))) {
                SendMessageW(tree_.window, message.message, message.wParam, message.lParam);
                return true;
            }
        } else if (target == list_ && message.hwnd != list_) {
            SendMessageW(list_, message.message, message.wParam, message.lParam);
            return true;
        }
    }
    if (message.message != WM_KEYDOWN && message.message != WM_SYSKEYDOWN) return false;
    const auto key = message.wParam;
    const auto focus = GetFocus();
    const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (!expanded_ && !groupDrag_ && key == VK_RIGHT && !control &&
        (focus == favorites_ || focus == history_ || focus == options_)) {
        setRailOpen(true);
        railKeyboard_ = true;
        const HWND target = favoritesOnly_ ? tree_.window : typeButtons_[typeFilter_];
        SetFocus(IsWindowVisible(target) ? target : typeButtons_.front());
        return true;
    }
    if (railOpen_ && railControl(focus) && key >= VK_LEFT && key <= VK_DOWN) {
        cancelRailTimer();
        railKeyboard_ = true;
    }
    if (key == VK_F3 && textPreview_.pages().total()) {
        navigateText(GetKeyState(VK_SHIFT) & 0x8000 ? -1 : 1, false);
        return true;
    }
    if (control && (key == VK_PRIOR || key == VK_NEXT) && textPreview_.pages().count() > 1) {
        navigateText(key == VK_PRIOR ? -1 : 1, true);
        return true;
    }
    if (key == VK_ESCAPE) {
        if (groupDrag_) { endGroupDrag(); return true; }
        if (railOpen_ && railControl(focus)) { setRailOpen(false); return true; }
        if (expanded_) {
            setExpanded(false);
            return true;
        }
        if (searching_) {
            closeSearch();
            focusList();
            return true;
        }
        hideAndReturnFocus();
        return true;
    }
    if (focus == search_ && (key == VK_DOWN || key == VK_UP) && !visible_.empty()) {
        SetFocus(list_);
        if (key == VK_UP) navigate(-1);
        return true;
    }
    if (key == VK_RETURN && (focus == search_ || focus == list_ || (expanded_ && focus == expand_))) {
        if (focus == search_ && !control) {
            const auto query = fold(trim(controlText(search_)));
            if (!query.empty()) {
                for (const auto& row : visible_) {
                    const auto* item = find(row.id);
                    if (!item || item->keyword.empty() || fold(item->keyword) != query) continue;
                    cancelPaste();
                    const auto observed = GetClipboardSequenceNumber();
                    Payload payload;
                    if (payloadFor(row.id, false, payload)) publish(std::move(payload), observed, previous_);
                    return true;
                }
            }
        }
        pasteSelection(control, false);
        return true;
    }
    // Owner-drawn buttons do not receive the default dialog Enter action.
    if (key == VK_RETURN && focus && IsChild(window_, focus) && IsWindowEnabled(focus) &&
        (SendMessageW(focus, WM_GETDLGCODE, 0, 0) & DLGC_BUTTON)) {
        SendMessageW(focus, BM_CLICK, 0, 0);
        return true;
    }
    if (focus == list_ && control && key == 'Z' && lastUnpinned_) {
        doCommand(undoFavoriteId);
        return true;
    }
    if (focus == list_ && (key == VK_DELETE || (control && key == 'C'))) {
        doCommand(key == VK_DELETE ? eraseId : copyId);
        return true;
    }
    if (control && (key == 'M' || key == 'E') && !(GetKeyState(VK_MENU) & 0x8000)) {
        doCommand(key == 'M' ? newMarkdownId : editId);
        return true;
    }
    if (control && !(GetKeyState(VK_MENU) & 0x8000)) {
        if (key == 'N') { doCommand(newId); return true; }
        if (key == 'A') {
            if (focus == list_) {
                SendMessageW(list_, LB_SETSEL, TRUE, -1);
                preview();
                return true;
            }
            if (focus == search_ || focus == body_ || focus == markdown_) {
                SendMessageW(focus, EM_SETSEL, 0, -1);
                return true;
            }
        }
    }
    if (control && key == 'F' && !(GetKeyState(VK_MENU) & 0x8000)) {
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
    case WM_NCCALCSIZE:
        if (wParam) {
            // Keep the system resize borders, replacing just the caption with the app header.
            auto& client = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam)->rgrc[0];
            const auto top = client.top;
            const auto left = client.left;
            DefWindowProcW(window_, message, wParam, lParam);
            client.top = top + (IsZoomed(window_) ? client.left - left : 0);
            return 0;
        }
        break;
    case WM_NCHITTEST: {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(window_, &pt);
        RECT bounds{};
        GetClientRect(window_, &bounds);
        if (!IsZoomed(window_) && pt.y >= 0 && pt.y < u(6)) {
            if (pt.x < u(8)) return HTTOPLEFT;
            if (pt.x >= bounds.right - u(8)) return HTTOPRIGHT;
            return HTTOP;
        }
        if (!PtInRect(&bounds, pt)) break;
        if (!expanded_ && PtInRect(&rail_, pt))
            return pt.y < pocket_.navTop ? HTCAPTION : HTCLIENT;
        if (searching_ && !expanded_ && PtInRect(&searchBox_, pt)) return HTCLIENT;
        if (pt.y < u(32) || (!expanded_ && pt.x < sidebar_.right && pt.y < listBox_.top)) {
            if (ChildWindowFromPointEx(window_, pt, CWP_SKIPINVISIBLE) == window_) return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_NCACTIVATE:
        return DefWindowProcW(window_, WM_NCACTIVATE, wParam, -1);
    case WM_CREATE:
        if (!initialize()) return -1;
        SetWindowPos(window_, nullptr, 0, 0, 0, 0,
            SWP_NOZORDER | SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
        return 0;
    case WM_DPICHANGED: {
        alignHistory();
        dpi_ = HIWORD(wParam);
        refreshIcons();
        fonts();
        const auto& target = *reinterpret_cast<const RECT*>(lParam);
        SetWindowPos(window_, nullptr, target.left, target.top, target.right - target.left,
            target.bottom - target.top, SWP_NOACTIVATE | SWP_NOZORDER);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
        // Keep the content area usable even when the OS resize frame has
        // different scaling from the client (e.g. during a monitor change).
        const auto systemDpi = GetDpiForWindow(window_);
        const int border = GetSystemMetricsForDpi(SM_CXSIZEFRAME, systemDpi) +
                           GetSystemMetricsForDpi(SM_CXPADDEDBORDER, systemDpi);
        info->ptMinTrackSize.x = u(664) + 2 * border;
        info->ptMinTrackSize.y = u(434) + border;
        return 0;
    }
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) {
            if (groupDrag_) endGroupDrag();
            setRailOpen(false);
        } else if (search_) {
            layout();
            const auto action = IsZoomed(window_) ? L"还原" : L"最大化";
            if (controlText(maximize_) != action) {
                SetWindowTextW(maximize_, action);
                ui::tip(tips_, maximize_, action, true);
            }
            preview();
        }
        return 0;
    case WM_SHOWWINDOW:
        if (!wParam) {
            if (groupDrag_) endGroupDrag();
            setRailOpen(false);
            if (PrivacySession::temporary(lastPreviewId_)) {
                SetWindowTextW(body_,L"");
                if (markdown_) SetWindowTextW(markdown_,L"");
                lastPreview_.clear();
                lastPreviewId_ = 0;
            }
            followFirst_.reset();
            historyViewport_.releaseBuffer();
            if (image_) DeleteObject(std::exchange(image_, nullptr));
            imageId_ = 0;
            imageLoader_.cancel();
            imagePending_ = false;
            selectedPreview_ = {};
            textPreview_.clear();
            possibleTail_ = false;
            searchIndex_.begin(L"", store_.revision());
            thumbnails_.request(window_, thumbnailsReadyMessage, u(thumbnailSize), {});
        } else if (search_) {
            if (hasQuery_) searchIndex_.begin(fold(trim(controlText(search_))), store_.revision());
            layout();
            preview();
        }
        break;
    case WM_PRINTCLIENT:
        if (wParam) draw(reinterpret_cast<HDC>(wParam));
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        auto dc = BeginPaint(window_, &paint);
        auto& r = paint.rcPaint;
        const int w = r.right - r.left, h = r.bottom - r.top;
        // An expanding rail covers the invalidated strip completely. In that
        // case Windows still sends WM_PAINT, with an empty client update.
        // Do not fall through to drawing the full page on the display DC.
        if (w <= 0 || h <= 0) {
            EndPaint(window_, &paint);
            return 0;
        }
        auto buffer = CreateCompatibleDC(dc);
        auto bitmap = buffer ? CreateCompatibleBitmap(dc, w, h) : nullptr;
        if (bitmap) {
            auto previous = SelectObject(buffer, bitmap);
            SetViewportOrgEx(buffer, -r.left, -r.top, nullptr);
            draw(buffer);
            BitBlt(dc, r.left, r.top, w, h, buffer, r.left, r.top, SRCCOPY);
            SelectObject(buffer, previous);
            DeleteObject(bitmap);
        } else draw(dc);
        if (buffer) DeleteDC(buffer);
        EndPaint(window_, &paint);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto control = reinterpret_cast<HWND>(lParam);
        HDC dc = reinterpret_cast<HDC>(wParam);
        const auto color = control == list_ ? fieldSurface : panel;
        SetTextColor(dc, control == feedback_ ? (feedbackProblem_ ? danger : muted) : ink);
        SetBkColor(dc, color);
        SetDCBrushColor(dc, color);
        return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
    }
    case WM_MEASUREITEM: {
        auto* item = reinterpret_cast<MEASUREITEMSTRUCT*>(lParam);
        if (item->CtlID == listId) {
            item->itemHeight = u(pocket_.rowDip());
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM:
        if (drawItem(*reinterpret_cast<DRAWITEMSTRUCT*>(lParam))) return TRUE;
        break;
    case captureFailureMessage:
        captureFailed(static_cast<ClipboardMonitor::Failure>(wParam));
        return 0;
    case WM_CLIPBOARDUPDATE:
        capture();
        return 0;
    case WM_TIMER:
        if (wParam == railTimer) {
            if (!railPending_) return 0;
            if (busy_ || groupDrag_ || !IsWindowEnabled(window_) || !IsWindowVisible(window_)) {
                cancelRailTimer();
                return 0;
            }
            if (GetCapture()) return 0; // Wait until a scrollbar or button press is released.
            setRailOpen(pointerOnRail(), true);
            return 0;
        }
        if (wParam == dragTimer && groupDrag_) {
            POINT pt{};
            GetCursorPos(&pt);
            ScreenToClient(tree_.window, &pt);
            RECT box{};
            GetClientRect(tree_.window, &box);
            if (PtInRect(&box, pt)) {
                if (pt.y < u(12) || pt.y > box.bottom-u(12))
                    SendMessageW(tree_.window, WM_VSCROLL, pt.y < u(12) ? SB_LINEUP : SB_LINEDOWN, 0);
                else if (groupDrag_->hover && GetTickCount64() - groupDrag_->since > 550)
                    TreeView_Expand(tree_.window, groupDrag_->hover, TVE_EXPAND);
                MapWindowPoints(tree_.window, window_, &pt, 1);
                trackGroupDrag(pt, false);
            }
            return 0;
        }
        if (wParam == notesTimer) {
            privacyTick();
            collectHistory();
            if (!busy_ && !groupDrag_ && IsWindowVisible(window_) && contentDirty_) refreshLibrary();
            syncNotes(false);
        }
        else if (wParam == captureTimer) capture(false);
        else if (wParam == pasteTimer) finishPaste();
        else if (wParam == resultTimer) { KillTimer(window_, resultTimer); resultTip_.hide(); }
        else if (wParam == feedbackTimer) status(L"");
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
    case notesReadyMessage:
        if (scanPending_) syncNotes(false);
        return 0;
    case historyReadyMessage:
        if (wParam) refreshPrivacy();
        collectHistory();
        return 0;
    case imageReadyMessage:
        if (auto result = imageLoader_.take()) {
            imagePending_ = false;
            if (image_) DeleteObject(image_);
            image_ = result->bitmap.release();
            imageInfo_ = result->info;
            preview();
        }
        return 0;
    case textReadyMessage:
        if (textPreview_.collect() && IsWindowVisible(window_)) preview();
        return 0;
    case searchReadyMessage:
        if (longSearch_.collect()) {
            if (!longSearch_.complete()) status(L"部分长文本暂时无法搜索，请重新输入关键词。", true);
            if (!busy_ && !groupDrag_ && IsWindowVisible(window_)) rebuildList();
            else contentDirty_ = true;
        }
        return 0;
    case thumbnailsReadyMessage:
        if (thumbnails_.collect() && IsWindowVisible(list_)) InvalidateRect(list_, nullptr, FALSE);
        return 0;
    case WM_HOTKEY: {
        if (busy_) return 0;
        const int id = static_cast<int>(wParam);
        if (id == openKeys_[1].id()) {
            if (favoritesOnly_ && IsWindowVisible(window_) && !IsIconic(window_) && GetForegroundWindow() == window_)
                hideAndReturnFocus();
            else show(Page::Favorites);
            return 0;
        }
        if (id == openKeys_[0].id()) {
            show(Page::History);
            return 0;
        }
        const auto target = PasteTarget::from(GetForegroundWindow(), window_);
        if (id == queueHotkey) pasteQueue(target);
        else if (id == backKey.id()) queueStep(-1);
        else if (id > pasteSlotHotkey && id <= pasteSlotHotkey + 9) pasteSlot(id - pasteSlotHotkey, target);
        else if (id > saveSlotHotkey && id <= saveSlotHotkey + 9) bindCurrent(id - saveSlotHotkey);
        return 0;
    }
    case revealMessage:
        show();
        return 0;
    case trayMessage:
        if (busy_) return 0;
        if (lParam == WM_LBUTTONUP || lParam == WM_LBUTTONDBLCLK) show();
        else if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU) {
            rememberTarget(GetForegroundWindow());
            actions(nullptr, false, true);
        }
        return 0;
    case WM_ENTERSIZEMOVE:
    case WM_ENTERMENULOOP:
    case WM_ENABLE:
        // Nested native loops take over the message pump. Do not leave a partial overlay.
        if (message == WM_ENABLE && wParam) {
            if (railOpen_) scheduleRail(pointerOnRail());
        } else if (railMotion_.running()) setRailOpen(railOpen_);
        break;
    case WM_EXITMENULOOP:
        if (railOpen_) scheduleRail(pointerOnRail());
        break;
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE) {
            if (!busy_ && !groupDrag_) setRailOpen(false);
        } else {
            if (!busy_ && list_) syncNotes(false);
            if (!busy_) rememberTarget(reinterpret_cast<HWND>(lParam));
        }
        break;
    case WM_NOTIFY:
        if (lParam && reinterpret_cast<NMHDR*>(lParam)->hwndFrom == tree_.window)
            return treeNotify(*reinterpret_cast<NMHDR*>(lParam));
        break;
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
        if (groupDrag_) {
            trackGroupDrag({GET_X_LPARAM(lParam),GET_Y_LPARAM(lParam)}, message == WM_LBUTTONUP);
            return 0;
        }
        break;
    case WM_CAPTURECHANGED:
    case WM_CANCELMODE:
        if (groupDrag_) endGroupDrag();
        break;
    case WM_COMMAND: {
        const auto id = LOWORD(wParam);
        const auto event = HIWORD(wParam);
        if (id == searchId && event == EN_CHANGE) rebuildList();
        else if (id == searchId && (event == EN_SETFOCUS || event == EN_KILLFOCUS))
            InvalidateRect(window_, &searchBox_, FALSE);
        else if (id == listId && event == LBN_SELCHANGE) {
            if (!feedbackText_.empty()) status(L"");
            else preview();
        }
        else if (id == listId && event == LBN_DBLCLK && !busy_) {
            if (favoritesOnly_) copyClip(current(), true);
            else pasteSelection(false, false);
        }
        else if (id >= newId && !busy_) doCommand(id);
        return 0;
    }
    case WM_CONTEXTMENU:
        if (reinterpret_cast<HWND>(wParam) == tree_.window && !busy_) {
            groupMenu({GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)});
            return 0;
        }
        if (reinterpret_cast<HWND>(wParam) == list_) {
            POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            if (point.x != -1 || point.y != -1) {
                ScreenToClient(list_, &point);
                const auto index = hitRow(point);
                if (index < 0) return 0;
                if (SendMessageW(list_, LB_GETSEL, index, 0) <= 0) selectRow(index);
            }
            actions(list_, true);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (!expanded_ && searching_ && PtInRect(&searchBox_, point)) {
            openSearch();
            return 0;
        }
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
    case WM_QUERYENDSESSION:
        collectHistory(true);
        return TRUE;
    case WM_DESTROY:
        closing_ = true;
        cancelRailTimer();
        railFrames_.stop();
        KillTimer(window_, captureTimer);
        if (monitor_.window()) monitor_.stop();
        else if (listen_) RemoveClipboardFormatListener(window_);
        writer_.stop();
        if (favoritesOnly_) rememberFavorites();
        if (lastFavorites_) store_.saveFavoriteView(*lastFavorites_);
        KillTimer(window_, notesTimer);
        notesWatch_.close();
        noteReader_.stop();
        imageLoader_.stop();
        longSearch_.stop();
        textPreview_.stop();
        thumbnails_.stop();
        KillTimer(window_, updateCheckTimer);
        KillTimer(window_, updateApplyTimer);
        if (tray_.hWnd) notifyTray(false);
        for (size_t i = 0; i < openKeys_.size(); ++i)
            if (registeredKeys_[i]) UnregisterHotKey(window_, openKeys_[i].id());
        UnregisterHotKey(window_, queueHotkey);
        if (backRegistered_) UnregisterHotKey(window_, backKey.id());
        resultTip_.hide();
        for (int slot = 1; slot <= 9; ++slot) {
            UnregisterHotKey(window_, pasteSlotHotkey + slot);
            UnregisterHotKey(window_, saveSlotHotkey + slot);
        }
        if (image_) DeleteObject(image_);
        for (auto font : {font_, strong_, small_, heading_, wordmark_, glyph_, glyphSmall_, bodyFont_,
                          section_, rowFont_, tileFont_})
            if (font) DeleteObject(font);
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
    return portableData(std::filesystem::path(file).parent_path());
}

}  // namespace
}  // namespace clipnest

int WINAPI wWinMain(_In_ HINSTANCE instance, _In_opt_ HINSTANCE, _In_ PWSTR, _In_ int) {
    using namespace clipnest;
    if (const auto result = handleUpdateCommand()) return *result;
    struct MutexHandle {
        HANDLE handle = CreateMutexW(nullptr, TRUE, instanceMutex);
        ~MutexHandle() { if (handle) CloseHandle(handle); }
    } guard;
    if (!guard.handle) return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        if (auto existing = FindWindowW(windowClass, nullptr)) {
            DWORD owner = 0;
            GetWindowThreadProcessId(existing, &owner);
            if (owner) AllowSetForegroundWindow(owner);
            PostMessageW(existing, revealMessage, 0, 0);
        }
        return 0;
    }

    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    InitCommonControlsEx(&controls);
    const auto data = dataPath();
    if (data.empty()) return 1;
    auto instanceApp = std::make_unique<App>(data);
    auto& app = *instanceApp;
    if (!app.open()) {
        if (awaitingUpdateStartup()) return 1;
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
    app.startMonitoring();
    app.show();
    MSG message{};
    bool initialized = false;
    int result;
    while ((result = app.nextMessage(message)) > 0) {
        if (!initialized) {
            initialized = true;
            confirmUpdateStartup();
        }
        if (app.handleInput(message)) continue;
        if (IsDialogMessageW(window, &message)) continue;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    const auto request = app.encryptionRequest();
    instanceApp.reset(); // Close the database and all readers before asking Windows to change EFS.
    if (request && result != -1 && !request->apply(data/L"clipnest.sqlite3")) {
        MessageBoxW(nullptr, L"无法确认主数据库加密更改成功。请检查文件属性、权限和 EFS 证书。",
                    L"CopiPop",MB_OK|MB_ICONWARNING);
    }
    if (SUCCEEDED(ole)) OleUninitialize();
    return result == -1 ? 1 : static_cast<int>(message.wParam);
}

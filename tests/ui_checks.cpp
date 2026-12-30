#include "test_support.h"
#include "../src/clipboard.h"
#include <commctrl.h>
#include <commdlg.h>
#include <richedit.h>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
#include <ctime>
#include <vector>

// Use native Win32 controls. Substitute only OS input, menus and confirmation
// decisions. Hotkey settings tests register keys only on the private desktop.
namespace qa {
static UINT choice = 0;
static int confirmation = IDNO;
static int dialogs = 0;
static unsigned popupItems = 0;
static bool ctrl = false, shift = false;
static HWND cursorTarget = nullptr;
static POINT cursorPoint{};
static BOOL cursorPos(POINT* point) {
    if (!cursorTarget) return GetCursorPos(point);
    *point = cursorPoint;
    return TRUE;
}
static HWND hitWindow(POINT point) {
    return cursorTarget ? cursorTarget : WindowFromPoint(point);
}
static SHORT keyState(int key) {
    return (ctrl && key == VK_CONTROL) || (shift && key == VK_SHIFT) ? static_cast<SHORT>(0x8000) : 0;
}
static int confirm(HWND, const wchar_t*, const wchar_t*, UINT) { ++dialogs; return confirmation; }
static BOOL menu(HMENU handle, UINT, int, int, int, HWND, const RECT*) {
    popupItems = GetMenuItemCount(handle);
    return choice && GetMenuState(handle, choice, MF_BYCOMMAND) != static_cast<UINT>(-1) ?
           static_cast<BOOL>(choice) : 0;
}
static bool allowFocus = false, allowKeys = false;
static unsigned sends = 0;
static HWND restoreField = nullptr;
static bool testFocus(HWND window) {
    if (allowFocus) {
        SetActiveWindow(window);
        if (restoreField) SetFocus(restoreField); // Model an editor restoring its last edit control.
    }
    return GetActiveWindow() == window;
}
static bool testKeys(HWND window, DWORD written) {
    ++sends;
    return allowKeys && GetActiveWindow() == window && written && sequence == written;
}
}

#define GetClipboardSequenceNumber() qa::sequence
// Tests deliver synthetic notifications directly to the real worker window.
// Do not register either test HWND with the desktop's clipboard service.
#define AddClipboardFormatListener(window) ((window) != nullptr)
#define RemoveClipboardFormatListener(window) ((void)(window))
// The isolated test desktop never owns the physical foreground. Use the
// active top-level window of its own UI thread for foreground decisions.
#define GetForegroundWindow GetActiveWindow
#define GetAsyncKeyState qa::keyState
#define GetKeyState qa::keyState
#define MessageBoxW qa::confirm
#define TrackPopupMenu qa::menu
#define activatePasteTarget qa::testFocus
#define sendPaste qa::testKeys
#define GetCursorPos qa::cursorPos
#define WindowFromPoint qa::hitWindow
#include "../src/main.cpp"
#undef WindowFromPoint
#undef GetCursorPos
#undef AddClipboardFormatListener
#undef RemoveClipboardFormatListener
#undef sendPaste
#undef activatePasteTarget
#undef TrackPopupMenu
#undef MessageBoxW
#undef GetKeyState
#undef GetAsyncKeyState
#undef GetClipboardSequenceNumber
#undef GetForegroundWindow

#include "dusk_checks.h"

namespace qa {
static void pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static std::wstring nameOf(HWND child) {
    Microsoft::WRL::ComPtr<IAccessible> object;
    CHECK(SUCCEEDED(AccessibleObjectFromWindow(child, static_cast<DWORD>(OBJID_CLIENT), IID_PPV_ARGS(&object))));
    VARIANT id{};
    id.vt = VT_I4;
    id.lVal = CHILDID_SELF;
    BSTR name = nullptr;
    CHECK(SUCCEEDED(object->get_accName(id, &name)));
    std::wstring result = name ? name : L"";
    SysFreeString(name);
    return result;
}

// Exercise the actual nested dialog message loop. Never throw through a WndProc.
struct ModalTest {
    HWND owner;
    const std::function<void(HWND)>& visit;
    std::exception_ptr failure{};
    UINT_PTR timer = 0;
    bool visited = false;
    int ticks = 0;
};
static ModalTest* modal = nullptr;

static void CALLBACK visitDialog(HWND, UINT, UINT_PTR timer, DWORD) {
    if (!modal || modal->timer != timer) return;
    auto& state = *modal;
    auto target = GetActiveWindow();
    if (!target || target == state.owner || GetWindow(target, GW_OWNER) != state.owner)
        target = GetWindow(state.owner, GW_ENABLEDPOPUP);
    if (!target || target == state.owner || !IsWindowVisible(target)) {
        if (++state.ticks < 200) return;
        state.failure = std::make_exception_ptr(std::runtime_error("dialog timeout"));
        PostQuitMessage(2);
        return;
    }
    try {
        CHECK(!state.visited);
        state.visited = true;
        state.visit(target);
    } catch (...) {
        state.failure = std::current_exception();
        if (!EndDialog(target, IDCANCEL) && IsWindow(target)) DestroyWindow(target);
    }
}

static void exerciseDialog(HWND owner, const std::function<void()>& open,
                           const std::function<void(HWND)>& visit) {
    ModalTest state{owner, visit};
    state.timer = SetTimer(nullptr, 0, 20, visitDialog);
    CHECK(state.timer != 0);
    auto previous = std::exchange(modal, &state);
    open();
    modal = previous;
    KillTimer(nullptr, state.timer);
    if (state.failure) std::rethrow_exception(state.failure);
    CHECK(state.visited);
    CHECK(!IsWindow(owner) || IsWindowEnabled(owner));
}

static void input(HWND field, const wchar_t* text) {
    SendMessageW(field, EM_SETSEL, 0, -1);
    SendMessageW(field, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(text));
}

static RECT relativeBox(HWND parent, HWND child) {
    RECT rect{};
    GetWindowRect(child, &rect);
    MapWindowPoints(nullptr, parent, reinterpret_cast<POINT*>(&rect), 2);
    return rect;
}

static void checkBounds(HWND parent) {
    const auto rail = FindWindowExW(parent, nullptr, clipnest::railClass, nullptr);
    if (rail && IsWindowVisible(rail)) checkBounds(rail);
    RECT area{};
    GetClientRect(parent, &area);
    for (auto child = GetWindow(parent, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!IsWindowVisible(child)) continue;
        auto r = relativeBox(parent, child);
        if (r.left < 0 || r.top < 0 || r.right > area.right || r.bottom > area.bottom || IsRectEmpty(&r)) {
            std::fprintf(stderr, "control %d: (%ld,%ld,%ld,%ld) outside %ld x %ld\n", GetDlgCtrlID(child),
                         r.left, r.top, r.right, r.bottom, area.right, area.bottom);
            CHECK(false);
        }
        for (auto other = GetWindow(child, GW_HWNDNEXT); other; other = GetWindow(other, GW_HWNDNEXT)) {
            if (!IsWindowVisible(other)) continue;
            const auto bounds = relativeBox(parent, other);
            RECT overlap{};
            if (IntersectRect(&overlap, &r, &bounds)) {
                // Only the floating rail may cover the list, search or active filter.
                const auto id = GetDlgCtrlID(other);
                if (child == rail && (id == clipnest::listId || id == clipnest::searchId ||
                                      id == clipnest::filterSummaryId)) {
                    const POINT covered{overlap.left + (overlap.right - overlap.left) / 2,
                                        overlap.top + (overlap.bottom - overlap.top) / 2};
                    CHECK(ChildWindowFromPointEx(parent, covered, CWP_SKIPINVISIBLE) == rail);
                    continue;
                }
                std::fprintf(stderr, "overlap: control %d and %d, region (%ld,%ld,%ld,%ld)\n",
                             GetDlgCtrlID(child), GetDlgCtrlID(other),
                             overlap.left, overlap.top, overlap.right, overlap.bottom);
                CHECK(false);
            }
        }
        const POINT center{(r.left + r.right) / 2, (r.top + r.bottom) / 2};
        const auto hit = ChildWindowFromPointEx(parent, center, CWP_SKIPINVISIBLE);
        CHECK(hit == child || (rail && hit == rail && relativeBox(parent, rail).right > center.x));
    }
}

// Print only our test window, including its native edit and tree controls.
static void snapshot(HWND window, const fs::path& folder, const wchar_t* name) {
    if (folder.empty() || !name) return;
    RECT area{};
    GetClientRect(window, &area);
    HDC dc = CreateCompatibleDC(nullptr);
    BITMAPINFO info{};
    auto& header = info.bmiHeader;
    header.biSize = sizeof header;
    header.biWidth = area.right;
    header.biHeight = -area.bottom;
    header.biPlanes = 1;
    header.biBitCount = 32;
    header.biSizeImage = area.right * area.bottom * 4;
    void* bits = nullptr;
    auto bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    CHECK(bitmap && bits);
    const auto old = SelectObject(dc, bitmap);
    SendMessageW(window, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_ERASEBKGND);
    for (auto child = GetWindow(window, GW_CHILD); child; child = GetWindow(child, GW_HWNDNEXT)) {
        if (!IsWindowVisible(child)) continue;
        auto box = relativeBox(window, child);
        const int saved = SaveDC(dc);
        IntersectClipRect(dc, box.left, box.top, box.right, box.bottom);
        SetViewportOrgEx(dc, box.left, box.top, nullptr);
        SendMessageW(child, WM_PRINT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT | PRF_ERASEBKGND | PRF_NONCLIENT);
        RestoreDC(dc, saved);
    }
    GdiFlush();
    BITMAPFILEHEADER file{};
    file.bfType = 0x4D42;
    file.bfOffBits = sizeof(file) + sizeof(header);
    file.bfSize = file.bfOffBits + header.biSizeImage;
    std::ofstream out(folder / (std::wstring(name) + L".bmp"), std::ios::binary);
    out.write(reinterpret_cast<const char*>(&file), sizeof file);
    out.write(reinterpret_cast<const char*>(&header), sizeof header);
    out.write(static_cast<const char*>(bits), header.biSizeImage);
    out.close();
    SelectObject(dc, old);
    DeleteObject(bitmap);
    DeleteDC(dc);
    CHECK(out.good());
}

static clipnest::Payload picture(const fs::path& snapshots) {
    using namespace clipnest;
    if (!snapshots.empty() && fs::exists(snapshots / L"fixture.png")) {
        const auto file = readFile(snapshots / L"fixture.png");
        return {{Format::Png, {file.begin(), file.end()}}};
    }
    BITMAPINFOHEADER h{};
    h.biSize = sizeof(h);
    h.biWidth = 640;
    h.biHeight = 360;
    h.biPlanes = 1;
    h.biBitCount = 32;
    std::vector<uint8_t> dib(sizeof h + h.biWidth * h.biHeight * 4, 210);
    std::memcpy(dib.data(), &h, sizeof h);
    return {{Format::Dib, std::move(dib)}};
}
}

namespace clipnest {
namespace {
struct AppTests {
    static constexpr int paletteHotkey = defaultOpenKeys[0].id(), favoritesHotkey = defaultOpenKeys[1].id();
    App& app;
    const std::filesystem::path& shots;
    HWND window;
    void command(int id) { SendMessageW(window, WM_COMMAND, id, 0); }

    void waitForContent() {
        const auto until = GetTickCount64() + 5000;
        while ((app.imagePending_ || app.longSearch_.pending() || app.textPreview_.pending()) && GetTickCount64() < until) {
            qa::pump();
            Sleep(2);
        }
        CHECK(!app.imagePending_ && !app.longSearch_.pending() && !app.textPreview_.pending());
    }

    void appIconChecks() {
        const auto checkSize = [](HICON icon, int side) {
            ICONINFO info{};
            CHECK(icon && GetIconInfo(icon, &info));
            BITMAP frame{};
            const auto read = GetObjectW(info.hbmColor, sizeof(frame), &frame);
            DeleteObject(info.hbmMask);
            DeleteObject(info.hbmColor);
            CHECK(read && frame.bmWidth == side && frame.bmHeight == side);
            qa::TestSurface surface(side, side);
            CHECK(DrawIconEx(surface.dc, 0, 0, icon, side, side, 0, nullptr, DI_NORMAL));
            const int paper = surface.matching({0, 0, side, side}, brand::panel);
            CHECK(paper > side && paper < side * side - side);
        };

        const auto original = app.dpi_;
        RECT bounds{};
        CHECK(GetWindowRect(window, &bounds));
        for (int dpi : {96, 120, 144, 168, 192, original}) {
            SendMessageW(window, WM_DPICHANGED, MAKELONG(dpi, dpi), reinterpret_cast<LPARAM>(&bounds));
            CHECK(app.dpi_ == dpi);
            const auto windowIcon = [&](WPARAM type) {
                return reinterpret_cast<HICON>(SendMessageW(window, WM_GETICON, type, 0));
            };
            checkSize(windowIcon(ICON_SMALL), GetSystemMetricsForDpi(SM_CXSMICON, dpi));
            checkSize(windowIcon(ICON_BIG), GetSystemMetricsForDpi(SM_CXICON, dpi));
            checkSize(app.railIcon_.get(), MulDiv(30, dpi, 96));
        }
    }

    void captureStreamChecks() {
        qa::seedClipboard(L"locked");
        qa::clipboardBusy = true;
        app.capture();
        for (int attempt = 0; attempt < 24; ++attempt) app.capture(false);
        CHECK(app.feedbackProblem_ && app.feedbackText_.find(L"被占用") != std::wstring::npos);
        CHECK(app.store_.items().empty());
        qa::seedClipboard(L"after lock");
        app.capture();
        qa::clipboardBusy = false;
        app.capture(false);
        app.capture(false); // A late timer must not create another record.
        app.collectHistory(true);
        CHECK(app.store_.items().size() == 1 && app.find(1)->text == L"after lock");

        CHECK(app.monitor_.start(window, historyReadyMessage, captureFailureMessage, app.writer_, app.store_.folder(), &app.privacy_));
        const auto source = app.monitor_.window();
        CHECK(source && GetWindowThreadProcessId(source, nullptr) != GetCurrentThreadId());
        app.busy_ = true;
        // Do not pump UI notifications until all snapshots have been accepted.
        for (int i = 0; i < 80; ++i) {
            qa::seedClipboard(L"rapid " + std::to_wstring(i));
            DWORD_PTR result = 0;
            CHECK(SendMessageTimeoutW(source, WM_CLIPBOARDUPDATE, 0, 0, SMTO_BLOCK, 5000, &result));
            if (!(i % 8)) CHECK(SendMessageTimeoutW(source, WM_CLIPBOARDUPDATE, 0, 0, SMTO_BLOCK, 5000, &result));
        }
        app.policy_.recording = false;
        app.privacy_.configure(app.policy_);
        qa::seedClipboard(L"paused");
        SendMessageW(source,WM_CLIPBOARDUPDATE,0,0);
        app.bindCurrent(1);
        CHECK(!app.store_.shortcut(1));
        app.policy_.recording = true;
        app.privacy_.configure(app.policy_);
        qa::seedClipboard(L"验证码 1234");
        SendMessageW(source,WM_CLIPBOARDUPDATE,0,0);
        app.monitor_.stop();
        app.busy_ = false;
        app.collectHistory(true);
        CHECK(app.store_.items().size() == 81);
        for (int i = 0; i < 80; ++i) {
            const auto* clip = app.find(2 + i);
            CHECK(clip && clip->text == L"rapid " + std::to_wstring(i));
        }
        CHECK(qa::copiedText() == L"验证码 1234");
        qa::pump();
        app.show(Page::History);
        app.rebuildList(app.newestClip());
        const auto id = app.current();
        CHECK(PrivacySession::temporary(id) && app.visible_.size() == 82);
        CHECK(app.lastPreview_.find(L"1234")==std::wstring::npos);
        CHECK(app.visible_.front().title.find(L"1234")==std::wstring::npos);
        app.bindCurrent(2);
        CHECK(!app.store_.shortcut(2));
        command(pinId);
        CHECK(!app.find(id)->pinned);
        qa::seedClipboard(L"unchanged");
        app.copyClip(id,false);
        CHECK(qa::copiedText()==L"验证码 1234");
        CHECK(app.privacy_.expire(GetTickCount64()+301000));
        app.refreshPrivacy();
        CHECK(app.visible_.size()==81 && !app.find(id) && app.store_.items().size()==81);
        app.copyClip(id,false);
        CHECK(app.feedbackProblem_);
        app.policy_.minutes = 0;
        app.privacy_.configure(app.policy_);
        qa::seedClipboard(L"654321");
        app.capture();
        app.collectHistory(true);
        CHECK(app.privacy_.labels().empty() && app.store_.items().size()==81);
        qa::exerciseDialog(window, [&] { command(privacyId); }, [&](HWND form) {
            qa::checkBounds(form);
            CHECK(IsDlgButtonChecked(form,352) && IsDlgButtonChecked(form,358) && IsDlgButtonChecked(form,360));
            SetDlgItemTextW(form,355,L"wrong/path.exe");
            SendDlgItemMessageW(form,IDOK,BM_CLICK,0,0);
            CHECK(IsWindow(form) && controlText(GetDlgItem(form,366)).find(L"进程名")!=std::wstring::npos);
            SetDlgItemTextW(form,355,L"Example.exe\r\nTest.exe");
            SendDlgItemMessageW(form,353,CB_SETCURSEL,1,0);
            SendDlgItemMessageW(form,359,CB_SETCURSEL,2,0);
            SendDlgItemMessageW(form,364,CB_SETCURSEL,3,0);
            SendDlgItemMessageW(form,IDOK,BM_CLICK,0,0);
        });
        const auto saved = app.store_.privacy();
        CHECK(!saved.active() && saved.minutes==5 && saved.days==30 && saved.blocks(L"EXAMPLE.exe"));
        CHECK(saved.blocks(L"test.exe") && saved.active(std::time(nullptr)+901));
        CHECK(!app.encryptionRequest());
        qa::choice = pauseId;
        SendMessageW(window,trayMessage,1,WM_RBUTTONUP);
        qa::choice = 0;
        CHECK(app.store_.privacy().active() && app.privacy_.policy().active());
        command(pauseId);
        CHECK(!app.store_.privacy().active());
        auto resumed = PrivacyPolicy{};
        resumed.pausedUntil = std::time(nullptr)-1;
        CHECK(app.applyPolicy(resumed));
        app.privacyTick();
        CHECK(!app.policy_.pausedUntil && app.policy_.active());
        qa::seedClipboard(L"654320");
        app.capture();
        CHECK(app.privacy_.labels().size()==1);
        command(clearTemporaryId);
        CHECK(app.privacy_.labels().empty() && app.store_.items().size()==81 && app.visible_.size()==81);
        // Existing notes are masked for display, never rewritten by the detector.
        for (size_t prefix : {0u, 520u, 18500u}) {
            Clip existing;
            existing.kind = Kind::Text;
            existing.title = L"old note";
            const auto body = std::wstring(prefix,L'x') + L"验证码 4321";
            existing.text = body.substr(0,16384);
            uint64_t stored = 0;
            CHECK(app.store_.add(existing,makeTextPayload(body),&stored));
            app.rebuildList(stored);
            waitForContent();
            CHECK(app.previewTitle_ == existing.title && app.lastPreview_.find(L"4321")==std::wstring::npos);
            CHECK(app.display(stored)->title == existing.title);
            CHECK(controlText(app.body_).find(L"4321")==std::wstring::npos);
            Payload original;
            CHECK(app.store_.load(stored,original) && plainText(original)==body);
        }
        auto revealed = app.policy_;
        revealed.hide = false;
        CHECK(app.applyPolicy(revealed));
        app.refreshPrivacy();
        waitForContent();
        CHECK(app.lastPreview_.find(L"4321")!=std::wstring::npos);
        CHECK(app.applyPolicy(PrivacyPolicy{}));
        app.refreshPrivacy();
        waitForContent();
        CHECK(app.lastPreview_.find(L"4321")==std::wstring::npos);
        // An automatically generated title can be as sensitive as the body.
        Clip unsafe;
        unsafe.kind = Kind::Text;
        unsafe.title = unsafe.text = L"654321";
        uint64_t unsafeId = 0;
        CHECK(app.store_.add(unsafe, makeTextPayload(unsafe.text), &unsafeId));
        app.rebuildList(unsafeId);
        CHECK(app.previewTitle_ == L"敏感内容" && app.display(unsafeId)->title == app.previewTitle_);

        // A favorite's name remains visible and searchable, even for a late mask.
        command(favoritesId);
        app.openSearch();
        for (size_t prefix : {0u, 520u}) {
            Clip note;
            note.kind = Kind::Markdown;
            note.pinned = true;
            note.title = prefix ? L"开发环境 Beta" : L"开发环境 Alpha";
            note.text = L"PrivatePrefix " + std::wstring(prefix, L'x') + L"验证码 4321";
            uint64_t noteId = 0;
            CHECK(app.store_.add(note, makeTextPayload(note.text), &noteId));
            SetWindowTextW(app.search_, prefix ? L"beta" : L"alpha");
            waitForContent();
            CHECK(app.favoritesOnly_ && app.current() == noteId && app.visible_.size() == 1);
            CHECK(app.visible_.front().title == note.title && app.previewTitle_ == note.title);
            CHECK(app.visible_.front().subtitle.find(L"已隐藏") != std::wstring::npos);
            CHECK(app.lastPreview_.find(L"已隐藏") != std::wstring::npos);
            SetWindowTextW(app.search_, L"privateprefix");
            waitForContent();
            CHECK(app.visible_.empty());
        }
        SetWindowTextW(app.search_, L"4321");
        waitForContent();
        CHECK(app.visible_.empty());
        command(closeSearchId);
        CHECK(!DatabaseEncryption::inspect(app.store_.folder()/L"not-a-database"));
        CHECK(!DatabaseEncryption::inspect(app.store_.folder()));
    }

    void liveFolderChecks() {
        ShowWindow(window, SW_SHOW);
        app.watchNotes();
        const auto ready = [&] {
            const auto until = GetTickCount64() + 5000;
            do {
                app.syncNotes(false);
                qa::pump();
                if (!app.needsScan_ && !app.scanPending_ && app.noteIndex_ && !app.notesWatch_.signalled()) break;
                Sleep(5);
            } while (GetTickCount64() < until);
            return app.noteIndex_ && !app.scanPending_;
        };
        CHECK(ready());
        const auto file = app.store_.favoritesFolder() / L"watch.md";
        qa::writeFile(file, "first");
        CHECK(ready() && app.visible_.size() == 1);
        const auto id = app.current();
        CHECK(id && app.find(id)->text == L"first");
        qa::seedClipboard(L"original clipboard");
        qa::writeFile(file, "next version");
        app.copyClip(id, false);
        CHECK(qa::copiedText() == L"original clipboard" && app.feedbackProblem_);
        CHECK(app.find(id)->text == L"next version" && app.feedbackText_.find(L"核对预览") != std::wstring::npos);
        app.copyClip(id, false);
        CHECK(qa::copiedText() == L"next version");
        qa::writeFile(file, "");
        CHECK(app.syncNotes(true));
        app.copyClip(id, false);
        CHECK(qa::copiedText() == L"next version" && app.feedbackText_.find(L"为空") != std::wstring::npos);
        qa::writeFile(file, "during scan");
        app.syncNotes(false);
        if (app.scanPending_) {
            // The scanner briefly holds the file read-only. Write after it
            // closes the handle, but before the UI applies its stale result.
            MSG pending{};
            const auto until = GetTickCount64() + 5000;
            while (!PeekMessageW(&pending, window, notesReadyMessage, notesReadyMessage, PM_NOREMOVE)
                   && GetTickCount64() < until) Sleep(1);
            CHECK(pending.message == notesReadyMessage);
        }
        qa::writeFile(file, "last version");
        CHECK(ready() && app.find(id)->text == L"last version");
        std::filesystem::rename(file, app.store_.favoritesFolder() / L"rename.md");
        CHECK(ready() && app.current() == id && app.visible_.size() == 1 && app.find(id)->title == L"rename");
    }

    void pagedNoteChecks() {
        constexpr auto limit = TextPages::pageSize;
        const auto file = app.store_.favoriteFile(app.current());
        CHECK(!file.empty());
        std::string source = "# Markdown\r\n\n{\\words}\rNeedle in link [x](https://example.org/nEEdle)\n";
        source.resize(limit - 3, 'A');
        source += "NEEDLE";
        source.resize(2 * limit + 700, 'b');
        source += "\n\nanother\rtailToken\n";
        qa::writeFile(file, source);
        CHECK(app.syncNotes(true));
        command(favoritesId);
        app.openSearch();
        SetWindowTextW(app.search_, L"TailToken");
        waitForContent();
        CHECK(app.favoritesOnly_ && app.current() && app.visible_.size() == 1);
        const auto id = app.current();
        const auto& pages = app.textPreview_.pages();
        CHECK(!app.textPreview_.failed() && pages.count() == 3 && pages.page() == 2 && pages.total() == 1);
        const auto selectedMatch = [&] {
            CHECK(app.rendered_ && IsWindowVisible(app.markdown_));
            DWORD start{}, end{};
            SendMessageW(app.markdown_, EM_GETSEL, reinterpret_cast<WPARAM>(&start), reinterpret_cast<LPARAM>(&end));
            CHECK(end >= start && end - start < 63);
            wchar_t text[64]{};
            SendMessageW(app.markdown_, EM_GETSELTEXT, 0, reinterpret_cast<LPARAM>(text));
            return std::wstring(text);
        };
        CHECK(selectedMatch() == L"tailToken");
        command(textPreviousId); // With just one hit, arrows still turn pages.
        CHECK(pages.page() == 1 && pages.ordinal() == 0 && app.rendered_);
        CHECK(key(VK_F3) && pages.page() == 2 && selectedMatch() == L"tailToken");
        app.copyClip(id, false);
        CHECK(qa::copiedText() == std::wstring(source.begin(), source.end()));
        SetWindowTextW(app.search_, L"rename needle");
        waitForContent();
        CHECK(app.current() == id && pages.total() == 3 && pages.ordinal() == 1 && pages.page() == 0);
        CHECK(selectedMatch() == L"Needle" && IsWindowVisible(app.textNext_));
        const auto field = qa::relativeBox(window, app.markdown_);
        const auto arrows = qa::relativeBox(window, app.textNext_);
        CHECK(arrows.bottom <= field.top && arrows.right <= field.right);
        // Sample a memory DC, without capturing or displaying a desktop image.
        const auto dc = CreateCompatibleDC(nullptr);
        const auto bitmap = CreateBitmap(220, 60, 1, 32, nullptr);
        CHECK(dc && bitmap);
        const auto original = SelectObject(dc, bitmap);
        const RECT labelArea{0,0,220,60};
        FillRect(dc, &labelArea, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        app.drawSearchLabel(dc, app.font_, brand::ink, L"reName", labelArea);
        int marked = 0;
        for (int y = 0; y < 60; y += 2) for (int x = 0; x < 100; x += 2)
            if (GetPixel(dc, x, y) == brand::searchHit) ++marked;
        SelectObject(dc, original);
        DeleteObject(bitmap);
        DeleteDC(dc);
        CHECK(marked > 5);
        CHARFORMAT2W color{sizeof(color)};
        SendMessageW(app.markdown_, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&color));
        CHECK(color.crBackColor == brand::searchHit);
        CHECK(key(VK_F3) && pages.ordinal() == 2 && selectedMatch() == L"nEEdle");
        SendMessageW(app.textNext_, BM_CLICK, 0, 0);
        CHECK(pages.ordinal() == 3 && pages.page() == 1 && selectedMatch() == L"NEEDLE");
        CHECK(key(VK_F3) && pages.ordinal() == 1 && pages.page() == 0);
        qa::shift = true;
        CHECK(key(VK_F3) && pages.ordinal() == 3 && selectedMatch() == L"NEEDLE");
        qa::shift = false;
        command(textPreviousId);
        CHECK(pages.ordinal() == 2 && selectedMatch() == L"nEEdle");
        command(expandId);
        CHECK(app.expanded_ && pages.ordinal() == 2 && selectedMatch() == L"nEEdle");
        command(expandId);
        qa::checkBounds(window);
        SetWindowTextW(app.search_, L"");
        waitForContent();
        CHECK(!app.highlightMode_ && app.rendered_ && pages.page() == 0 && pages.count() == 3);
        CHECK(app.navigationLabel_.find(L"复制全文") != std::wstring::npos);
        auto joined = app.lastPreview_;
        CHECK(key(VK_NEXT, true) && pages.page() == 1);
        joined += app.lastPreview_;
        command(textNextId);
        CHECK(pages.page() == 2);
        joined += app.lastPreview_;
        CHECK(joined == std::wstring(source.begin(), source.end()));
        CHECK(key(VK_PRIOR, true) && pages.page() == 1);
        SetWindowTextW(app.search_, L"tailToken");
        qa::writeFile(file, "new\n# changed\nminimal");
        CHECK(app.syncNotes(true));
        waitForContent();
        CHECK(app.visible_.empty() && pages.total() == 0);
        SetWindowTextW(app.search_, L"minimal");
        waitForContent();
        CHECK(app.current() == id && selectedMatch() == L"minimal");
        command(closeSearchId);
        CHECK(!app.highlightMode_ && app.rendered_ && app.navigationLabel_.empty());
        CHECK(!IsWindowVisible(app.textNext_) && qa::nameOf(app.markdown_) == L"Markdown 预览");

        TextPages index;
        const auto never = [] { return false; };
        const auto unicode = std::wstring(limit - 1, L'文') + L"📎1234\r\n";
        index.build(unicode, {}, never);
        CHECK(index.count() == 2 && index.slice(unicode).size() == limit - 1);
        const auto crlf = std::wstring(limit - 1, L'y') + L"\r\nB";
        index.build(crlf, {}, never);
        CHECK(index.slice(crlf).size() == limit - 1 && index.step(crlf, {}, 1, true));
        CHECK(index.slice(crlf) == L"\r\nB");
        const auto dense = std::wstring(limit * 4 + 13, L'汉');
        const std::vector<std::wstring> terms{L"汉", L"汉"};
        index.build(dense, terms, never);
        CHECK(index.total() == dense.size() && index.hits().size() == limit);
        CHECK(index.step(dense, terms, -1, false) && index.ordinal() == dense.size() && index.hits().size() == 13);
    }

    void longSearchChecks() {
        command(historyId);
        Clip clip;
        clip.title = L"long note";
        clip.kind = Kind::Text;
        const auto body = std::wstring(500, L'文') + L"AfterPrefix" + std::wstring(17000, L'长') + L"TailToken";
        clip.text = body.substr(0, 16384);
        uint64_t id = 0;
        CHECK(app.store_.add(clip, makeTextPayload(body), &id));
        app.rebuildList(id);
        waitForContent();
        CHECK(app.find(id)->abbreviated && app.lastPreview_ == body && app.rendered_);
        SetWindowTextW(app.search_, L"xyz-not-found");
        SetWindowTextW(app.search_, L"NOTE AFTERPREFIX");
        waitForContent();
        CHECK(app.visible_.size() == 1 && app.current() == id);
        SetWindowTextW(app.search_, L"TailToken");
        waitForContent();
        CHECK(app.visible_.size() == 1 && app.current() == id);
        CHECK(app.textPreview_.pages().total() == 1 && app.highlightMode_);
        CHECK(app.textPreview_.pages().active().start == body.find(L"TailToken"));
        CHECK(SendMessageW(app.rendered_ ? app.markdown_ : app.body_, EM_GETFIRSTVISIBLELINE, 0, 0) > 0);
        SetWindowTextW(app.search_, L"missing");
        SetWindowTextW(app.search_, L"");
        waitForContent();
        CHECK(app.current() && app.visible_.size() == app.store_.items().size());
        CHECK(app.store_.erase(id));
        app.rebuildList(1);
        app.rebuildList(4);
        waitForContent();
        CHECK(app.current() == 4 && !app.image_ && !app.imageId_);
    }

    void groupScrollChecks() {
        command(favoritesId);
        railPointer(app.favorites_);
        auto& scroll = app.groupScroll_;
        const HWND tree = app.tree_.window;
        CHECK(IsWindowVisible(tree));
        const auto shortBar = scroll.thumb();
        CHECK(IsRectEmpty(&shortBar));
        for (int i = 0; i < 36; ++i) {
            const auto sub = L"子分类" + std::to_wstring(100 + i);
            CHECK(std::filesystem::create_directories(app.store_.favoritesFolder() / L"测试" / sub));
        }
        CHECK(app.syncNotes(true));
        app.folder_.clear();
        app.rebuildList();
        app.refreshTree();
        CHECK(TreeView_GetCount(tree) >= 39);
        const auto all = TreeView_GetRoot(tree);
        const auto parent = TreeView_GetNextSibling(tree, TreeView_GetNextSibling(tree, all));
        CHECK(parent && TreeView_GetChild(tree, parent));
        const auto selectedGroup = TreeView_GetSelection(tree);
        const auto selectedClip = app.current();
        const auto at = [&](UINT event, LONG x, LONG y) {
            SendMessageW(app.railHost_, event, event == WM_MOUSEMOVE ? 0 : MK_LBUTTON, MAKELPARAM(x, y));
        };
        for (int dpi : {96, 120, 144, 192}) {
            view(nullptr, 910, 565, dpi);
            railPointer(app.favorites_);
            SendMessageW(tree, WM_VSCROLL, SB_TOP, 0);
            qa::pump();
            const auto lane = scroll.lane();
            const auto bar = scroll.thumb();
            const int mid = (bar.left + bar.right) / 2;
            CHECK(bar.right - bar.left == app.u(7) && bar.top == lane.top + app.u(4));
            CHECK(lane.right - lane.left >= app.u(16));
            // The native scrollbar still tracks all input, but lies outside
            // the clipped child and leaves room for the parent's custom bar.
            RECT client{}, clip{};
            GetClientRect(tree, &client);
            auto region = CreateRectRgn(0, 0, 0, 0);
            CHECK(region && GetWindowRgn(tree, region) == SIMPLEREGION);
            GetRgnBox(region, &clip);
            DeleteObject(region);
            CHECK(clip.right <= client.right && clip.right == scroll.contentWidth());
            CHECK(qa::relativeBox(app.railHost_, tree).left + clip.right == lane.left);
            qa::TestSurface frame(app.rail_.right, app.rail_.bottom);
            app.drawRail(frame.dc);
            CHECK(GetPixel(frame.dc, mid, bar.top + app.u(8)) == brand::outline);
            CHECK(GetPixel(frame.dc, mid, bar.bottom + app.u(8)) == brand::bayRail);

            const auto leaf = TreeView_GetChild(tree, parent);
            RECT label{};
            CHECK(TreeView_GetItemRect(tree, leaf, &label, TRUE));
            NMTVCUSTOMDRAW paint{};
            paint.nmcd.hdr.hwndFrom = tree;
            paint.nmcd.hdr.code = NM_CUSTOMDRAW;
            paint.nmcd.dwDrawStage = CDDS_ITEMPREPAINT;
            paint.nmcd.hdc = frame.dc;
            paint.nmcd.dwItemSpec = reinterpret_cast<DWORD_PTR>(leaf);
            CHECK(app.treeNotify(paint.nmcd.hdr) == CDRF_SKIPDEFAULT);
            const int guide = label.left - TreeView_GetIndent(tree) + app.u(4);
            CHECK(GetPixel(frame.dc, guide, (label.top + label.bottom) / 2) == brand::bayRail);

            const auto previous = TreeView_GetFirstVisible(tree);
            SendMessageW(tree, WM_VSCROLL, SB_LINEDOWN, 0);
            CHECK(TreeView_GetFirstVisible(tree) != previous && scroll.thumb().top > bar.top);
            SendMessageW(tree, WM_VSCROLL, SB_TOP, 0);
            const auto listTop = SendMessageW(app.list_, LB_GETTOPINDEX, 0, 0);
            MSG wheel{app.list_, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA)};
            wheel.pt = {mid, bar.top + app.u(8)};
            CHECK(ClientToScreen(app.railHost_, &wheel.pt));
            wheel.lParam = MAKELPARAM(wheel.pt.x, wheel.pt.y);
            qa::cursorTarget = app.railHost_;
            const bool handled = app.handleInput(wheel);
            qa::cursorTarget = nullptr;
            CHECK(handled && SendMessageW(app.list_, LB_GETTOPINDEX, 0, 0) == listTop);
            UINT lines = 0;
            if (SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0) && lines)
                CHECK(TreeView_GetFirstVisible(tree) != previous);
            SendMessageW(tree, WM_VSCROLL, SB_TOP, 0);
            at(WM_MOUSEMOVE, mid, bar.top + app.u(4));
            const auto hover = scroll.thumb();
            CHECK(hover.right - hover.left == app.u(8));
            at(WM_LBUTTONDOWN, lane.left + 1, bar.top + app.u(4));
            CHECK(scroll.dragging() && GetCapture() == app.railHost_);
            at(WM_MOUSEMOVE, lane.right + 80, lane.bottom + 10);
            CHECK(scroll.thumb().bottom == lane.bottom - app.u(4));
            at(WM_LBUTTONUP, lane.right + 80, lane.bottom + 10);
            CHECK(!scroll.dragging() && !GetCapture());
            CHECK(TreeView_GetSelection(tree) == selectedGroup && app.current() == selectedClip);
            CHECK(scroll.thumb().bottom == lane.bottom - app.u(4));
            app.cancelRailTimer();
            at(WM_LBUTTONDOWN, mid, lane.top + 1);
            CHECK(TreeView_GetFirstVisible(tree) == all);
            SendMessageW(app.railHost_, WM_CANCELMODE, 0, 0);
            CHECK(!GetCapture() && !scroll.dragging());
            SendMessageW(app.railHost_, WM_MOUSELEAVE, 0, 0);
            app.cancelRailTimer();
        }
        view(nullptr);
        railPointer(app.favorites_);
        SetFocus(tree);
        SendMessageW(tree, WM_KEYDOWN, VK_END, 0);
        CHECK(TreeView_GetSelection(tree) != all && scroll.thumb().top > scroll.lane().top + app.u(4));
        SendMessageW(tree, WM_KEYDOWN, VK_HOME, 0);
        CHECK(TreeView_GetSelection(tree) == all && TreeView_GetFirstVisible(tree) == all);
        CHECK(TreeView_Expand(tree, parent, TVE_COLLAPSE));
        qa::pump();
        const auto collapsed = scroll.thumb();
        CHECK(IsRectEmpty(&collapsed));
        CHECK(TreeView_Expand(tree, parent, TVE_EXPAND));
        const auto restored = scroll.thumb();
        CHECK(!IsRectEmpty(&restored));
    }

    void selectionPaintChecks() {
        ShowWindow(window, SW_SHOWNORMAL);
        const auto now = std::time(nullptr);
        for (int i = 0; i < 20; ++i) {
            Clip item;
            item.title = L"测试笔记 " + std::to_wstring(i);
            item.text = L"# " + item.title + L"\n\n| 操作 | 快捷键 |\n| --- | --- |\n";
            for (int n = 0; n < (i % 2 ? 26 : 1); ++n)
                item.text += L"| 操作 " + std::to_wstring(n) + L" | Ctrl + F |\n";
            item.kind = Kind::Markdown;
            item.copied = now - i * 60;
            item.pinned = true;
            item.group = L"测试\\快捷键";
            CHECK(app.store_.add(item, makeTextPayload(item.text)));
        }
        CHECK(app.syncNotes(true));
        app.rebuildCollections();
        command(favoritesId);
        app.folder_ = L"测试\\快捷键";
        app.rebuildList(1);
        app.focusList();
        view(nullptr, 1140, 696);
        waitForContent();
        CHECK(app.visible_.size() == 20 && app.rendered_);

        // A direct owner draw would expose temporary deselection and erased
        // rows. The parent should only queue the affected area for WM_PAINT.
        const int height = app.u(app.pocket_.rowDip());
        const int width = app.listBox_.right - app.listBox_.left;
        qa::TestSurface sample(width, height);
        DRAWITEMSTRUCT draw{};
        draw.hwndItem = app.list_;
        draw.hDC = sample.dc;
        draw.CtlType = ODT_LISTBOX;
        draw.CtlID = listId;
        draw.itemAction = ODA_SELECT;
        draw.itemState = ODS_SELECTED;
        draw.rcItem = {0, 0, width, height};
        CHECK(app.drawItem(draw));
        CHECK(GetPixel(sample.dc, width / 2, 9) == brand::panel);
        CHECK(GetUpdateRect(app.list_, nullptr, FALSE));
        UpdateWindow(app.list_);
        SendMessageW(app.list_, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(sample.dc), PRF_CLIENT);
        CHECK(GetPixel(sample.dc, width / 2, 9) == brand::selected);

        struct Events { int selection = 0, show = 0, stream = 0, erase = 0; } events;
        const SUBCLASSPROC count = [](HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) -> LRESULT {
            auto& e = *reinterpret_cast<Events*>(ref);
            if (m == LB_SETSEL) ++e.selection;
            if (m == WM_SHOWWINDOW) ++e.show;
            if (m == EM_STREAMIN) ++e.stream;
            if (m == WM_ERASEBKGND) ++e.erase;
            return DefSubclassProc(h, m, wp, lp);
        };
        for (auto child : {app.list_, app.markdown_})
            CHECK(SetWindowSubclass(child, count, 17, reinterpret_cast<DWORD_PTR>(&events)));
        const auto down = [&](int row) {
            POINT p{app.u(48), height * row + height / 2};
            SendMessageW(app.list_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(p.x, p.y));
            CHECK(app.groupDrag_ && GetCapture() == window);
            MapWindowPoints(app.list_, window, &p, 1);
            return MAKELPARAM(p.x, p.y);
        };
        const auto click = [&](int row) {
            const auto p = down(row);
            const int changed = events.selection;
            SendMessageW(window, WM_LBUTTONUP, 0, p);
            qa::pump();
            CHECK(!app.groupDrag_ && app.current() == app.visible_[row].id);
            CHECK(events.selection == changed);
            CHECK(IsWindowVisible(app.markdown_) && app.rendered_);
        };
        app.historyViewport_.rowOffset = app.u(11);
        for (int i = 0; i < 6; ++i) click(i % 2 ? 0 : 1);
        CHECK(app.historyViewport_.rowOffset == app.u(11));
        CHECK(!events.show && !events.erase && events.stream >= 6);
        CHECK(controlText(app.markdown_).find(L"操作 25") == std::wstring::npos);
        CHECK(controlText(app.markdown_).find(L"操作 0") != std::wstring::npos);
        events = {};
        click(0);
        CHECK(!events.selection && !events.stream && !events.show && !events.erase);
        for (auto child : {app.list_, app.markdown_}) CHECK(RemoveWindowSubclass(child, count, 17));

        // Pressing on a multi-selection must still permit a drag of all items.
        SendMessageW(app.list_, LB_SETSEL, TRUE, 1);
        app.preview();
        const auto p = down(1);
        CHECK(app.groupDrag_->clips.size() == 2 && app.multiple_);
        SendMessageW(window, WM_LBUTTONUP, 0, p);
        CHECK(!app.multiple_ && app.current() == app.visible_[1].id);
        app.navigate(1);
        CHECK(app.current() == app.visible_[2].id);
    }

    void seed() {
        const auto now = std::time(nullptr);
        auto add = [&](int index, Kind kind, const wchar_t* title, const wchar_t* source,
                       const wchar_t* text, const wchar_t* group = nullptr, const wchar_t* keyword = L"") {
            Clip clip;
            clip.title = title;
            clip.source = source;
            clip.text = text;
            clip.kind = kind;
            clip.copied = now - index * 245;
            clip.pinned = group != nullptr;
            if (group) clip.group = group;
            clip.keyword = keyword;
            auto data = kind == Kind::Image ? qa::picture(shots) : makeTextPayload(text);
            if (kind == Kind::RichText) data.push_back({Format::Rtf,{'{','\\','r','t','f','1','}',0}});
            CHECK(app.store_.add(clip, std::move(data)));
        };
        add(1, Kind::Image, L"镰仓 · 海边电车.png", L"msedge.exe", L"", L"旅行\\镰仓");
        add(2, Kind::Markdown, L"镰仓一日散步指南", L"Markdown",
            L"# 沿着江之电，去看海\n\n从镰仓站出发，先到长谷散步，再去七里滨看日落。\n\n"
            L"## 路线\n\n- 长谷寺 · 早晨的庭院\n- 极乐寺 · 沿海小站\n- 七里滨 · 海边咖啡馆\n\n"
            L"**随身物品**\n\n- [x] 交通卡\n- [ ] 相机和备用电池", L"旅行\\镰仓");
        add(3, Kind::Link, L"江之电 · 路线与时刻表", L"msedge.exe", L"https://example.org/enoden", L"旅行");
        add(4, Kind::Text, L"周五设计评审", L"notepad.exe", L"下午三点，小会议室。\n带上新版原型和配色方案。", L"工作", L"pm");
        add(5, Kind::Color, L"夏日海岸配色", L"Figma.exe", L"#2C6475");
        add(6, Kind::RichText, L"来访确认邮件", L"WINWORD.EXE", L"已收到。谢谢你的来信！", L"工作\\常用回复");
        add(7, Kind::Text, L"周末采购清单", L"notepad.exe", L"气泡水、橙子和新鲜薄荷。", L"");
        add(8, Kind::Email, L"hello@example.org", L"msedge.exe", L"hello@example.org");
        add(9, Kind::Text, L"测试长标题与英文排版 · A sufficiently long mixed title 🌿", L"Code.exe",
            L"示例内容", L"工作\\常用回复");
        add(10, Kind::Text, L"日期模板", manualSource, L"{{date}} {{time}}", nullptr, L"dm");
        CHECK(app.syncNotes(true));
        app.rebuildCollections();
        app.rebuildList(1);
    }

    // Hosted Windows desktops may be narrower than the simulated high-DPI
    // layouts. Allow this test window to extend off-screen while sizing it.
    // Preserve the application's minimum, resize frame and exact client checks.
    static LRESULT CALLBACK testFrame(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                      UINT_PTR, DWORD_PTR context) {
        const auto result = DefSubclassProc(hwnd, msg, wp, lp);
        if (msg == WM_GETMINMAXINFO) {
            auto& limit = reinterpret_cast<MINMAXINFO*>(lp)->ptMaxTrackSize;
            const auto& requested = *reinterpret_cast<const SIZE*>(context);
            limit.x = (std::max)(limit.x, requested.cx);
            limit.y = (std::max)(limit.y, requested.cy);
        }
        return result;
    }

    void view(const wchar_t* name, int width = 1040, int height = 616, int dpi = 96) {
        app.dpi_ = dpi;
        app.refreshIcons();
        app.fonts();
        SIZE frameSize{};
        CHECK(SetWindowSubclass(window, testFrame, 1, reinterpret_cast<DWORD_PTR>(&frameSize)));
        for (int i = 0; i < 2; ++i) {
            RECT client{}, frame{};
            GetClientRect(window, &client);
            GetWindowRect(window, &frame);
            frameSize = {app.u(width) + frame.right - frame.left - client.right,
                         app.u(height) + frame.bottom - frame.top - client.bottom};
            SetWindowPos(window, nullptr, 0, 0, frameSize.cx, frameSize.cy,
                         SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
        }
        CHECK(RemoveWindowSubclass(window, testFrame, 1));
        app.layout();
        app.preview();
        UpdateWindow(window);
        qa::pump();
        qa::checkBounds(window);
        RECT bounds{};
        GetClientRect(window, &bounds);
        if (bounds.right != app.u(width) || bounds.bottom != app.u(height))
            std::fprintf(stderr, "DPI=%d wanted %d x %d actual %ld x %ld\n",
                         dpi, app.u(width), app.u(height), bounds.right, bounds.bottom);
        CHECK(bounds.right == app.u(width) && bounds.bottom == app.u(height));
        const auto hit = [&](int x, int y) {
            POINT pt{x,y};
            ClientToScreen(window, &pt);
            return SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
        };
        CHECK(hit(app.u(2), app.u(3)) == HTTOPLEFT && hit(bounds.right - app.u(2), app.u(3)) == HTTOPRIGHT);
        CHECK(hit(app.u(200), app.u(3)) == HTTOP && hit(app.u(32), app.u(16)) == HTCAPTION);
        if (!app.expanded_) {
            const auto nav = qa::relativeBox(window, app.history_);
            CHECK(hit((nav.left + nav.right) / 2, (nav.top + nav.bottom) / 2) == HTCLIENT);
            if (app.searching_) {
                const int y = app.searchBox_.top + app.u(12);
                CHECK(hit(app.searchBox_.right - app.u(48), y) == HTCLIENT);
                if (app.railOpen_) {
                    POINT masked{app.searchBox_.left + app.u(42), y};
                    CHECK(ChildWindowFromPointEx(window, masked, CWP_SKIPINVISIBLE) == app.railHost_);
                    CHECK(ClientToScreen(window, &masked));
                    CHECK(SendMessageW(app.railHost_, WM_NCHITTEST, 0, MAKELPARAM(masked.x, masked.y)) == HTCAPTION);
                }
            }
        }
        if (!shots.empty() && name) {
            for (int i = 0; i < 15; ++i) { qa::pump(); Sleep(5); }
            app.thumbnails_.collect();
            qa::snapshot(window, shots, name);
        }
    }

    bool key(WPARAM code, bool control = false) {
        MSG msg{};
        msg.hwnd = GetFocus();
        msg.message = WM_KEYDOWN;
        msg.wParam = code;
        qa::ctrl = control;
        const bool result = app.handleInput(msg);
        qa::ctrl = false;
        return result;
    }

    void interactionChecks() {
        // Four combined notches must travel exactly as far as four separate messages.
        int remainder = 0, split = 0;
        constexpr int historyRowHeight = ui::PocketLayout::regularRow;
        const auto limit = 10000 * historyRowHeight;
        for (int i = 0; i != 4; ++i) split = wheelPosition(split, limit, 3 * historyRowHeight, 120, remainder);
        CHECK(split == 12 * historyRowHeight);
        CHECK(wheelPosition(0, limit, 3 * historyRowHeight, 480, remainder) == split);
        CHECK(wheelPosition(split, limit, 3 * historyRowHeight, -480, remainder) == 0);
        CHECK(wheelPosition(0, limit, 1, 60, remainder) == 0 && remainder == 60);
        CHECK(wheelPosition(0, limit, 1, 60, remainder) == 1 && remainder == 0);
        CHECK(wheelPosition(limit - 5, limit, 200, 480, remainder) == limit && !remainder);
        const auto first = app.find(4)->text;
        SetFocus(app.history_);
        MSG tab{app.history_, WM_KEYDOWN, VK_TAB};
        CHECK(IsDialogMessageW(window, &tab) && GetFocus() == app.favorites_);
        CHECK(key(VK_RETURN) && app.favoritesOnly_);
        SetFocus(app.history_);
        CHECK(key(VK_RETURN) && !app.favoritesOnly_);
        SetFocus(app.findButton_);
        CHECK(key(VK_RETURN) && app.searching_ && GetFocus() == app.search_);
        CHECK(key(VK_ESCAPE) && !app.searching_);
        SetFocus(app.list_);
        CHECK(key('F', true) && GetFocus() == app.search_);
        SetWindowTextW(app.search_, L"PM 记事本");
        CHECK(app.current() == 4 && app.visible_.size() == 1);
        CHECK(IsWindowVisible(app.clearSearch_));
        CHECK(key('A', true) && HIWORD(SendMessageW(app.search_, EM_GETSEL, 0, 0)) == 6);
        CHECK(key(VK_DOWN) && GetFocus() == app.list_);
        CHECK(key('C', true) && qa::copiedText() == first);
        const auto dialogs = qa::dialogs;
        CHECK(key(VK_DELETE) && app.find(4) && qa::dialogs == dialogs + 1);
        command(closeSearchId);
        CHECK(app.visible_.size() == 10 && !IsWindowVisible(app.clearSearch_));
        qa::seedClipboard(L"untouched");
        command(typeFilterId + 3);
        app.openSearch();
        SetWindowTextW(app.search_, L"pm");
        CHECK(app.visible_.empty());
        CHECK(key(VK_RETURN) && qa::copiedText() == L"untouched");
        command(emptyActionId);
        CHECK(app.visible_.size() == 10 && app.activeFilters_.empty() && !app.hasQuery_);
        CHECK(!IsWindowVisible(app.filterSummary_));
        app.openSearch();
        SetWindowTextW(app.search_, L"PM");
        CHECK(key(VK_RETURN) && qa::copiedText() == first);
        CHECK(key(VK_ESCAPE) && !app.hasQuery_ && GetFocus() == app.list_);
        app.openSearch();
        SetWindowTextW(app.search_, L"dm");
        CHECK(key(VK_RETURN) && qa::copiedText().find(L"{{") == std::wstring::npos && qa::copiedText() != first);
        command(closeSearchId);
        qa::choice = typeFilterId + 1;
        command(filtersId);
        CHECK(qa::popupItems >= 5 && app.typeFilter_ == 1);
        CHECK(app.visible_.size() == 4 && IsWindowVisible(app.filterSummary_));
        qa::choice = timeFilterId + 2;
        command(filtersId);
        CHECK(app.timeFilter_ == 2);
        command(searchMenuId);
        SetWindowTextW(app.search_, L"记事本");
        CHECK(app.visible_.size() == 2);
        app.status(L"");
        view(L"filters");
        command(filterSummaryId);
        CHECK(app.activeFilters_.empty() && app.hasQuery_);
        command(closeSearchId);
        qa::choice = oldestId;
        command(moreId);
        CHECK(app.visible_.front().id == 10);
        qa::choice = titleSortId;
        command(filtersId);
        CHECK(app.sort_ == titleSortId && app.visible_.size() == 10);
        command(newestId);
        CHECK(app.visible_.front().id == 1);
        qa::choice = 0;
        app.rebuildList(4);
        SendMessageW(app.body_, EM_SETSEL, 1, 4);
        view(nullptr, 960, 540);
        CHECK(SendMessageW(app.body_, EM_GETSEL, 0, 0) == MAKELONG(1, 4));
        command(expandId);
        CHECK(app.expanded_ && IsWindowVisible(app.body_) && !IsWindowVisible(app.list_));
        view(L"expanded");
        CHECK(key(VK_ESCAPE) && !app.expanded_);
        SetFocus(app.list_);
        CHECK(key('A', true) && app.selectedIds().size() == 10 && app.multiple_);
        app.doCommand(joinId);
        CHECK(app.feedbackProblem_ && IsWindowVisible(app.feedback_));
        view(L"feedback", 665, 434);
        SendMessageW(app.list_, LB_SETSEL, FALSE, -1);
        app.preview();
        CHECK(app.current() == 0 && !IsWindowVisible(app.paste_));
        command(emptyActionId);
        CHECK(app.current() == 1 && IsWindowVisible(app.paste_));
        waitForContent();
        auto bitmap = app.image_;
        CHECK(bitmap);
        view(nullptr, 884, 505);
        CHECK(app.image_ == bitmap);
        app.rebuildList(6);
        Payload data;
        CHECK(app.payloadFor(6, false, data) && data.size() == 2);
        CHECK(app.payloadFor(6, true, data) && data.size() == 1);
        command(plainId);
        CHECK(qa::copiedText() == app.find(6)->text);
        qa::choice = bindId + 3;
        app.actions(app.list_, true);
        CHECK(app.store_.shortcut(3) == 6);
        qa::seedClipboard(L"old");
        app.pasteSlot(3, {});
        CHECK(qa::copiedText() == app.find(6)->text);
        command(unbindId + 3);
        CHECK(!app.store_.shortcut(3));
        qa::choice = helpId;
        command(moreId);
        CHECK(qa::dialogs == dialogs + 2 && !app.busy_);
        qa::choice = 0;
        app.rebuildList(5);
        CHECK(!app.find(5)->pinned);
        command(pinId);
        CHECK(app.find(5)->pinned && std::filesystem::exists(app.store_.favoriteFile(5)));
        command(pinId);
        CHECK(!app.find(5)->pinned && app.store_.favoriteFile(5).empty());
        app.status(L"");
        CHECK(app.store_.items().front().id == 5);
        qa::exerciseDialog(window, [&] { command(recoveryId); }, [&](HWND form) {
            CHECK(SendDlgItemMessageW(form, 331, CB_GETCURSEL, 0, 0) == static_cast<int>(RecoveryKind::Removed));
            CHECK(SendDlgItemMessageW(form, 333, LB_GETCOUNT, 0, 0) == 1);
            CHECK(!IsWindowVisible(GetDlgItem(form, 335)));
            SendDlgItemMessageW(form, IDOK, BM_CLICK, 0, 0);
        });
        CHECK(app.find(5)->pinned && std::filesystem::exists(app.store_.favoriteFile(5)));
        app.rebuildList(5);
        command(pinId);
        CHECK(key('Z', true) && app.find(5)->pinned);
        command(pinId);
        CHECK(!app.find(5)->pinned);
        app.status(L"");
        app.rebuildList(3);
        const auto fourth = std::find_if(app.visible_.begin(), app.visible_.end(), [](const auto& r){ return r.id == 4; });
        CHECK(fourth != app.visible_.end());
        SendMessageW(app.list_, LB_SETSEL, TRUE, fourth - app.visible_.begin());
        app.preview();
        CHECK(app.multiple_ && app.selectedIds().size() == 2);
        view(L"multiple");
        view(nullptr, 665, 434, 144);
        view(nullptr);
        command(pasteId);
        CHECK(qa::copiedText() == app.find(3)->text + L"\r\n" + first);
        CHECK(IsWindowVisible(app.queueButton_) && !IsWindowVisible(app.copy_));
        SendMessageW(app.queueButton_, BM_CLICK, 0, 0);
        CHECK(app.queue_.size() == 2 && app.queuePosition_ == 0);
        queueChecks(first);
        app.status(L"");
        app.rebuildList(4);
        command(favoritesId);
        app.rebuildList(4);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(listId, LBN_DBLCLK), reinterpret_cast<LPARAM>(app.list_));
        CHECK(!IsWindowVisible(window) && qa::copiedText() == first);
        ShowWindow(window, SW_SHOW);
        command(historyId);
        app.rebuildList(3);
        SendMessageW(window, WM_COMMAND, MAKEWPARAM(listId, LBN_DBLCLK), reinterpret_cast<LPARAM>(app.list_));
        CHECK(IsWindowVisible(window) && qa::copiedText() == app.find(3)->text);
        app.status(L"");
    }

    void queueChecks(const std::wstring& first) {
        const HWND target = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"private test",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 200, 140, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(target);
        const auto field = [&](int y) { return CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE,
            10, y, 100, 30, target, nullptr, GetModuleHandleW(nullptr), nullptr); };
        const auto one = field(10), two = field(50);
        CHECK(one && two);
        SetActiveWindow(target);
        SetFocus(one);
        const auto external = PasteTarget::from(target, window);
        CHECK(external.window == target && external.focus == one && external.ready(window));
        CHECK(!PasteTarget::from(GetDesktopWindow(), window).window);
        CHECK(!PasteTarget::from(window, window).window);
        auto stale = external;
        ++stale.process;
        CHECK(!stale.valid(window) && !stale.ready(window));
        app.previous_ = external;
        app.rememberTarget(GetDesktopWindow());
        CHECK(!app.previous_.window);
        app.pasteQueue(external);
        CHECK(app.pending_ && app.pending_->queued == 3);
        qa::seedClipboard(L"newer");
        app.finishPaste();
        CHECK(!app.pending_ && !app.queuePosition_ && qa::copiedText() == L"newer");
        qa::clipboardBusy = true;
        app.pasteQueue(external);
        app.finishPaste();
        CHECK(app.pending_ && !app.queuePosition_);
        app.pending_->deadline = 0;
        app.finishPaste();
        CHECK(!app.pending_ && !app.queuePosition_ && app.feedbackProblem_);
        qa::clipboardBusy = false;
        app.pasteQueue(external);
        qa::ctrl = true;
        app.finishPaste();
        CHECK(app.pending_ && !app.queuePosition_);
        app.pending_->deadline = 0;
        app.finishPaste();
        qa::ctrl = false;
        CHECK(!app.pending_ && !app.queuePosition_ && !qa::sends);
        app.pasteQueue(external);
        SetFocus(two);
        app.finishPaste();
        CHECK(!app.queuePosition_ && !qa::sends && GetFocus() == two);
        SetFocus(one);
        app.pasteQueue(external);
        app.finishPaste();
        CHECK(!app.queuePosition_ && qa::sends == 1 && app.feedbackProblem_);
        CHECK(app.feedbackText_.find(L"等待重试") != std::wstring::npos);
        qa::allowKeys = true;
        SendMessageW(window, WM_HOTKEY, queueHotkey, 0);
        app.finishPaste();
        CHECK(!app.pending_ && app.queuePosition_ == 1 && qa::copiedText() == app.find(3)->text);
        CHECK(qa::sends == 2 && !app.feedbackProblem_ && app.feedbackText_.find(L"已发送") != std::wstring::npos);
        CHECK(IsWindowVisible(app.resultTip_.window()) && GetActiveWindow() == target);
        SendMessageW(window, WM_TIMER, resultTimer, 0);
        CHECK(!app.resultTip_.window());
        app.pasteQueue(external);
        app.busy_ = true;
        app.finishPaste();
        app.busy_ = false;
        CHECK(!app.pending_ && app.queuePosition_ == 1);
        app.pasteQueue(external);
        ShowWindow(window, SW_SHOW);
        SetActiveWindow(window);
        app.finishPaste();
        CHECK(qa::sends == 2 && app.queuePosition_ == 1 && GetActiveWindow() == window);
        app.previous_ = external;
        SendMessageW(window, WM_HOTKEY, queueHotkey, 0);
        CHECK(!app.pending_ && app.queuePosition_ == 1 && qa::copiedText() == first && qa::sends == 2);
        app.pasteQueue(external);
        app.finishPaste(); // Could not restore the previous window.
        CHECK(app.queuePosition_ == 1 && qa::sends == 2);
        qa::allowFocus = true;
        qa::restoreField = one;
        command(retryQueueId);
        CHECK(app.pending_ && app.pending_->target.focus == one && app.pending_->fromPanel);
        app.finishPaste();
        CHECK(GetActiveWindow() == target && GetFocus() == one);
        qa::restoreField = nullptr;
        CHECK(app.queuePosition_ == 2 && qa::sends == 3 && qa::copiedText() == first);
        SendMessageW(window, WM_HOTKEY, backKey.id(), 0);
        CHECK(app.queuePosition_ == 1 && qa::sends == 3 && !app.pending_);
        command(backQueueId);
        CHECK(!app.queuePosition_);
        app.pasteQueue(PasteTarget::from(target, window));
        DestroyWindow(target);
        app.finishPaste();
        CHECK(!app.queuePosition_ && qa::sends == 3 && app.feedbackProblem_);
        app.queue_[0] = 9999999;
        app.pasteQueue({});
        CHECK(!app.queuePosition_ && app.feedbackText_.find(L"移除") != std::wstring::npos);
        command(skipQueueId);
        CHECK(app.queuePosition_ == 1);
        command(clearQueueId);
        CHECK(app.queue_.empty() && !app.queuePosition_ && app.find(3) && app.find(4));
        qa::allowKeys = qa::allowFocus = false;
        ShowWindow(window, SW_SHOW);
        SetActiveWindow(window);
        app.previous_ = {};
    }

    // Exercise the real owner-draw path without sampling the desktop.
    void checkNavigationCorners(HWND button, UINT state, COLORREF face) {
        DRAWITEMSTRUCT item{};
        item.CtlType = ODT_BUTTON;
        item.CtlID = GetDlgCtrlID(button);
        item.hwndItem = button;
        item.itemAction = ODA_DRAWENTIRE;
        item.itemState = state;
        CHECK(GetClientRect(button, &item.rcItem));
        const int w = item.rcItem.right, h = item.rcItem.bottom;
        item.hDC = CreateCompatibleDC(nullptr);
        const auto bitmap = CreateBitmap(w, h, 1, 32, nullptr);
        CHECK(item.hDC && bitmap);
        const auto old = SelectObject(item.hDC, bitmap);
        CHECK(SendMessageW(app.railHost_, WM_DRAWITEM, item.CtlID, reinterpret_cast<LPARAM>(&item)));
        const auto pixel = [&](int x, int y) { return GetPixel(item.hDC, x, y); };
        const bool focus = (state & ODS_FOCUS) && !(state & ODS_NOFOCUSRECT);
        const int pad = app.u(6), ring = pad + app.u(2);
        const bool top = button == app.history_;
        CHECK(pixel(0, top ? 0 : h - 1) == brand::bayRail);
        CHECK(pixel(0, top ? h - 1 : 0) == brand::panel);
        CHECK(pixel(w / 2, 0) == brand::panel && pixel(w / 2, pad) == face);
        CHECK(pixel(w / 2, ring) == (focus ? brand::selectedInk : face));
        CHECK(pixel(w / 2, ring + 1) == face);
        // Check the rendered control first. Then isolate the backing, so
        // the asymmetric clock and star cannot mask errors in the circles.
        CHECK(pixel(ring, h / 2) == (focus ? brand::selectedInk : face));
        drawNavigationSurface(item.hDC, item.rcItem, app.dpi_, face,
                              focus ? brand::selectedInk : CLR_INVALID, top);
        const int radius = (h + 1) / 2;
        std::set<COLORREF> shades;
        bool mirrored = true, monotone = true;
        for (int y = pad; y < radius; ++y) {
            COLORREF last = brand::panel;
            for (int x = pad; x < radius; ++x) {
                // Only the inner disk is symmetric. The two halves share a backing.
                const int dx = h - 2 * x, dy = h - 2 * y;
                if (dx*dx + dy*dy > h*h) continue;
                const auto p = pixel(x, y);
                mirrored &= p == pixel(y, x) && p == pixel(w-1-x, y) &&
                            p == pixel(x, h-1-y) && p == pixel(w-1-x, h-1-y);
                // Coverage must approach the face monotonically on either a light or dark rail.
                const auto approaches = [](int start, int next, int end) {
                    return start <= end ? start <= next && next <= end : start >= next && next >= end;
                };
                monotone &= approaches(GetRValue(last), GetRValue(p), GetRValue(face)) &&
                            approaches(GetGValue(last), GetGValue(p), GetGValue(face)) &&
                            approaches(GetBValue(last), GetBValue(p), GetBValue(face));
                if (p != face && p != brand::panel && p != brand::selectedInk) shades.insert(p);
                last = p;
            }
        }
        CHECK(mirrored);
        CHECK(focus || monotone);
        CHECK(shades.size() >= 6);
        SelectObject(item.hDC, old);
        DeleteObject(bitmap);
        DeleteDC(item.hDC);
    }

    // Exercise the real input filter and WM_TIMER without moving the user's pointer.
    void railPointer(HWND hit, UINT event = WM_MOUSEMOVE, bool settle = true) {
        POINT point{app.u(28), app.u(28)};
        if (hit == app.list_) point.x = app.listBox_.right - app.listBox_.left - app.u(20);
        CHECK(ClientToScreen(hit, &point));
        qa::cursorPoint = point;
        qa::cursorTarget = hit;
        MSG msg{};
        msg.hwnd = event == WM_MOUSELEAVE ? app.history_ : hit;
        msg.message = event;
        msg.pt = point;
        CHECK(!app.handleInput(msg));
        if (settle) {
            SendMessageW(window, WM_TIMER, railTimer, 0);
            app.advanceRail(RailMotion::Clock::now() + std::chrono::seconds(1));
        }
        qa::cursorTarget = nullptr;
    }

    void waitForRail(HWND hit, UINT event) {
        railPointer(hit, event, false);
        CHECK(app.railPending_);
        qa::cursorTarget = hit;
        const auto until = GetTickCount64() + 2500;
        const auto list = qa::relativeBox(window, app.list_);
        const auto buffer = app.historyViewport_.buffer;
        const auto initialClip = app.current();
        const auto search = app.searchBox_;
        const auto card = app.card_;
        const auto opening = !app.railOpen_;
        auto last = app.rail_.right;
        int frames = 0;
        bool stable = true;
        const auto start = RailMotion::Clock::now();
        while ((app.railPending_ || app.railMotion_.running()) && GetTickCount64() < until) {
            if (app.railMotion_.running()) {
                MSG message{};
                if (app.pollRailMessage(message)) {
                    TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            } else {
                MsgWaitForMultipleObjectsEx(0, nullptr, 50, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                qa::pump();
            }
            const auto actual = qa::relativeBox(window, app.list_);
            stable = stable && EqualRect(&list, &actual) && EqualRect(&card, &app.card_) &&
                     EqualRect(&search, &app.searchBox_) && (opening ? app.rail_.right >= last : app.rail_.right <= last);
            if (app.rail_.right != last) ++frames;
            last = app.rail_.right;
        }
        qa::cursorTarget = nullptr;
        CHECK(stable && !app.railPending_ && !app.railMotion_.running() && GetTickCount64() < until);
        CHECK(app.current() == initialClip && (!buffer || buffer == app.historyViewport_.buffer));
        CHECK(app.railOpen_ == opening && frames > 0);
        const double duration = std::chrono::duration<double, std::milli>(RailMotion::Clock::now() - start).count();
        std::printf("Rail %s: %d widths over %.0f ms including hover delay. List stationary.\n",
                    opening ? "in" : "out", frames, duration);
    }

    void railMotionChecks() {
        using namespace std::chrono_literals;
        RailMotion motion;
        const RailMotion::Time start{};
        motion.start(true, true, start);
        motion.advance(start + 10ms);
        const auto first = motion.position();
        motion.advance(start + 90ms);
        const auto halfway = motion.position();
        CHECK(first > 0 && first < 0.03 && halfway > 0.3 && halfway < 0.8);
        motion.start(false, true, start + 90ms);
        CHECK(motion.position() == halfway);
        motion.advance(start + 130ms);
        const auto retreat = motion.position();
        CHECK(retreat > 0 && retreat < halfway);
        motion.start(true, true, start + 130ms);
        CHECK(motion.position() == retreat);
        motion.advance(start + 1s);
        CHECK(!motion.running() && motion.position() == 1.0);
        motion.start(false, false, start + 1s);
        CHECK(!motion.running() && motion.position() == 0.0);
    }

    void pocketChecks() {
        const int height = app.u(app.pocket_.rowDip());
        CHECK(SendMessageW(app.list_, LB_GETITEMHEIGHT, 0, 0) == height);
        CHECK(app.visible_.size() >= 2 && app.visible_[0].kind == Kind::Image &&
              app.visible_[1].kind == Kind::Markdown && app.current() == app.visible_[1].id);
        const RECT bounds{0, 0, app.listBox_.right - app.listBox_.left, height};
        const RECT marker{0, 0, app.u(65), height};
        qa::TestSurface row(bounds.right, height);
        app.drawHistoryRow(row.dc, bounds, 1, true);
        CHECK(GetPixel(row.dc, 0, 0) == brand::fieldSurface);
        CHECK(GetPixel(row.dc, bounds.right / 2, app.u(9)) == brand::selected);
        CHECK(row.matching(marker, brand::blueKey) > app.u(30));
        CHECK(row.matching(marker, brand::panel) > app.u(110));
        app.drawHistoryRow(row.dc, bounds, 0, true);
        CHECK(row.matching(marker, brand::blueKey) == 0); // never hide a thumbnail under the cat
        app.drawHistoryRow(row.dc, bounds, 1, false);
        CHECK(GetPixel(row.dc, bounds.right / 2, app.u(9)) == brand::fieldSurface);

        DRAWITEMSTRUCT button{};
        button.CtlType = ODT_BUTTON;
        button.CtlID = pasteId;
        button.hwndItem = app.paste_;
        button.itemAction = ODA_DRAWENTIRE;
        CHECK(GetClientRect(app.paste_, &button.rcItem));
        const int w = button.rcItem.right, h = button.rcItem.bottom;
        CHECK(w == app.u(app.pocket_.compact ? 85 : 117));
        CHECK(h == app.u(app.pocket_.compact ? 38 : 43));
        qa::TestSurface paste(w, h);
        button.hDC = paste.dc;
        CHECK(app.drawItem(button));
        CHECK(GetPixel(paste.dc, 0, 0) == brand::panel);
        const auto color = GetPixel(paste.dc, w / 2, app.u(6));
        CHECK(color == brand::accent || color == brand::accentHover);
        CHECK(paste.matching({0, 0, w / 2 - app.u(7), h}, brand::onAccent) > app.u(9));
        CHECK(paste.matching({0, h - app.u(2), w, h}, brand::accentPressed) > w / 3);
    }

    void sunnyBayChecks() {
        railMotionChecks();
        // Measure the native client, not the Windows resize border around it.
        view(nullptr, 1142, 697);
        CHECK(!app.railOpen_ && app.rail_.right == 76 && app.sidebar_.right == 491);
        CHECK(!GetDlgItem(window, 278) && !GetDlgItem(app.railHost_, 278) && !IsWindowVisible(app.typeButtons_[0]));
        CHECK(IsWindow(app.railHost_) && GetParent(app.history_) == app.railHost_ && GetParent(app.tree_.window) == app.railHost_);
        const auto originalList = qa::relativeBox(window, app.list_);
        const auto originalSearch = qa::relativeBox(window, app.search_);
        const auto preview = app.imageBox_;
        railPointer(app.history_, WM_MOUSEMOVE, false);
        CHECK(!app.railOpen_ && app.railPending_);
        railPointer(app.list_, WM_MOUSELEAVE);
        CHECK(!app.railOpen_ && !app.railPending_); // passing over the rail does not open it
        SetFocus(app.history_);
        CHECK(key(VK_RIGHT) && GetFocus() == app.typeButtons_[0]);
        CHECK(key(VK_ESCAPE) && !app.railOpen_ && GetFocus() == app.list_);
        SetFocus(app.history_);
        CHECK(key(VK_RIGHT) && app.railKeyboard_);
        railPointer(app.list_, WM_LBUTTONDOWN);
        CHECK(!app.railOpen_ && !app.railKeyboard_);
        waitForRail(window, WM_NCMOUSEMOVE);
        CHECK(app.railOpen_ && app.rail_.right == 220 && app.sidebar_.right == 491);
        CHECK(EqualRect(&preview, &app.imageBox_));
        const auto currentList = qa::relativeBox(window, app.list_);
        const auto currentSearch = qa::relativeBox(window, app.search_);
        CHECK(EqualRect(&originalList, &currentList) && EqualRect(&originalSearch, &currentSearch));
        CHECK(currentList.left < app.rail_.right && currentList.right > app.rail_.right);
        const POINT covered{currentList.left + 20, currentList.top + 95};
        const POINT uncovered{currentList.right - 20, currentList.top + 95};
        CHECK(ChildWindowFromPointEx(window, covered, CWP_SKIPINVISIBLE) == app.railHost_);
        CHECK(ChildWindowFromPointEx(window, uncovered, CWP_SKIPINVISIBLE) == app.list_);
        railPointer(app.list_, WM_MOUSEMOVE, false);
        CHECK(app.railPending_ && app.railOpen_);
        railPointer(app.typeButtons_[1], WM_MOUSELEAVE);
        CHECK(!app.railPending_ && app.railOpen_); // crossing children cancels a pending close
        waitForRail(app.list_, WM_MOUSELEAVE);
        CHECK(!app.railOpen_);
        CHECK(ChildWindowFromPointEx(window, covered, CWP_SKIPINVISIBLE) == app.list_);
        railPointer(app.history_);
        checkNavigationCorners(app.history_, 0, brand::bayNavigation);
        checkNavigationCorners(app.history_, ODS_SELECTED, brand::tabTrack);
        CHECK(app.imageBox_.right - app.imageBox_.left == 566);
        CHECK(app.visible_.size() > 1 && app.visible_[1].kind != Kind::Image);
        const RECT historyRow{0, 0, originalList.right - originalList.left, app.u(app.pocket_.rowDip())};
        qa::TestSurface history(historyRow.right, historyRow.bottom);
        app.drawHistoryRow(history.dc, historyRow, 1, true);
        const RECT ears{0, 0, app.u(65), historyRow.bottom / 2};
        CHECK(history.matching(ears, brand::apricot) > 4);
        app.drawHistoryRow(history.dc, historyRow, 1, false);
        CHECK(history.matching(ears, brand::apricot) == 0);
        CHECK(app.imageBox_.bottom - app.imageBox_.top == 443);
        // Paint only the sampled pixel into a private DC, independent of screen visibility.
        const auto dc = CreateCompatibleDC(nullptr);
        const auto sample = CreateBitmap(1, 1, 1, 32, nullptr);
        CHECK(dc && sample);
        const auto original = SelectObject(dc, sample);
        const auto pixel = [&](int x, int y) {
            SetViewportOrgEx(dc, -x, -y, nullptr);
            app.draw(dc);
            if (x < app.rail_.right)
                SendMessageW(app.railHost_, WM_PRINTCLIENT, reinterpret_cast<WPARAM>(dc), PRF_CLIENT);
            return GetPixel(dc, x, y);
        };
        CHECK(pixel(4, 70) == RGB(255,241,198));
        CHECK(pixel(237, 70) == RGB(255, 249, 231));
        CHECK(pixel(493, 70) == RGB(255, 241, 198));
        CHECK(pixel(545, 70) == RGB(255,253,245));
        SelectObject(dc, original);
        DeleteObject(sample);
        DeleteDC(dc);
        CHECK(!IsWindowVisible(app.search_) && IsWindowVisible(app.options_));
        CHECK(IsWindowVisible(app.typeButtons_[0]) && IsWindowVisible(app.typeButtons_.back()));
        SendMessageW(app.typeButtons_[1], BM_CLICK, 0, 0);
        CHECK(app.typeFilter_ == 1 && app.visible_.size() == 4);
        SendMessageW(app.typeButtons_[0], BM_CLICK, 0, 0);
        CHECK(!app.typeFilter_ && app.visible_.size() == 10);

        command(favoritesId);
        app.rebuildList(2);
        pocketChecks();
        CHECK(!IsWindowVisible(app.typeButtons_[0]) && IsWindowVisible(app.feature_));
        const auto doc = qa::relativeBox(window, app.markdown_);
        const auto paste = qa::relativeBox(window, app.paste_);
        const auto copy = qa::relativeBox(window, app.copy_);
        CHECK(doc.top == app.imageBox_.top && doc.bottom == app.imageBox_.bottom);
        CHECK(paste.top > doc.bottom && copy.right < paste.left && paste.top == copy.top);
        CHECK(IsWindowVisible(app.tree_.window) && IsWindowVisible(app.addGroup_));
        CHECK(qa::relativeBox(window, app.options_).top > qa::relativeBox(window, app.tree_.window).bottom);
        CHECK(app.featuredCount_ == 0 && app.visible_.front().id == 1);
        const auto path = app.store_.favoriteFile(2);
        SendMessageW(app.feature_, BM_CLICK, 0, 0);
        CHECK(app.featuredCount_ == 1 && app.visible_.front().id == 2 && app.current() == 2);
        CHECK(controlText(app.feature_) == L"取消置顶" && controlText(app.pin_) == L"取消收藏");
        command(historyId);
        CHECK(!IsWindowVisible(app.feature_) && app.visible_.front().id == 1);
        command(favoritesId);
        CHECK(app.visible_.front().id == 2 && app.current() == 2);
        command(featureId);
        CHECK(app.featuredCount_ == 0 && app.visible_.front().id == 1 && app.current() == 2);
        CHECK(app.find(2)->pinned && app.store_.favoriteFile(2) == path && std::filesystem::exists(path));

        for (const int dpi : {96, 120, 144, 192}) {
            view(nullptr, 884, 505, dpi);
            pocketChecks();
            const auto wide = app.rail_.right;
            const auto card = app.card_;
            const auto top = app.listBox_.top;
            const auto fixedList = qa::relativeBox(window, app.list_);
            const auto fixedSearch = app.searchBox_;
            checkNavigationCorners(app.favorites_, 0, brand::bayNavigation);
            checkNavigationCorners(app.favorites_, ODS_FOCUS, brand::bayNavigation);
            app.historyViewport_.rowOffset = 7;
            app.historyViewport_.wheelRemainder = 13;
            railPointer(app.list_);
            CHECK(!app.railOpen_ && app.rail_.right == app.u(65) && app.current() == 2);
            CHECK(!IsWindowVisible(app.tree_.window) && !IsWindowVisible(app.addGroup_));
            CHECK(EqualRect(&card, &app.card_) && app.listBox_.top == top);
            const auto compactList = qa::relativeBox(window, app.list_);
            CHECK(EqualRect(&fixedList, &compactList) && EqualRect(&fixedSearch, &app.searchBox_));
            checkNavigationCorners(app.favorites_, ODS_FOCUS | ODS_NOFOCUSRECT, brand::bayNavigation);
            qa::checkBounds(window);
            railPointer(app.favorites_);
            CHECK(app.railOpen_ && app.rail_.right == wide && wide > app.u(65));
            const auto wideList = qa::relativeBox(window, app.list_);
            CHECK(EqualRect(&wideList, &fixedList) && EqualRect(&fixedSearch, &app.searchBox_));
            CHECK(fixedList.left < app.rail_.right && fixedList.left == app.u(65) + app.u(13));
            CHECK(IsWindowVisible(app.tree_.window) && IsWindowVisible(app.addGroup_));
            CHECK(app.historyViewport_.rowOffset == 7 && app.historyViewport_.wheelRemainder == 13);
            app.alignHistory();
            qa::checkBounds(window);
        }
        railPointer(app.list_);
        SetFocus(app.favorites_);
        CHECK(key(VK_RIGHT) && GetFocus() == app.tree_.window && app.railOpen_);
        CHECK(key(VK_ESCAPE) && !app.railOpen_ && GetFocus() == app.list_);
        railPointer(app.favorites_);

        // A menu runs a nested message loop. Hold the tree until that loop exits.
        railPointer(app.list_, WM_MOUSEMOVE, false);
        app.busy_ = true;
        SendMessageW(window, WM_TIMER, railTimer, 0);
        CHECK(app.railOpen_ && !app.railPending_);
        qa::cursorTarget = app.list_;
        SendMessageW(window, WM_EXITMENULOOP, TRUE, 0);
        app.busy_ = false;
        CHECK(app.railPending_);
        SendMessageW(window, WM_TIMER, railTimer, 0);
        app.advanceRail(RailMotion::Clock::now() + std::chrono::seconds(1));
        qa::cursorTarget = nullptr;
        CHECK(!app.railOpen_);
        railPointer(app.favorites_);

        // Exercise compact and regular layouts and empty / multi-select states.
        for (const int width : {665, 780, 812, 884, 980, 1142}) {
            view(nullptr, width, 505, 120);
            app.status(L"已复制。");
            qa::checkBounds(window);
            app.status(L"");
        }
        command(searchMenuId);
        SetWindowTextW(app.search_, L"不会命中的测试搜索词");
        view(nullptr, 665, 434);
        CHECK(IsWindowVisible(app.emptyAction_) && !IsWindowVisible(app.feature_));
        command(closeSearchId);
        view(nullptr, 1142, 697);
        railPointer(app.list_);
        command(historyId);
        app.rebuildList(1);
    }

    void favoriteHotkeyChecks() {
        const auto hotkey = [&](int id) { SendMessageW(window, WM_HOTKEY, id, 0); };
        const auto tree = app.tree_.window;
        hotkey(favoritesHotkey);
        CHECK(app.favoritesOnly_ && !app.railOpen_ && !IsWindowVisible(tree) && app.visible_.size() == 7);
        railPointer(app.favorites_);
        CHECK(IsWindowVisible(tree));

        // A new clipboard item while hidden must not move the favorites viewport.
        view(nullptr, 884, 505);
        app.selectRow(2);
        const auto selectedId = app.current();
        SendMessageW(app.list_, LB_SETTOPINDEX, 1, 0);
        CHECK(SendMessageW(app.list_, LB_GETTOPINDEX, 0, 0) == 1);
        const auto sequenceBeforeToggle = qa::sequence;
        CHECK(GetActiveWindow() == window);
        hotkey(favoritesHotkey);
        CHECK(!IsWindowVisible(window) && app.favoritesOnly_);
        CHECK(qa::sequence == sequenceBeforeToggle);
        qa::seedClipboard(L"new history while favorites hidden");
        app.capture();
        app.collectHistory(true);
        CHECK(!IsWindowVisible(window) && app.contentDirty_);
        hotkey(favoritesHotkey);
        CHECK(IsWindowVisible(window) && app.favoritesOnly_ && app.current() == selectedId);
        CHECK(SendMessageW(app.list_, LB_GETTOPINDEX, 0, 0) == 1);
        hotkey(paletteHotkey);
        CHECK(!app.favoritesOnly_ && app.visible_.size() == 11);
        hotkey(paletteHotkey);
        CHECK(IsWindowVisible(window) && !app.favoritesOnly_);
        const auto captured = app.visible_.front().id;
        CHECK(app.find(captured)->text == L"new history while favorites hidden");
        hotkey(favoritesHotkey);
        CHECK(app.current() == selectedId && SendMessageW(app.list_, LB_GETTOPINDEX, 0, 0) == 1);
        view(nullptr);

        CHECK(!app.railOpen_ && !IsWindowVisible(tree));
        railPointer(app.favorites_);
        auto node = TreeView_GetRoot(tree);
        while (node && app.tree_.row(node)->key != L"旅行\\镰仓") node = TreeView_GetNextVisible(tree, node);
        CHECK(node && TreeView_SelectItem(tree, node) && app.visible_.size() == 2);
        app.selectRow(1);
        const auto checkNote = [&] {
            CHECK(IsWindowVisible(window) && app.favoritesOnly_ && app.folder_ == L"旅行\\镰仓");
            const auto row = app.tree_.row(TreeView_GetSelection(tree));
            CHECK(row && row->key == app.folder_ && app.visible_.size() == 2);
            CHECK(app.current() == 2 && IsWindowVisible(app.markdown_));
        };
        checkNote();
        hotkey(favoritesHotkey);
        CHECK(!IsWindowVisible(window));
        hotkey(favoritesHotkey);
        checkNote();
        CHECK(key(VK_ESCAPE) && !IsWindowVisible(window));
        SendMessageW(window, trayMessage, 1, WM_LBUTTONUP);
        checkNote();
        ShowWindow(window, SW_MINIMIZE);
        hotkey(favoritesHotkey);
        CHECK(!IsIconic(window));
        checkNote();
        const auto other = CreateWindowW(L"STATIC", L"", WS_POPUP | WS_VISIBLE, 0, 0, 80, 80,
                                         nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        CHECK(other);
        SetActiveWindow(other);
        CHECK(GetActiveWindow() == other);
        hotkey(favoritesHotkey);
        CHECK(GetActiveWindow() == window);
        checkNote();
        DestroyWindow(other);
        qa::choice = showHistoryId;
        SendMessageW(window, trayMessage, 1, WM_RBUTTONUP);
        CHECK(!app.favoritesOnly_);
        SendMessageW(window, WM_CLOSE, 0, 0);
        qa::choice = showFavoritesId;
        SendMessageW(window, trayMessage, 1, WM_RBUTTONUP);
        qa::choice = 0;
        checkNote();
        hotkey(paletteHotkey);
        CHECK(!app.favoritesOnly_ && app.folder_.empty());
        app.selectRow(0);
        SendMessageW(window, WM_CLOSE, 0, 0);
        hotkey(favoritesHotkey);
        checkNote();
        command(historyId);
        app.selectRow(0);
        command(typeFilterId + 3);
        app.openSearch();
        SetWindowTextW(app.search_, L"不存在的历史记录");
        CHECK(app.visible_.empty());
        command(favoritesId);
        CHECK(!app.searching_ && !app.typeFilter_ && !GetWindowTextLengthW(app.search_));
        checkNote();
        command(historyId);
        CHECK(app.store_.erase(captured));
        app.rebuildCollections();
        app.rebuildList(1);
    }

    void hotkeySettingsChecks() {
        constexpr UINT mods = MOD_CONTROL | MOD_SHIFT;
        const auto set = [](HWND form, int id, UINT value) {
            const auto combo = GetDlgItem(form, id);
            const auto count = SendMessageW(combo, CB_GETCOUNT, 0, 0);
            int i = 0;
            while (i < count && SendMessageW(combo, CB_GETITEMDATA, i, 0) != value) ++i;
            CHECK(i < count && SendMessageW(combo, CB_SETCURSEL, i, 0) == i);
            SendMessageW(form, WM_COMMAND, MAKEWPARAM(id, CBN_SELCHANGE), reinterpret_cast<LPARAM>(combo));
        };
        const auto click = [](HWND form, int id) { SendDlgItemMessageW(form, id, BM_CLICK, 0, 0); };
        qa::choice = settingsId;
        qa::exerciseDialog(window, [&] { command(moreId); }, [&](HWND form) {
            qa::checkBounds(form);
            qa::checkSettingsColors(form);
            qa::exerciseDialog(form, [&]{ click(form,322); }, [&](HWND privacy) {
                CHECK(IsDlgButtonChecked(privacy,352));
                click(privacy,352);
                CHECK(!IsWindowEnabled(GetDlgItem(privacy,353)));
                click(privacy,IDCANCEL);
            });
            CHECK(app.policy_.recording);
            CHECK(controlText(GetDlgItem(form, 313)) == L"Ctrl+Alt");
            CHECK(controlText(GetDlgItem(form, 315)) == L"V" && controlText(GetDlgItem(form, 319)) == L"F");
            set(form, 315, 'F');
            click(form, IDOK);
            CHECK(IsWindow(form) && controlText(GetDlgItem(form, 320)).find(L"不同") != std::wstring::npos);
            set(form, 315, 'B');
            click(form, IDOK);
            CHECK(IsWindow(form) && controlText(GetDlgItem(form, 320)).find(L"顺序粘贴") != std::wstring::npos);
            set(form, 313, mods);
            set(form, 315, VK_F17);
            set(form, 317, mods);
            set(form, 319, VK_F18);
            click(form, IDOK);
        });
        const OpenHotkey first{mods, VK_F17}, second{mods, VK_F18};
        CHECK(app.openKeys_[0].id() == first.id() && app.openKeys_[1].id() == second.id());
        CHECK(app.registeredKeys_[0] && app.registeredKeys_[1]);
        CHECK(std::wstring(app.tray_.szTip).find(L"Ctrl+Shift+F18") != std::wstring::npos);
        SendMessageW(window, WM_HOTKEY, second.id(), 0);
        CHECK(app.favoritesOnly_ && IsWindowVisible(window));
        SendMessageW(window, WM_HOTKEY, second.id(), 0);
        CHECK(!IsWindowVisible(window));
        SendMessageW(window, WM_HOTKEY, second.id(), 0);
        CHECK(IsWindowVisible(window) && app.favoritesOnly_);
        SendMessageW(window, WM_HOTKEY, paletteHotkey, 0);
        CHECK(app.favoritesOnly_);
        SendMessageW(window, WM_HOTKEY, first.id(), 0);
        CHECK(!app.favoritesOnly_);

        // Simulate another application's binding. A failure on the second
        // chord must also release the first one without losing the old pair.
        CHECK(RegisterHotKey(nullptr, 90, mods, VK_F20));
        CHECK(!app.applyOpenKeys({{{mods, VK_F19}, {mods, VK_F20}}}).empty());
        CHECK(RegisterHotKey(nullptr, 91, mods, VK_F19));
        CHECK(!RegisterHotKey(nullptr, 92, mods, VK_F17) && !RegisterHotKey(nullptr, 93, mods, VK_F18));
        CHECK(UnregisterHotKey(nullptr, 90) && UnregisterHotKey(nullptr, 91));
        CHECK(app.openKeys_[0].id() == first.id() && app.store_.openHotkeys()[1].id() == second.id());
        CHECK(app.applyOpenKeys({second, first}).empty());
        SendMessageW(window, WM_HOTKEY, first.id(), 0);
        CHECK(app.favoritesOnly_);
        SendMessageW(window, WM_CLOSE, 0, 0);
        qa::exerciseDialog(window, [&] { SendMessageW(window, trayMessage, 1, WM_RBUTTONUP); }, [&](HWND form) {
            CHECK(controlText(GetDlgItem(form, 315)) == L"F18");
            click(form, 321);
            CHECK(controlText(GetDlgItem(form, 315)) == L"V" && controlText(GetDlgItem(form, 319)) == L"F");
            click(form, IDCANCEL);
        });
        qa::choice = 0;
        CHECK(!IsWindowVisible(window));
        CHECK(app.openKeys_[0].id() == second.id() && app.store_.openHotkeys()[1].id() == first.id());
        const OpenHotkey third{MOD_ALT, VK_F19};
        CHECK(app.applyOpenKeys({second, third}).empty());
        CHECK(RegisterHotKey(nullptr, 94, mods, VK_F17));
        CHECK(UnregisterHotKey(nullptr, 94));
        CHECK(app.applyOpenKeys({second, first}).empty());
        // A running portable build already owns the real B chord. Exercise
        // registration transfer by ID with a spare test key on this desktop.
        CHECK(RegisterHotKey(window, backKey.id(), backKey.modifiers | MOD_NOREPEAT, VK_F21));
        app.backRegistered_ = true;
        app.listen_ = true;
        CHECK(app.applyOpenKeys({second, backKey}).empty() && !app.backRegistered_);
        CHECK(app.store_.openHotkeys()[1].id() == backKey.id());
        CHECK(app.applyOpenKeys({second, first}).empty() && app.backRegistered_);
        CHECK(UnregisterHotKey(window, backKey.id()));
        app.backRegistered_ = false;
        app.listen_ = false;
    }

    void favoriteRestart(bool reopened) {
        if (reopened) {
            CHECK(hotkeyName(app.openKeys_[0]) == L"Ctrl+Shift+F18");
            CHECK(hotkeyName(app.openKeys_[1]) == L"Ctrl+Shift+F17");
        }
        if (!reopened) {
            Clip note;
            note.pinned = true;
            note.group = L"快捷键";
            note.kind = Kind::Markdown;
            note.title = L"编辑器快捷键";
            note.text = L"| 快捷键 | 操作 |\n|---|---|\n";
            for (int i = 1; i <= 60; ++i)
                note.text += L"| Ctrl+F | 查找 " + std::to_wstring(i) + L" |\n";
            CHECK(app.store_.add(note, makeTextPayload(note.text)));
        }
        CHECK(app.syncNotes(true));
        SendMessageW(window, WM_HOTKEY, app.openKeys_[1].id(), 0);
        if (!reopened) {
            app.folder_ = L"快捷键";
            app.rootOnly_ = false;
            app.rebuildList();
            SendMessageW(app.markdown_, EM_LINESCROLL, 0, 10);
        }
        CHECK(app.favoritesOnly_ && app.folder_ == L"快捷键" && app.current());
        CHECK(app.find(app.current())->title == L"编辑器快捷键" && app.rendered_);
        if (reopened) qa::snapshot(window, shots, L"favorite-reopened");
        const auto first = SendMessageW(app.markdown_, EM_GETFIRSTVISIBLELINE, 0, 0);
        CHECK(first > 0);
        SendMessageW(window, WM_HOTKEY, app.openKeys_[1].id(), 0);
        CHECK(!IsWindowVisible(window));
        SendMessageW(window, WM_HOTKEY, app.openKeys_[1].id(), 0);
        CHECK(IsWindowVisible(window) && first == SendMessageW(app.markdown_, EM_GETFIRSTVISIBLELINE, 0, 0));
        SendMessageW(window, WM_HOTKEY, app.openKeys_[0].id(), 0);
        SendMessageW(window, WM_HOTKEY, app.openKeys_[1].id(), 0);
        CHECK(first == SendMessageW(app.markdown_, EM_GETFIRSTVISIBLELINE, 0, 0));
        SendMessageW(window, WM_CLOSE, 0, 0);
    }

    void groupChecks() {
        command(favoritesId);
        railPointer(app.favorites_);
        const auto tree = app.tree_.window;
        const auto all = TreeView_GetRoot(tree);
        CHECK(all && app.tree_.row(all)->count == 7);
        auto unassigned = TreeView_GetNextSibling(tree, all);
        CHECK(TreeView_SelectItem(tree, unassigned));
        CHECK(app.rootOnly_ && app.visible_.size() == 1 && app.current() == 7);
        const auto filteredTop = app.listBox_.top;
        railPointer(app.list_);
        CHECK(app.listBox_.top == filteredTop);
        command(historyId);
        SendMessageW(window, WM_HOTKEY, favoritesHotkey, 0);
        CHECK(app.rootOnly_ && !app.railOpen_ && app.current() == 7);
        CHECK(!app.activeFilters_.empty() && !IsWindowVisible(tree));
        command(filterSummaryId);
        CHECK(!app.rootOnly_ && app.visible_.size() == 7);
        railPointer(app.favorites_);
        CHECK(IsWindowVisible(tree));
        const auto group = [&](int id, const wchar_t* name) {
            qa::exerciseDialog(window, [&] { command(id); }, [&](HWND form) {
                const auto field = GetDlgItem(form, 303);
                CHECK(field && qa::nameOf(field) == L"分组名称");
                qa::input(field, L"assets");
                SendDlgItemMessageW(form, IDOK, BM_CLICK, 0, 0);
                CHECK(IsWindow(form) && !controlText(GetDlgItem(form, 304)).empty());
                qa::input(field, name);
                CHECK(controlText(GetDlgItem(form, 304)).empty());
                qa::checkBounds(form);
                if (id == childGroupId) {
                    qa::snapshot(form, shots, L"group");
                    MSG enter{field, WM_KEYDOWN, VK_RETURN};
                    CHECK(IsDialogMessageW(form, &enter));
                } else SendDlgItemMessageW(form, IDOK, BM_CLICK, 0, 0);
            });
        };
        group(createGroupId, L"学习");
        CHECK(app.folder_ == L"学习" && app.visible_.empty());
        group(childGroupId, L"笔记");
        CHECK(app.folder_ == L"学习\\笔记");
        group(renameGroupId, L"摘录");
        CHECK(app.folder_ == L"学习\\摘录");
        auto sel = TreeView_GetSelection(tree);
        CHECK(sel && app.tree_.row(sel)->key == app.folder_);
        CHECK(app.tree_.row(TreeView_GetParent(tree, sel))->key == L"学习");
        command(deleteGroupId); // confirmation defaults to "no"
        CHECK(app.folder_ == L"学习\\摘录" && std::filesystem::exists(app.store_.favoritesFolder() / app.folder_));
        CHECK(TreeView_SelectItem(tree, TreeView_GetRoot(tree)));
        app.rebuildList(7);
        const auto drag = [&](HTREEITEM target, bool cancel) {
            RECT source{}, dest{};
            const auto index = SendMessageW(app.list_, LB_GETCARETINDEX, 0, 0);
            CHECK(SendMessageW(app.list_, LB_GETITEMRECT, index, reinterpret_cast<LPARAM>(&source)) != LB_ERR);
            TreeView_EnsureVisible(tree, target);
            CHECK(TreeView_GetItemRect(tree, target, &dest, TRUE));
            POINT pt{dest.left + 4, (dest.top + dest.bottom) / 2};
            MapWindowPoints(tree, window, &pt, 1);
            railPointer(app.list_);
            CHECK(!app.railOpen_);
            SendMessageW(app.list_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(12, source.top + 5));
            CHECK(app.groupDrag_ && !app.groupDrag_->active);
            SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(app.u(24), pt.y));
            CHECK(app.railOpen_ && IsWindowVisible(tree));
            railPointer(app.list_);
            CHECK(app.railOpen_ && app.groupDrag_);
            SendMessageW(window, WM_MOUSEMOVE, MK_LBUTTON, MAKELPARAM(pt.x, pt.y));
            CHECK(app.groupDrag_ && app.groupDrag_->active && app.groupDrag_->hover == target);
            if (cancel) CHECK(key(VK_ESCAPE));
            else SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(pt.x, pt.y));
            CHECK(!app.groupDrag_ && GetCapture() != window);
        };
        drag(sel, true);
        CHECK(app.find(7) && app.find(7)->group.empty());
        drag(sel, false);
        CHECK(app.find(7)->group == L"学习\\摘录" && app.current() == 7);
        drag(TreeView_GetNextSibling(tree, TreeView_GetRoot(tree)), false);
        CHECK(app.find(7)->group.empty() && app.rootOnly_);
        command(historyId);
    }

    void editorChecks() {
        const auto originalSize = app.store_.items().size();
        command(typeFilterId + 3);
        SetWindowTextW(app.search_, L"不匹配");
        CHECK(app.visible_.empty());
        qa::exerciseDialog(window, [&] { command(newMarkdownId); }, [&](HWND form) {
            const auto field = [&](int id) { return GetDlgItem(form, id); };
            const auto click = [&](int id) { SendMessageW(field(id), BM_CLICK, 0, 0); };
            CHECK(field(104) && field(107) && IsWindowVisible(field(108)));
            CHECK(qa::nameOf(field(104)) == L"正文");
            CHECK(qa::nameOf(field(101)) == L"分组");
            CHECK(GetFocus() == field(104));
            click(IDOK);
            CHECK(IsWindow(form) && controlText(field(112)).find(L"正文") != std::wstring::npos);
            qa::input(field(100), L"旅行备忘");
            qa::input(field(101), L"../外部");
            qa::input(field(102), L"海边 步行");
            qa::input(field(103), L"walk");
            qa::input(field(104), L"# 周末散步\r\n\r\n在海边等日落。");
            click(IDOK);
            CHECK(IsWindow(form) && GetFocus() == field(101));
            CHECK(controlText(field(112)).find(L"分组") != std::wstring::npos);
            qa::input(field(101), L"旅行/镰仓");
            auto body = field(104);
            SendMessageW(body, EM_SETSEL, 2, 6);
            click(108);
            CHECK(controlText(body).find(L"**周末散步**") != std::wstring::npos);
            qa::checkBounds(form);
            qa::snapshot(form, shots, L"editor");
            click(107);
            CHECK(!IsWindowVisible(body) && !IsWindowVisible(field(109)) && IsWindowVisible(field(107)));
            qa::checkBounds(form);
            const auto rich = GetFocus();
            CHECK(rich && rich != body && IsWindowVisible(rich));
            CHECK(controlText(rich).find(L"周末散步") != std::wstring::npos);
            CHECK(controlText(rich).find(L"**") == std::wstring::npos);
            RedrawWindow(form, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE | RDW_ALLCHILDREN);
            qa::snapshot(form, shots, L"editor-preview");
            click(107);
            CHECK(IsWindowVisible(body) && GetFocus() == body);
            SetWindowPos(form, nullptr, 0, 0, 518, 425, SWP_NOZORDER | SWP_NOMOVE);
            qa::checkBounds(form);
            qa::snapshot(form, shots, L"editor-compact");
            click(IDOK);
        });
        CHECK(app.store_.items().size() == originalSize + 1);
        const auto id = app.current();
        const auto* saved = app.find(id);
        CHECK(saved && saved->title == L"旅行备忘" && saved->kind == Kind::Markdown && saved->keyword == L"walk");
        CHECK(saved->group == L"旅行\\镰仓" && saved->pinned && saved->text.find(L"**周末散步**") != saved->text.npos);
        const auto note = app.store_.favoriteFile(id);
        const auto old = qa::readFile(note);
        qa::exerciseDialog(window, [&] { command(editId); }, [&](HWND form) {
            auto body = GetDlgItem(form, 104);
            qa::input(body, L"第二次修改");
            qa::writeFile(note, "external change");
            SendDlgItemMessageW(form, IDOK, BM_CLICK, 0, 0);
            CHECK(IsWindow(form) && controlText(body) == L"第二次修改");
            CHECK(controlText(GetDlgItem(form, 112)).find(L"草稿") != std::wstring::npos);
            CHECK(controlText(GetDlgItem(form, 102)) == L"海边 步行");
            CHECK(qa::readFile(note) == "external change");
            qa::snapshot(form, shots, L"conflict");
            qa::writeFile(note, old);
            SendDlgItemMessageW(form, IDOK, BM_CLICK, 0, 0);
        });
        CHECK(app.find(id) && app.find(id)->text == L"第二次修改");
        qa::exerciseDialog(window, [&] { command(editId); }, [&](HWND form) {
            qa::input(GetDlgItem(form, 104), L"未保存的草稿");
            auto close = [&] { SendMessageW(form, WM_CLOSE, 0, 0); };
            qa::exerciseDialog(form, close, [&](HWND prompt) {
                CHECK(GetDlgItem(prompt, IDNO));
                SendMessageW(prompt, WM_COMMAND, IDCANCEL, 0);
            });
            CHECK(IsWindow(form));
            qa::exerciseDialog(form, close, [&](HWND prompt) { SendMessageW(prompt, WM_COMMAND, IDNO, 0); });
            CHECK(!IsWindow(form));
        });
        CHECK(app.find(id) && app.find(id)->text == L"第二次修改");
        qa::confirmation = IDYES;
        command(eraseId);
        qa::confirmation = IDNO;
        CHECK(!app.find(id) && !std::filesystem::exists(note));
        CHECK(app.store_.items().size() == originalSize);
    }

    void markdownChecks() {
        const auto preview = app.markdown_;
        CHECK(preview && app.current() == 2);
        const std::wstring table = L"| 快捷键 | 操作 |\n|:---|:---|\n"
            L"| `Ctrl+F` | **查找** |\n| `Ctrl+E` | 编辑笔记 |\n\n"
            L"正文中保留 {括号} 和 `\\rtf1`。";
        CHECK(renderMarkdown(preview, table, L"\n标签  笔记"));
        const auto text = controlText(preview);
        for (const auto word : {L"快捷键", L"Ctrl+F", L"查找", L"编辑笔记", L"{括号}", L"\\rtf1", L"标签"})
            CHECK(text.find(word) != std::wstring::npos);
        CHECK(text.find(L"**") == std::wstring::npos);
        FINDTEXTEXW chord{{0,-1}, L"Ctrl+F", {}};
        CHECK(SendMessageW(preview, EM_FINDTEXTEXW, FR_DOWN, reinterpret_cast<LPARAM>(&chord)) >= 0);
        SendMessageW(preview, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&chord.chrgText));
        CHARFORMAT2W format{sizeof(format)};
        SendMessageW(preview, EM_GETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&format));
        CHECK(format.crTextColor == brand::blueKeyInk && format.crBackColor == brand::blueKey);
        SendMessageW(preview, EM_SETSEL, 0, 0);
        if (!shots.empty()) qa::snapshot(window, shots, L"table");
        // The display-only keycap padding must not become part of a chord.
        const std::wstring keys = L"| 模式或按键 | 操作说明 |\n|---|---|\n"
            L"| DPI+ / DPI− | 调节 |\n| `Alt + F1` / Ctrl+/ | 查找 |\n";
        CHECK(renderMarkdown(preview, keys));
        auto labels = controlText(preview);
        CHECK(labels.find(L"DPI+ / DPI−") != labels.npos && labels.find(L"Alt + F1 / Ctrl+/") != labels.npos);
        if (!shots.empty()) qa::snapshot(window, shots, L"shortcut-caps");
        std::wstring longText(65535, L'甲');
        longText += L"🌿文字";
        CHECK(renderMarkdown(preview, longText, L""));
        const auto limited = controlText(preview);
        CHECK(limited.find(L"65,536") != std::wstring::npos);
        CHECK(limited.find(L"文字") == std::wstring::npos);
        CHECK(std::none_of(limited.begin(), limited.end(), [](wchar_t c) { return IS_HIGH_SURROGATE(c); }));
        const auto tableStart = [](int columns) {
            std::wstring header = L"|", format = L"|";
            for (int i = 0; i < columns; ++i) { header += L"h|"; format += L"---|"; }
            return header + L"\n" + format + L"\n";
        };
        CHECK(!renderMarkdown(preview, tableStart(64) + L"| 1 |\n", L""));
        auto sparse = tableStart(48);
        for (int i = 0; i < 950; ++i) sparse += L"| |\n";
        // MD4C treats disproportionately sparse tables as paragraphs.
        CHECK(renderMarkdown(preview, sparse, L""));
        CHECK(controlText(preview).find(L"|h|h|") != std::wstring::npos);
        auto dense = tableStart(48);
        for (int i = 0; i < 420; ++i) dense += std::wstring(49, L'|') + L"\n";
        CHECK(!renderMarkdown(preview, dense, L""));
        app.lastPreviewId_ = 0;
        app.preview();
        CHECK(app.rendered_ && controlText(preview).find(L"沿着江之电") != std::wstring::npos);
    }

    void lifecycleChecks() {
        command(historyId);
        app.rebuildList(1);
        waitForContent();
        CHECK(app.image_);
        SendMessageW(window, WM_CLOSE, 0, 0);
        CHECK(!IsWindowVisible(window) && !app.image_ && app.historyViewport_.buffer == nullptr);
        ShowWindow(window, SW_SHOW);
        waitForContent();
        CHECK(app.image_ && IsWindowVisible(window));

        app.updateTask_ = UpdateTask::Check;
        app.updateWork_->release = UpdateRelease{L"1.1.0", {}, {}, 0};
        app.handleUpdateResult();
        CHECK(app.updateTask_ == UpdateTask::Idle && IsWindowVisible(app.upgrade_));
        view(nullptr, 665, 434);
        command(expandId);
        view(nullptr, 665, 434);
        command(expandId);
        app.updateTask_ = UpdateTask::Download;
        app.busy_ = true;
        app.handleUpdateResult();
        CHECK(app.updateTask_ == UpdateTask::Download);
        app.busy_ = false;
        app.handleUpdateResult();
        CHECK(app.updateTask_ == UpdateTask::Idle && IsWindowEnabled(app.upgrade_) && app.feedbackProblem_);
        app.updateTask_ = UpdateTask::Check;
        app.handleUpdateResult();
        CHECK(!IsWindowVisible(app.upgrade_));
        app.status(L"");
        view(nullptr);

        auto size = app.store_.items().size();
        qa::seedClipboard(L"new visible capture");
        app.busy_ = true;
        SendMessageW(window, WM_CLIPBOARDUPDATE, 0, 0);
        app.collectHistory(true);
        CHECK(app.contentDirty_ && app.store_.items().size() == size + 1 && app.visible_.size() == size);
        app.busy_ = false;
        SendMessageW(window, WM_TIMER, notesTimer, 0);
        CHECK(!app.contentDirty_ && app.visible_.size() == size + 1);
        const auto captured = app.visible_.front().id;
        CHECK(app.find(captured) && app.find(captured)->text == L"new visible capture");
        app.bindCurrent(9);
        CHECK(app.store_.shortcut(9) == captured && app.visible_.size() == size + 1);
        command(unbindId + 9);
        CHECK(app.store_.erase(captured));
        app.rebuildCollections();
        app.rebuildList(4);

        ShowWindow(window, SW_HIDE);
        qa::seedClipboard(L"copy then open immediately");
        SendMessageW(window, WM_CLIPBOARDUPDATE, 0, 0);
        SendMessageW(window, WM_HOTKEY, paletteHotkey, 0);
        app.collectHistory(true);
        const auto latest = app.current();
        CHECK(app.find(latest) && app.find(latest)->text == L"copy then open immediately");
        CHECK(app.store_.erase(latest));
        app.rebuildCollections();
        app.rebuildList(4);

        const auto cycle = [&] {
            command(favoritesId);
            app.rebuildList(2);
            railPointer(app.favorites_);
            railPointer(app.list_);
            command(historyId);
            SetWindowTextW(app.search_, L"pm");
            command(closeSearchId);
            app.rebuildList(4);
            app.status(L"");
            qa::pump();
        };
        cycle();
        const auto process = GetCurrentProcess();
        const auto gdi = GetGuiResources(process, GR_GDIOBJECTS), user = GetGuiResources(process, GR_USEROBJECTS);
        DWORD handles = 0, afterHandles = 0;
        CHECK(gdi && user && GetProcessHandleCount(process, &handles));
        for (int i = 0; i < 40; ++i) {
            cycle();
            if (i % 5 == 0) {
                app.fonts();
                qa::exerciseDialog(window, [&] { command(editId); }, [&](HWND form) {
                    CHECK(GetDlgItem(form, 104));
                    SendDlgItemMessageW(form, IDCANCEL, BM_CLICK, 0, 0);
                });
            }
        }
        qa::pump();
        const auto afterGdi = GetGuiResources(process, GR_GDIOBJECTS);
        const auto afterUser = GetGuiResources(process, GR_USEROBJECTS);
        CHECK(GetProcessHandleCount(process, &afterHandles));
        std::printf("40 UI cycles GDI %lu -> %lu, USER %lu -> %lu, handles %lu -> %lu\n",
                    gdi, afterGdi, user, afterUser, handles, afterHandles);
        CHECK(afterGdi <= gdi + 4 && afterUser <= user + 4 && afterHandles <= handles + 8);
    }

    void run() {
        app.previous_ = {};
        ShowWindow(window, SW_SHOWNORMAL);
        CHECK(IsWindowVisible(window) && !app.listen_ && !app.tray_.hWnd);
        appIconChecks();
        view(L"initial");
        seed();
        waitForContent();
        CHECK(app.image_ && app.visible_.size() == 10);
        view(L"history");
        sunnyBayChecks();
        CHECK(qa::nameOf(app.history_) == L"历史，当前视图");
        SendMessageW(app.favorites_, BM_CLICK, 0, 0);
        CHECK(app.visible_.size() == 7 && !IsWindowVisible(app.tree_.window));
        railPointer(app.favorites_);
        CHECK(IsWindowVisible(app.tree_.window));
        app.rebuildList(2);
        view(L"favorites");
        markdownChecks();
        CHECK(qa::nameOf(app.favorites_) == L"收藏，当前视图");
        CHECK(qa::nameOf(app.markdown_) == L"Markdown 预览");
        view(L"compact", 665, 434);
        view(nullptr, 665, 434, 120);
        view(nullptr, 665, 434, 144);
        view(nullptr, 665, 434, 192);
        view(nullptr, 1156, 704);
        railPointer(app.list_);
        view(L"folded");
        command(historyId);
        SendMessageW(app.findButton_, BM_CLICK, 0, 0);
        CHECK(app.searching_ && GetFocus() == app.search_);
        SetWindowTextW(app.search_, L"没有结果");
        CHECK(app.visible_.empty() && !IsWindowEnabled(app.paste_));
        view(L"empty");
        SendMessageW(app.clearSearch_, BM_CLICK, 0, 0);
        app.rebuildList(4);
        view(L"text");
        CHECK(qa::nameOf(app.search_) == L"搜索剪贴板");
        CHECK(qa::nameOf(app.body_) == L"正文预览");
        CHECK(qa::nameOf(app.list_) == L"剪贴记录");
        CHECK(qa::nameOf(app.copy_) == L"复制");
        view(nullptr, 1440, 900);
        view(nullptr, 960, 540, 120);
        view(L"scaled", 788, 490, 144);
        view(nullptr, 680, 442, 192);
        view(nullptr, 665, 434, 192);
        view(nullptr);
        interactionChecks();
        favoriteHotkeyChecks();
        groupChecks();
        editorChecks();
        longSearchChecks();
        lifecycleChecks();
        hotkeySettingsChecks();
    }
};
}
}

namespace qa {
void uiTests(const fs::path& root, const fs::path& snapshots) {
    checkDuskIcons();
    const auto instance = GetModuleHandleW(nullptr);
    {
        clipnest::App app(root / L"capture");
        CHECK(app.open());
        const auto window = app.create(instance);
        CHECK(window != nullptr);
        clipnest::AppTests{app, snapshots, window}.captureStreamChecks();
        DestroyWindow(window);
        CHECK(UnregisterClassW(clipnest::windowClass, instance));
        pump();
    }
    {
        clipnest::App app(root / L"watch");
        CHECK(app.open());
        const auto window = app.create(instance);
        CHECK(window != nullptr);
        clipnest::AppTests{app, snapshots, window}.liveFolderChecks();
        clipnest::AppTests{app, snapshots, window}.pagedNoteChecks();
        DestroyWindow(window);
        CHECK(UnregisterClassW(clipnest::windowClass, instance));
        pump();
    }
    {
        clipnest::App app(root / L"selection");
        CHECK(app.open());
        const auto window = app.create(instance);
        CHECK(window);
        clipnest::AppTests favorites{app, snapshots, window};
        favorites.selectionPaintChecks();
        favorites.groupScrollChecks();
        DestroyWindow(window);
        CHECK(UnregisterClassW(clipnest::windowClass, instance));
        pump();
    }
    for (const bool reopened : {false, true}) {
        clipnest::App app(root / L"ui");
        CHECK(app.open());
        HWND window = app.create(instance);
        CHECK(window != nullptr);
        clipnest::AppTests checksForWindow{app, snapshots, window};
        if (!reopened) checksForWindow.run();
        checksForWindow.favoriteRestart(reopened);
        DestroyWindow(window);
        CHECK(UnregisterClassW(clipnest::windowClass, instance));
        pump();
    }
}
}

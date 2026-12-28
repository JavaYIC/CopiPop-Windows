// Optional benchmark. Only the disposable fixture exceeds production record limits.
// The isolated window never starts clipboard monitoring, hotkeys, tray or updates.
#include "test_support.h"
#include "../src/main.cpp"
#include <psapi.h>
#include <winsqlite/winsqlite3.h>
#include <chrono>
#include <cstring>

namespace clipnest {
namespace {
using Clock = std::chrono::steady_clock;
static double ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

static void seedDatabase(const std::filesystem::path& path, int count, int chars) {
    { Store db(path); CHECK(db.open()); }
    sqlite3* raw = nullptr;
    CHECK(sqlite3_open_v2((path / L"clipnest.sqlite3").u8string().c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    CHECK(sqlite3_exec(raw, "BEGIN", nullptr, nullptr, nullptr) == SQLITE_OK);
    std::wstring body(chars, L'测');
    body.replace(body.size() - 3, 3, L"示例字");
    const auto part = makeTextPayload(body);
    const auto bytes = static_cast<uint32_t>(part[0].bytes.size());
    std::vector<unsigned char> payload(6 + bytes);
    payload[0] = 1;
    std::memcpy(payload.data() + 2, &bytes, 4);
    std::memcpy(payload.data() + 6, part[0].bytes.data(), bytes);
    sqlite3_stmt* stmt = nullptr;
    CHECK(sqlite3_prepare_v2(raw, "INSERT INTO clips(copied,kind,pinned,title,preview,source,group_name,tags,keyword,payload)"
        " VALUES(?1,0,0,'Title '||?1,?2,'Demo','','',CASE WHEN ?1>300 THEN 'saved' ELSE '' END,?3)",
        -1, &stmt, nullptr) == SQLITE_OK);
    CHECK(sqlite3_bind_text16(stmt, 2, body.data(), -1, SQLITE_STATIC) == SQLITE_OK);
    CHECK(sqlite3_bind_blob(stmt, 3, payload.data(), static_cast<int>(payload.size()), SQLITE_STATIC) == SQLITE_OK);
    for (int i = 1; i <= count; ++i) {
        CHECK(sqlite3_bind_int(stmt, 1, i) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_DONE);
        CHECK(sqlite3_reset(stmt) == SQLITE_OK);
    }
    CHECK(sqlite3_finalize(stmt) == SQLITE_OK && sqlite3_exec(raw, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    CHECK(sqlite3_close(raw) == SQLITE_OK);
}

struct AppTests {
    static void measure(int count, int chars) {
        qa::TempDir data;
        seedDatabase(data.root, count, chars);
        const auto begin = Clock::now();
        App app(data.root);
        CHECK(app.open());
        auto window = app.create(GetModuleHandleW(nullptr));
        CHECK(window && app.visible_.size() == static_cast<size_t>(count));
        const auto open = ms(begin);
        PROCESS_MEMORY_COUNTERS_EX mem{};
        CHECK(GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem), sizeof mem));
        std::vector<double> writes, ui;
        for (int i = 0; i < 17; ++i) {
            Clip item;
            item.title = L"Example " + std::to_wstring(i);
            item.text = item.title;
            item.copied = 100000 + i;
            const auto start = Clock::now();
            if (count <= 1200) CHECK(app.store_.capture(item, makeTextPayload(item.text)));
            if (i) writes.push_back(ms(start));
            const auto draw = Clock::now();
            app.refreshLibrary();
            if (i) ui.push_back(ms(draw));
            CHECK(app.visible_.size() == static_cast<size_t>(count));
        }
        std::sort(writes.begin(), writes.end());
        std::sort(ui.begin(), ui.end());
        const auto start = Clock::now();
        for (int i = 0; i < 300; ++i) {
            const auto delta = i % 2 ? -480 : 480;
            app.scrollHistory(MAKEWPARAM(0, delta));
        }
        const auto wheels = ms(start);
        const auto search = Clock::now();
        SetWindowTextW(app.search_, L"Title 7777");
        const auto initial = ms(search);
#if __has_include("../src/content_jobs.h")
        while (app.longSearch_.pending() && ms(search) < 15000) {
            if (app.longSearch_.collect()) app.rebuildList();
            else Sleep(1);
        }
        CHECK(!app.longSearch_.pending() && (chars <= 384 || app.longSearch_.complete()));
#endif
        CHECK(app.visible_.size() == (count == 10000 ? 1u : 0u));
        std::printf("n=%d chars=%d open=%.2fms private=%.1fMiB working=%.1fMiB write50=%.2fms list50=%.2fms"
            " wheel300=%.2fms filterUI=%.2fms filterAll=%.2fms\n", count, chars, open, mem.PrivateUsage / 1048576.0,
            mem.WorkingSetSize / 1048576.0, writes[8], ui[8], wheels, initial, ms(search));
        SetWindowTextW(app.search_, L"");
        CHECK(app.syncNotes(true));
        app.watchNotes();
        std::vector<double> reopen, frames;
        for (int i = 0; i < 11; ++i) {
            ShowWindow(window, SW_HIDE);
            const auto beginOpen = Clock::now();
            SendMessageW(window, WM_HOTKEY, app.openKeys_[0].id(), 0);
            RedrawWindow(window, nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
            const auto elapsed = ms(beginOpen);
            CHECK(IsWindowVisible(window) && app.visible_.size() == static_cast<size_t>(count));
            if (i) reopen.push_back(elapsed);
        }
        for (int i = 0; i < 101; ++i) {
            const auto frame = Clock::now();
            SendMessageW(app.list_, WM_MOUSEWHEEL, MAKEWPARAM(0, i % 40 < 20 ? -480 : 480), 0);
            RedrawWindow(app.list_, nullptr, nullptr, RDW_UPDATENOW | RDW_INVALIDATE);
            GdiFlush();
            if (i) frames.push_back(ms(frame));
        }
        std::sort(reopen.begin(), reopen.end());
        std::sort(frames.begin(), frames.end());
        std::printf("n=%d hotkey50=%.2fms scrollPaint50=%.2fms scrollPaint95=%.2fms\n",
            count, reopen[5], frames[49], frames[94]);
        DestroyWindow(window);
    }
};
} // namespace
} // namespace clipnest

int wmain(int argc, wchar_t** argv) try {
    if (argc != 3) return 2;
    const int n = _wtoi(argv[1]), length = _wtoi(argv[2]);
    if ((n != 300 && n != 1200 && n != 10000) || length < 10 || length > (n == 10000 ? 512 : 16384)) return 2;
    const auto name = L"CopiPop-benchmark-" + std::to_wstring(GetCurrentProcessId());
    auto desktop = CreateDesktopW(name.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    CHECK(desktop && SetThreadDesktop(desktop));
    INITCOMMONCONTROLSEX controls{sizeof controls, ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    CHECK(InitCommonControlsEx(&controls) && SUCCEEDED(OleInitialize(nullptr)));
    clipnest::AppTests::measure(n, length);
    OleUninitialize();
    return 0;
} catch (...) { return 1; }

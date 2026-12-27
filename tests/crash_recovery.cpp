#include "test_support.h"
#include "../src/store.h"
#include "../src/favorites.h"
#include "../src/clipboard.h"
#include <winsqlite/winsqlite3.h>

using namespace qa;
using namespace clipnest;

static int interrupt(const fs::path& root, bool committed) {
    if (root.filename().wstring().find(L"CopiPop-test-") != 0 ||
        !fs::is_regular_file(root / L"crash-fixture-only")) return 3;
    sqlite3* db = nullptr;
    CHECK(sqlite3_open_v2((root / L"clipnest.sqlite3").u8string().c_str(), &db, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    CHECK(sqlite3_exec(db, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK);
    const auto folder = root / L"Favorites";
    NoteChanges files(folder, db);
    Clip n;
    n.kind = Kind::Markdown;
    const auto body = makeTextPayload(L"before");
    CHECK(files.remove(folder / L"removed.md", n, body));
    CHECK(files.update(folder / L"changed.md", L"before", L"after"));
    CHECK(files.rename(folder / L"first.md", folder / L"second.md"));
    CHECK(files.create(folder / L"new.md", n, body));
    if (committed) CHECK(sqlite3_exec(db, "COMMIT", nullptr, nullptr, nullptr) == SQLITE_OK);
    ExitProcess(42); // bypass both NoteChanges and SQLite destructors
}

static void checkCrash(bool committed, bool external) {
    TempDir data;
    const auto root = data.root;
    writeFile(root / L"crash-fixture-only", "test");
    { Store db(root); CHECK(db.open()); }
    const auto folder = root / L"Favorites";
    CHECK(fs::create_directory(folder));
    for (const auto name : {L"removed.md", L"changed.md", L"first.md"}) writeFile(folder / name, "before");
    const auto exe = fs::absolute(L"build/crash-tests.exe");
    std::wstring command = L"\"" + exe.wstring() + L"\" \"" + root.wstring() + (committed ? L"\" saved" : L"\" pending");
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    CHECK(CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, nullptr, &startup, &child));
    CloseHandle(child.hThread);
    CHECK(WaitForSingleObject(child.hProcess, 15000) == WAIT_OBJECT_0);
    DWORD rc = 0;
    CHECK(GetExitCodeProcess(child.hProcess, &rc) && rc == 42);
    CloseHandle(child.hProcess);
    CHECK(!fs::exists(folder / L"removed.md") && fs::exists(folder / L"new.md"));
    if (external) writeFile(folder / L"changed.md", "unrelated change");
    for (int pass = 0; pass < 2; ++pass) {
        Store db(root);
        CHECK(db.open() && !db.recoveryPending());
        CHECK(db.recoveryConflict() == (external && pass == 0));
        CHECK(fs::exists(folder / L"removed.md") != committed);
        CHECK(fs::exists(folder / L"first.md") != committed);
        CHECK(fs::exists(folder / L"second.md") == committed);
        CHECK(fs::exists(folder / L"new.md") == committed);
        CHECK(readFile(folder / L"changed.md") == (external ? "unrelated change" : committed ? "after" : "before"));
        size_t backups = 0;
        for (const auto& entry : fs::directory_iterator(folder)) {
            if (entry.path().extension() == L".tmp") {
                CHECK(readFile(entry.path()) == "before");
                ++backups;
            }
        }
        CHECK(backups == (external ? 1u : 0u));
    }
}

int wmain(int argc, wchar_t** argv) try {
    if (argc == 3) return interrupt(argv[1], std::wstring(argv[2]) == L"saved");
    checkCrash(false, false);
    checkCrash(true, false);
    checkCrash(false, true);
    std::printf("PASS %d crash recovery checks\n", checks);
    return 0;
} catch (...) { return 1; }

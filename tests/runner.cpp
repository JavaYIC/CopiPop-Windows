#include "test_support.h"
#include <commctrl.h>
#include <ole2.h>

// The test desktop is never switched into view. Tests have real keyboard
// focus and ordinary Win32 message loops without interacting with other apps.
int wmain(int argc, wchar_t** argv) {
    bool live = false;
    qa::fs::path snapshots;
    for (int i = 1; i < argc; ++i) {
        const std::wstring_view arg(argv[i]);
        if (arg == L"--live") live = true;
        else if (arg == L"--snapshots" && i + 1 < argc) snapshots = argv[++i];
        else return 2;
    }
    const auto desktopName = L"CopiPop-Test-" + std::to_wstring(GetCurrentProcessId());
    const auto desktop = CreateDesktopW(desktopName.c_str(), nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    if (!desktop || !SetThreadDesktop(desktop)) {
        std::fprintf(stderr, "Cannot isolate native UI tests (error %lu).\n", GetLastError());
        return 2;
    }
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES};
    if (!InitCommonControlsEx(&controls) || FAILED(OleInitialize(nullptr))) return 2;
    int result = 0;
    try {
        qa::TempDir data;
        if (!snapshots.empty()) qa::fs::create_directories(snapshots);
        const auto run = [](const char* name, const auto& test) {
            const auto start = qa::checks;
            test();
            std::printf("PASS %d %s checks\n", qa::checks - start, name);
            std::fflush(stdout);
        };
        run("storage", [&] { qa::storageTests(data.root); });
        run("clipboard", qa::clipboardTests);
        run("update", [&] { qa::updateTests(data.root, live); });
        run("Win32 UI", [&] { qa::uiTests(data.root, snapshots); });
        std::printf("PASS %d checks in isolated environment\n", qa::checks);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        result = 1;
    }
    qa::resetClipboard();
    OleUninitialize();
    return result;
}

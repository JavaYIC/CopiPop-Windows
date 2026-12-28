// Only these two synthetic binaries are launched by update tests. No network,
// production executable, data path, tray icon, hotkeys or clipboard access.
#include <windows.h>
#include <filesystem>
#include <fstream>
#include <string_view>

static bool notified = false;
static int notification(HWND, const wchar_t*, const wchar_t*, UINT flags) {
    notified = (flags & MB_ICONMASK) == MB_ICONINFORMATION;
    return IDOK;
}

// Only synthetic fixtures are built on CI. No signing key is available to them.
// The real pinned key and signature are exercised separately in update_checks.
#include "../src/update_install.h"
#define verifyUpdateSignature(release) ((release).signature == L"synthetic")
#define MessageBoxW notification
#include "../src/update_install.cpp"
#undef MessageBoxW
#undef verifyUpdateSignature

int WINAPI wWinMain(_In_ HINSTANCE, _In_opt_ HINSTANCE, _In_ PWSTR args, _In_ int) {
    namespace fs = std::filesystem;
    using namespace clipnest;
    const auto self = processImage(GetCurrentProcess());
    auto root = self.parent_path();
    if (self.filename() == helperName || self.filename() == candidateName) root = root.parent_path();
    if (root.parent_path().filename().native().find(L"CopiPop-test-") != 0 ||
        root.filename().native().find(L"install-") != 0 ||
        !fs::is_regular_file(root / L"fixture-only.txt")) return 11;
    if (const auto result = handleUpdateCommand()) return *result;
    const std::wstring_view command(args);
    if (command.find(cleanupArgument) != 0) {
        if (!validDigest(command)) return 12;
        const auto next = root / L"new.exe";
        const UpdateRelease release{L"0.0.2", {}, std::wstring(command), fs::file_size(next), L"synthetic"};
        return launchUpdateInstaller(next, release) ? 0 : 13;
    }
    const auto version = copipopVersion(self);
    if (!version) return 14;
    if ((*version)[2] == 2 && root.filename() == L"install-rollback")
        return 15; // Simulate a failed startup before the helper commits the new EXE.
    if ((*version)[2]==2) {
        if (!awaitingUpdateStartup()) return 18;
        if (root.filename()==L"install-no-confirm") return 0;
        confirmUpdateStartup();
        if (root.filename()==L"install-delayed") { Sleep(1900); return 19; }
    }
    const bool restored = command.find(rollbackArgument) != command.npos;
    if (restored != notified || (*version)[2] != (restored ? 1u : 2u)) return 16;
    for (int i = 0; i < 1000; ++i) {
        bool cleaned = true;
        for (const auto& entry : fs::directory_iterator(root))
            if (entry.path().filename().native().find(stagePrefix) == 0) cleaned = false;
        if (cleaned) {
            std::ofstream(root / L"ready.tmp") << (restored ? "restored" : "updated");
            fs::rename(root / L"ready.tmp", root / L"result.txt");
            return 0;
        }
        Sleep(25);
    }
    return 17;
}

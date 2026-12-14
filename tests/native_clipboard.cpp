#include "test_support.h"
#include "../src/clipboard.h"
#include <string_view>

// A Windows desktop alone still shares its window station's clipboard. Run
// this test in its own process, with a newly created noninteractive station.
// Fail closed before any clipboard API if isolation cannot be confirmed.
static bool isolated() {
    // CWF_CREATE_ONLY rejects pre-existing stations. Without permission
    // to supply a name, ask Windows for a new system-named station.
    wchar_t original[256]{}, expected[256]{};
    DWORD bytes{};
    if (!GetUserObjectInformationW(GetProcessWindowStation(), UOI_NAME, original, sizeof original, &bytes))
        return false;
    const auto failure = [](const char* operation) {
        const auto error = GetLastError();
        std::fprintf(stderr, "%s failed with %lu\n", operation, error);
        return false;
    };
    const auto name = L"CopiPop-Clipboard-Test-" + std::to_wstring(GetCurrentProcessId()) +
                      L"-" + std::to_wstring(GetTickCount64());
    constexpr DWORD access = WINSTA_CREATEDESKTOP | WINSTA_READATTRIBUTES | WINSTA_ENUMDESKTOPS |
                             WINSTA_ACCESSGLOBALATOMS | WINSTA_ACCESSCLIPBOARD | WINSTA_ENUMERATE;
    auto station = CreateWindowStationW(name.c_str(), CWF_CREATE_ONLY, access, nullptr);
    if (!station && GetLastError() == ERROR_ACCESS_DENIED)
        station = CreateWindowStationW(nullptr, CWF_CREATE_ONLY, access, nullptr);
    if (!station) return failure("CreateWindowStation");
    if (!GetUserObjectInformationW(station, UOI_NAME, expected, sizeof expected, &bytes) ||
        !expected[0] || !_wcsicmp(original, expected) || !_wcsicmp(expected, L"WinSta0")) return false;
    if (!SetProcessWindowStation(station)) return failure("SetProcessWindowStation");
    const auto desktop = CreateDesktopW(L"Test", nullptr, nullptr, 0,
        DESKTOP_CREATEWINDOW | DESKTOP_CREATEMENU | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    if (!desktop) return failure("CreateDesktop");
    if (!SetThreadDesktop(desktop)) return failure("SetThreadDesktop");
    const auto current = GetProcessWindowStation();
    USEROBJECTFLAGS flags{};
    wchar_t actual[256]{};
    if (!current || !GetUserObjectInformationW(current, UOI_FLAGS, &flags, sizeof flags, &bytes))
        return failure("UOI_FLAGS");
    if (!GetUserObjectInformationW(current, UOI_NAME, actual, sizeof actual, &bytes))
        return failure("UOI_NAME");
    return !(flags.dwFlags & WSF_VISIBLE) && std::wstring_view(expected) == actual;
}

static bool received(HWND window) {
    const auto end = GetTickCount64() + 1000;
    MSG msg{};
    while (GetTickCount64() < end) {
        if (PeekMessageW(&msg, window, WM_CLIPBOARDUPDATE, WM_CLIPBOARDUPDATE, PM_REMOVE)) return true;
        MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_POSTMESSAGE, MWMO_INPUTAVAILABLE);
    }
    return false;
}

static void run() {
    using namespace clipnest;
    auto edit = [](const wchar_t* label) {
        return CreateWindowExW(0, L"EDIT", label, WS_POPUP | ES_MULTILINE, 0, 0, 300, 200,
                               nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    };
    const std::wstring sample = L"CopiPop 原生测试 🌱\r\n第二行";
    const auto source = edit(sample.c_str()), destination = edit(L"");
    CHECK(source && destination && AddClipboardFormatListener(destination));
    SendMessageW(source, EM_SETSEL, 0, -1);
    SendMessageW(source, WM_COPY, 0, 0);
    CHECK(received(destination));
    Clip item;
    Payload data;
    CHECK(readClipboard(destination, item, data) == CaptureResult::Captured);
    CHECK(item.text == sample && plainText(data) == sample);
    const auto sequence = GetClipboardSequenceNumber();
    CHECK(sequence != 0);
    CHECK(writeClipboard(source, makeTextPayload(L"更新的文字")));
    CHECK(!writeClipboard(source, data, sequence));
    CHECK(readClipboard(destination, item, data) == CaptureResult::Ignored);
    CHECK(readClipboard(destination, item, data, true) == CaptureResult::Captured);
    CHECK(item.text == L"更新的文字");
    CHECK(writeClipboard(source, makeTextPayload(sample)));
    SendMessageW(destination, WM_PASTE, 0, 0);
    wchar_t pasted[128]{};
    CHECK(GetWindowTextW(destination, pasted, 128) > 0 && pasted == sample);

    // Manual slot capture must respect the source's history exclusion too.
    const auto marker = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    CHECK(marker && OpenClipboard(source));
    const auto excluded = GlobalAlloc(GHND, sizeof(DWORD));
    CHECK(excluded && SetClipboardData(marker, excluded));
    CHECK(CloseClipboard());
    CHECK(readClipboard(destination, item, data, true) == CaptureResult::Excluded);
    CHECK(RemoveClipboardFormatListener(destination));
    CHECK(DestroyWindow(source) && DestroyWindow(destination));
}

int wmain() {
    if (!isolated()) {
        std::fprintf(stderr, "Could not confirm private window station, no clipboard access.\n");
        return 2;
    }
    try {
        run();
        std::printf("PASS %d private Win32 clipboard checks\n", qa::checks);
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL %s\n", error.what());
        return 1;
    }
}

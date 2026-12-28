// Exercise the real serializer, format negotiation and privacy decisions with
// an in-memory implementation of the OS clipboard. Never open the user's clipboard.
#include "test_support.h"
#include "../src/clipboard.h"
#include <map>
#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

namespace qa {
static std::map<UINT, HGLOBAL> memory;
static bool open = false;
bool clipboardBusy = false;
DWORD sequence = 1;
static unsigned contentRequests = 0;
static HWND foreground{};
static int heldKey = 0;
static UINT inputLimit = 4;
static std::vector<INPUT> injected;
static SHORT held(int key) { return key == heldKey ? static_cast<SHORT>(0x8000) : 0; }
static UINT send(UINT count, INPUT* events, int) {
    const auto sent = (std::min)(count, inputLimit);
    injected.insert(injected.end(), events, events + sent);
    return sent;
}
static HWND openedBy{}, ownedBy{};
static bool contested = false;
static UINT rejectFormat = 0;
static BOOL begin(HWND owner) {
    if (clipboardBusy || open) return FALSE;
    openedBy = owner;
    return open = true;
}
static BOOL end() { open = false; return TRUE; }
static BOOL clear() {
    ownedBy = openedBy;
    for (const auto& item : memory) GlobalFree(item.second);
    memory.clear();
    ++sequence;
    return TRUE;
}
static HANDLE put(UINT type, HANDLE data) {
    if (!type || !data || type == rejectFormat) return nullptr;
    if (memory.count(type)) GlobalFree(memory[type]);
    memory[type] = static_cast<HGLOBAL>(data);
    ++sequence;
    return data;
}
static BOOL available(UINT type) { return memory.count(type) != 0; }
static HANDLE get(UINT type) {
    if (type == CF_UNICODETEXT) ++contentRequests;
    return available(type) ? memory[type] : nullptr;
}
}
#define OpenClipboard qa::begin
#define CloseClipboard qa::end
#define GetClipboardOwner() (qa::contested ? nullptr : qa::ownedBy)
#define GetClipboardData qa::get
#define SetClipboardData qa::put
#define EmptyClipboard qa::clear
#define IsClipboardFormatAvailable qa::available
#define GetClipboardSequenceNumber() qa::sequence
#define GetForegroundWindow() qa::foreground
#define GetAsyncKeyState qa::held
#define SendInput qa::send
#include "../src/clipboard.cpp"
#undef SendInput
#undef GetAsyncKeyState
#undef GetForegroundWindow
#undef OpenClipboard
#undef CloseClipboard
#undef GetClipboardOwner
#undef GetClipboardData
#undef SetClipboardData
#undef EmptyClipboard
#undef IsClipboardFormatAvailable
#undef GetClipboardSequenceNumber

namespace qa {
using namespace clipnest;

void seedClipboard(std::wstring_view text) {
    clear();
    const auto data = makeTextPayload(text);
    CHECK(!data.empty());
    CHECK(put(CF_UNICODETEXT, makeGlobal(data[0].bytes.data(), data[0].bytes.size())));
}

std::wstring copiedText() {
    auto handle = static_cast<HGLOBAL>(get(CF_UNICODETEXT));
    if (!handle) return {};
    const auto value = static_cast<const wchar_t*>(GlobalLock(handle));
    const std::wstring result = value ? value : L"";
    if (value) GlobalUnlock(handle);
    return result;
}

void resetClipboard() { clear(); clipboardBusy = false; }

void clipboardTests() {
    Clip clip;
    Payload payload;
    auto owner = GetDesktopWindow();
    const auto capture = [&](bool force = false) { return readClipboard(owner, clip, payload, force); };
    seedClipboard(L"模拟数据");
    DWORD flag = 0;
    CHECK(put(formats().excluded, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Excluded && capture(true) == CaptureResult::Excluded);
    CHECK(contentRequests == 0 && payload.empty());
    seedClipboard(L"blocked");
    PrivacyPolicy blocked;
    blocked.excluded = L"Test.exe";
    ownedBy = nullptr;
    CHECK(readClipboard(owner,clip,payload,true,nullptr,&blocked)==CaptureResult::Excluded);
    ownedBy = CreateWindowExW(0,L"STATIC",L"",0,0,0,1,1,HWND_MESSAGE,nullptr,nullptr,nullptr);
    CHECK(ownedBy);
    blocked.excluded = L"QUALITY-TESTS.EXE";
    CHECK(readClipboard(owner,clip,payload,true,nullptr,&blocked)==CaptureResult::Excluded);
    CHECK(contentRequests==0);
    DestroyWindow(ownedBy);
    ownedBy = nullptr;
    blocked.excluded.clear();
    blocked.pausedUntil = std::time(nullptr)+60;
    CHECK(readClipboard(owner,clip,payload,false,nullptr,&blocked)==CaptureResult::Excluded);
    CHECK(contentRequests==0 && payload.empty());
    seedClipboard(L"不留历史");
    CHECK(put(formats().history, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Excluded && contentRequests == 0);
    flag = 1;
    CHECK(put(formats().history, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Captured && clip.kind == Kind::Text);
    CHECK(plainText(payload) == L"不留历史" && contentRequests == 1);
    seedClipboard(L"local only");
    flag = 0;
    CHECK(put(formats().cloud, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Captured && payload.size() == 2 && payload.back().format == Format::NoCloud);
    auto converted = makeTextPayload(L"converted");
    preservePrivacy(payload, converted);
    CHECK(writeClipboard(owner, converted) && denies(formats().cloud));
    CHECK(capture(true) == CaptureResult::Captured && plainText(payload) == L"converted");
    restrictClipboard(converted);
    CHECK(writeClipboard(owner, converted) && capture(true) == CaptureResult::Excluded);
    rejectFormat = formats().cloud;
    CHECK(!writeClipboard(owner, converted) && !available(CF_UNICODETEXT));
    rejectFormat = 0;
    const auto checkKind = [&](std::wstring_view body, Kind kind) {
        seedClipboard(body);
        CHECK(capture() == CaptureResult::Captured && clip.kind == kind && plainText(payload) == body);
    };
    checkKind(L"你好 🌱\r\n第二行", Kind::Text);
    checkKind(L"#abc123", Kind::Color);
    checkKind(L"abc@example.org", Kind::Email);
    checkKind(L"https://example.org/", Kind::Link);
    checkKind(L"word@example", Kind::Text);
    const char html[] = "<b>text</b>";
    const char rtf[] = "{\\rtf1 text}";
    CHECK(put(formats().html, makeGlobal(html, sizeof html)));
    CHECK(put(formats().rtf, makeGlobal(rtf, sizeof rtf)));
    CHECK(capture() == CaptureResult::Captured && clip.kind == Kind::RichText && payload.size() == 3);
    CHECK(writeClipboard(owner, payload));
    CHECK(capture() == CaptureResult::Ignored);
    CHECK(capture(true) == CaptureResult::Captured && payload.size() == 3 && plainText(payload) == L"word@example");
    clipboardBusy = true;
    CHECK(capture() == CaptureResult::Busy && !writeClipboard(owner, makeTextPayload(L"busy")));
    clipboardBusy = false;
    CHECK(copiedText() == L"word@example");
    const auto other = makeTextPayload(L"重复格式");
    CHECK(!writeClipboard(owner, {other.front(), other.front()}));
    CHECK(!writeClipboard(owner, other, sequence + 1));
    CHECK(!writeClipboard(owner, {{Format::Unicode, {65,0}}}));
    CHECK(!writeClipboard(owner, {{Format::Unicode, {0,0xD8,0,0}}}));
    CHECK(!writeClipboard(owner, {{Format::Unicode, {0,0,65,0,0,0}}}));
    CHECK(!writeClipboard(owner, {{Format::Rtf, {'{','}'}}}));
    CHECK(!writeClipboard(owner, {{Format::Png, {0,1,2}}}));
    CHECK(!writeClipboard(owner, {{Format::Dib, {0,1,2}}}));
    CHECK(!writeClipboard(owner, {{Format::Files, {0,1,2}}}));
    CHECK(copiedText() == L"word@example");
    checkKind(std::wstring(16383, L'中') + L"📌测试", Kind::Text);
    CHECK(clip.text.size() == 16383 && !IS_HIGH_SURROGATE(clip.text.back()));
    CHECK(writeClipboard(owner, payload) && copiedText().size() == 16387);
    DWORD written = 0;
    clipboardBusy = true;
    CHECK(writeClipboardChecked(owner, other, sequence, written) == ClipboardWrite::Busy && !written);
    clipboardBusy = false;
    CHECK(writeClipboardChecked(owner, other, sequence + 1, written) == ClipboardWrite::Changed);
    CHECK(writeClipboardChecked(owner, {}, sequence, written) == ClipboardWrite::Invalid);
    CHECK(writeClipboardChecked(owner, other, sequence, written) == ClipboardWrite::Written && written == sequence);
    contested = true;
    CHECK(writeClipboardChecked(owner, other, sequence, written) == ClipboardWrite::Changed);
    contested = false;
    rejectFormat = CF_UNICODETEXT;
    CHECK(writeClipboardChecked(owner, other, sequence, written) == ClipboardWrite::Failed);
    rejectFormat = 0;
    CHECK(checkOutput(makeTextPayload(L"")) == OutputIssue::Empty);
    CHECK(checkOutput(makeTextPayload(L"  ")) == OutputIssue::None);
    const auto names = std::filesystem::current_path().wstring() + L'\0' +
                       (std::filesystem::current_path() / L"not-a-real-file-qa.zzz").wstring() + L'\0';
    DROPFILES drop{};
    drop.pFiles = sizeof drop;
    drop.fWide = TRUE;
    Part list{Format::Files, std::vector<uint8_t>(sizeof drop + (names.size() + 1) * sizeof(wchar_t))};
    std::memcpy(list.bytes.data(), &drop, sizeof drop);
    std::memcpy(list.bytes.data() + sizeof drop, names.c_str(), (names.size() + 1) * sizeof(wchar_t));
    CHECK(checkOutput({list}) == OutputIssue::MissingFile);
    CHECK(checkOutput(makeTextPayload(plainText({list}))) == OutputIssue::None);
    CHECK(checkOutput({{Format::Files, {0,0}}}) == OutputIssue::Unsupported);
    CHECK(!sendPaste(owner, sequence) && injected.empty());
    foreground = owner;
    CHECK(!sendPaste(owner, sequence + 1) && !sendPaste(owner, 0) && injected.empty());
    heldKey = VK_MENU;
    CHECK(!sendPaste(owner, sequence) && injected.empty());
    heldKey = 0;
    CHECK(sendPaste(owner, sequence) && injected.size() == 4);
    CHECK(injected.front().ki.wVk == VK_CONTROL && injected[1].ki.wVk == 'V' &&
          injected[2].ki.dwFlags == KEYEVENTF_KEYUP && injected.back().ki.wVk == VK_CONTROL);
    injected.clear();
    inputLimit = 2;
    CHECK(!sendPaste(owner, sequence) && injected.size() == 4);
    CHECK(injected[2].ki.wVk == 'V' && injected[2].ki.dwFlags == KEYEVENTF_KEYUP &&
          injected.back().ki.wVk == VK_CONTROL && injected.back().ki.dwFlags == KEYEVENTF_KEYUP);
    injected.clear();
    heldKey = VK_CONTROL;
    inputLimit = 1;
    CHECK(!sendPaste(owner, sequence) && injected.size() == 2);
    CHECK(injected[0].ki.wVk == 'V' && injected[1].ki.wVk == 'V' && injected[1].ki.dwFlags == KEYEVENTF_KEYUP);
    heldKey = 0;
    foreground = nullptr;
    clear();
}
} // namespace qa

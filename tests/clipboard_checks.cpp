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
static BOOL begin(HWND) { return !clipboardBusy && !open && (open = true); }
static BOOL end() { open = false; return TRUE; }
static BOOL clear() {
    for (const auto& item : memory) GlobalFree(item.second);
    memory.clear();
    ++sequence;
    return TRUE;
}
static HANDLE put(UINT type, HANDLE data) {
    if (!type || !data) return nullptr;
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
#define GetClipboardOwner() nullptr
#define GetClipboardData qa::get
#define SetClipboardData qa::put
#define EmptyClipboard qa::clear
#define IsClipboardFormatAvailable qa::available
#define GetClipboardSequenceNumber() qa::sequence
#include "../src/clipboard.cpp"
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
    seedClipboard(L"不留历史");
    CHECK(put(formats().history, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Excluded && contentRequests == 0);
    flag = 1;
    CHECK(put(formats().history, makeGlobal(&flag, sizeof flag)));
    CHECK(capture() == CaptureResult::Captured && clip.kind == Kind::Text);
    CHECK(plainText(payload) == L"不留历史" && contentRequests == 1);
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
    clear();
}
} // namespace qa

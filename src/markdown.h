#pragma once

#include <windows.h>
#include <string_view>

namespace clipnest {

// A read-only native preview, loaded only for Markdown. Source stays in a plain EDIT.
HWND createMarkdownPreview(HWND parent, COLORREF background);
bool renderMarkdown(HWND preview, std::wstring_view source, std::wstring_view footer = {});

}  // namespace clipnest

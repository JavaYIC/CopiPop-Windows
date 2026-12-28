#pragma once

#include <windows.h>
#include <string_view>
#include <vector>

namespace clipnest {

struct TextHit;
// A read-only native preview for Markdown and highlighted search results.
HWND createMarkdownPreview(HWND parent, COLORREF background);
bool renderMarkdown(HWND preview, std::wstring_view source, std::wstring_view footer = {});

bool renderMatches(HWND preview, std::wstring_view source, const std::vector<TextHit>& hits);

}  // namespace clipnest

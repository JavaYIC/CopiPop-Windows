#include "markdown.h"
#include "third_party/md4c/md4c.h"

#include <richedit.h>
#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace clipnest {
namespace {

// Only emit our own RTF controls. Never load images, follow links or pass raw
// clipboard strings (including HTML and RTF) to the rich edit parser.
struct Renderer {
    explicit Renderer(int width) : textWidth(width) {}

    std::string rtf = R"({\rtf1\ansi\deff0\uc1{\fonttbl{\f0 Microsoft YaHei UI;}{\f1 Consolas;}})"
        R"({\colortbl;\red25\green42\blue66;\red46\green96\blue232;\red87\green107\blue135;\red227\green233\blue244;)"
        R"(\red225\green232\blue243;\red244\green247\blue251;\red255\green255\blue255;\red238\green243\blue251;})"
        R"(\pard\sa100\f0\fs23\cf1 )";
    struct List { bool numbered; unsigned next; };
    std::vector<List> lists;
    int textWidth;
    unsigned quotes = 0;
    // Empty table cells generate RTF even without a text callback.
    // Keep both dense and sparse input inside the same preview budget.
    bool withinBudget() const { return rtf.size() <= 2 * 1024 * 1024; }
    int tableColumns = 0;
    bool tableHeader = false;
    bool newParagraph = false;

    void literal(std::wstring_view text) {
        for (const wchar_t ch : text) {
            if (ch == '\r') continue;
            if (ch == '\n') rtf += "\\line ";
            else if (ch == '\t') rtf += "\\tab ";
            else if (ch >= 32 && ch <= 126) {
                if (ch == '\\' || ch == '{' || ch == '}') rtf += '\\';
                rtf += static_cast<char>(ch);
            } else {
                rtf += "\\u" + std::to_string(static_cast<short>(ch)) + "?";
            }
        }
    }

    void paragraph() {
        if (newParagraph) rtf += "\\par ";
        newParagraph = false;
    }

    void tableRow() {
        const int width = std::max(textWidth, tableColumns);
        const int padding = std::min(165, width / tableColumns / 6);
        // RichEdit substitutes a grey grid for missing borders. Match vertical
        // edges to the cell background and give only the row separators a stroke.
        auto edge = [this](const char* side, char color) {
            rtf += side;
            rtf += "\\brdrs\\brdrw15\\brdrcf";
            rtf += color;
        };
        rtf += "\\trowd\\trgaph" + std::to_string(padding) + "\\trleft0";
        rtf += tableHeader ? "\\trrh595" : "\\trrh705"; // Minimum heights in twips.
        for (int column = 1; column <= tableColumns; ++column) {
            rtf += "\\clvertalc";
            edge("\\clbrdrt", tableHeader ? '6' : '5');
            edge("\\clbrdrl", tableHeader ? '6' : '7');
            edge("\\clbrdrr", tableHeader ? '6' : '7');
            edge("\\clbrdrb", tableHeader ? '6' : '5');
            if (tableHeader) rtf += "\\clcbpat6";
            // Give descriptions more space while keeping shortcut chords readable
            // on narrow previews (128 logical pixels, up to half the table).
            int end = MulDiv(width, column, tableColumns);
            if (tableColumns == 2 && column == 1)
                end = std::min(end, std::max(1920, MulDiv(width, 35, 100)));
            rtf += "\\cellx" + std::to_string(end);
        }
        rtf += ' ';
    }

    int enter(MD_BLOCKTYPE type, void* detail) {
        // Tables may expand a short row into many empty cells.
        if (!withinBudget()) return 1;
        switch (type) {
        case MD_BLOCK_UL: lists.push_back({false, 0}); break;
        case MD_BLOCK_OL: lists.push_back({true, static_cast<MD_BLOCK_OL_DETAIL*>(detail)->start}); break;
        case MD_BLOCK_QUOTE: ++quotes; break;
        case MD_BLOCK_LI: {
            paragraph();
            if (lists.empty()) return 1;
            auto& list = lists.back();
            const auto& li = *static_cast<MD_BLOCK_LI_DETAIL*>(detail);
            rtf += "\\li" + std::to_string(std::min<size_t>(lists.size(), 8) * 320) + "\\fi-280 ";
            if (li.is_task) literal(li.task_mark == ' ' ? L"☐  " : L"☑  ");
            else if (list.numbered) rtf += std::to_string(list.next++) + ". ";
            else literal(L"•  ");
            break;
        }
        case MD_BLOCK_P:
            paragraph();
            if (lists.empty()) rtf += "\\li0\\fi0 ";
            if (quotes) rtf += "{\\cf3 \\u9612? ";
            break;
        case MD_BLOCK_H: {
            paragraph();
            constexpr int sizes[] = {38, 33, 29, 26, 24, 23};
            const auto level = static_cast<MD_BLOCK_H_DETAIL*>(detail)->level;
            if (!level || level > std::size(sizes)) return 1;
            rtf += "\\li0\\fi0{\\b\\fs" + std::to_string(sizes[level - 1]) + " ";
            break;
        }
        case MD_BLOCK_CODE: paragraph(); rtf += "\\li180\\fi0{\\f1\\fs22\\highlight4 "; break;
        case MD_BLOCK_HR: paragraph(); literal(L"────────────────"); break;
        case MD_BLOCK_TABLE:
            paragraph();
            tableColumns = static_cast<int>(static_cast<MD_BLOCK_TABLE_DETAIL*>(detail)->col_count);
            if (tableColumns < 1 || tableColumns > 63) return 1;
            break;
        case MD_BLOCK_THEAD: tableHeader = true; break;
        case MD_BLOCK_TR:
            tableRow();
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD: {
            const auto alignment = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
            rtf += "\\pard\\intbl\\li0\\ri0\\fi0\\sb30\\sa30";
            if (alignment == MD_ALIGN_RIGHT) rtf += "\\qr ";
            else if (alignment == MD_ALIGN_CENTER) rtf += "\\qc ";
            else rtf += "\\ql ";
            if (type == MD_BLOCK_TH) rtf += "{\\b\\cf3 ";
            break;
        }
        default: break;
        }
        return 0;
    }

    int leave(MD_BLOCKTYPE type) {
        switch (type) {
        case MD_BLOCK_UL:
        case MD_BLOCK_OL: lists.pop_back(); break;
        case MD_BLOCK_QUOTE: --quotes; break;
        case MD_BLOCK_TH: rtf += "}\\cell "; break;
        case MD_BLOCK_TD: rtf += "\\cell "; break;
        case MD_BLOCK_TR: rtf += "\\row "; break;
        case MD_BLOCK_THEAD: tableHeader = false; break;
        case MD_BLOCK_TABLE:
            tableColumns = 0;
            rtf += "\\pard\\sa100\\ql ";
            newParagraph = true;
            break;
        case MD_BLOCK_H:
        case MD_BLOCK_CODE: rtf += "}"; newParagraph = true; break;
        case MD_BLOCK_P:
            if (quotes) rtf += "}";
            newParagraph = true;
            break;
        case MD_BLOCK_HR:
        case MD_BLOCK_LI: newParagraph = true; break;
        default: break;
        }
        return 0;
    }

    int span(MD_SPANTYPE type) {
        switch (type) {
        case MD_SPAN_STRONG: rtf += "{\\b "; break;
        case MD_SPAN_EM: rtf += "{\\i "; break;
        case MD_SPAN_DEL: rtf += "{\\strike "; break;
        case MD_SPAN_CODE:
            rtf += tableColumns ? "{\\f1\\fs20\\b\\expndtw9\\highlight8 " : "{\\f1\\highlight4 ";
            break;
        case MD_SPAN_A: rtf += "{\\cf2\\ul "; break;
        case MD_SPAN_IMG: rtf += "{\\cf3 "; literal(L"图片 · "); break;
        default: rtf += "{"; break;
        }
        return 0;
    }
};

DWORD CALLBACK streamIn(DWORD_PTR cookie, LPBYTE buffer, LONG capacity, LONG* written) {
    auto& input = *reinterpret_cast<std::string_view*>(cookie);
    const auto size = std::min(input.size(), static_cast<size_t>(capacity));
    std::memcpy(buffer, input.data(), size);
    input.remove_prefix(size);
    *written = static_cast<LONG>(size);
    return 0;
}

}  // namespace

HWND createMarkdownPreview(HWND parent, COLORREF background) {
    static const auto richEdit = LoadLibraryExW(L"msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!richEdit) return nullptr;
    HWND view = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_TABSTOP | WS_VSCROLL |
        ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 0, 0, 0, 0, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (view) {
        SendMessageW(view, EM_SETBKGNDCOLOR, 0, background);
        SendMessageW(view, EM_EXLIMITTEXT, 0, 1024 * 1024);
        SendMessageW(view, EM_SETUNDOLIMIT, 0, 0);
    }
    return view;
}

bool renderMarkdown(HWND preview, std::wstring_view source, std::wstring_view footer) {
    if (!preview) return false;
    MD_PARSER parser{};
    // Keep the original dialect explicit: newer releases added extensions to GITHUB.
    parser.flags = MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
                   MD_FLAG_TASKLISTS | MD_FLAG_NOHTML;
    parser.enter_block = [](MD_BLOCKTYPE t, void* d, void* p) { return static_cast<Renderer*>(p)->enter(t, d); };
    parser.leave_block = [](MD_BLOCKTYPE t, void*, void* p) { return static_cast<Renderer*>(p)->leave(t); };
    parser.enter_span = [](MD_SPANTYPE t, void*, void* p) { return static_cast<Renderer*>(p)->span(t); };
    parser.leave_span = [](MD_SPANTYPE, void*, void* p) { static_cast<Renderer*>(p)->rtf += "}"; return 0; };
    parser.text = [](MD_TEXTTYPE type, const wchar_t* text, MD_SIZE size, void* p) {
        auto& out = *static_cast<Renderer*>(p);
        if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR) out.rtf += "\\line ";
        else out.literal({text, size});
        return out.withinBudget() ? 0 : 1;
    };
    RECT textArea{};
    SendMessageW(preview, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&textArea));
    const auto dpi = GetDpiForWindow(preview);
    const auto width = textArea.right - textArea.left;
    Renderer out(width > 0 && dpi ? MulDiv(width, 1440, static_cast<int>(dpi)) : 7200);
    constexpr size_t limit = 65536;
    auto length = std::min(source.size(), limit);
    if (length && IS_HIGH_SURROGATE(source[length - 1])) --length;
    if (length && md_parse(source.data(), static_cast<MD_SIZE>(length), &parser, &out)) return false;
    if (length < source.size()) out.literal(L"\n…（仅预览前 65,536 个字符）");
    if (!footer.empty()) {
        out.rtf += "\\li0\\fi0\\cf3\\fs20 ";
        out.literal(footer);
    }
    out.rtf += "}";
    if (!out.withinBudget()) return false;
    std::string_view data(out.rtf);
    EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&data), 0, streamIn};
    const bool visible = (GetWindowLongW(preview, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) SendMessageW(preview, WM_SETREDRAW, FALSE, 0);
    SendMessageW(preview, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&stream));
    SendMessageW(preview, EM_SETSEL, 0, 0);
    SendMessageW(preview, WM_VSCROLL, SB_TOP, 0);
    if (visible) SendMessageW(preview, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(preview, nullptr, TRUE);
    return stream.dwError == 0;
}

}  // namespace clipnest

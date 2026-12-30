#include "markdown.h"
#include "controls.h"
#include "search.h"
#include "shortcut_labels.h"
#include "shortcut_paint.h"
#include "third_party/md4c/md4c.h"

#include <richedit.h>
#include <algorithm>
#include <bitset>
#include <cstring>
#include <string>
#include <vector>

namespace clipnest {
namespace {

// Preserve the indexes used by the renderer. The keycap compositor reads the
// same palette, so tabular text and its rounded highlights always agree.
const std::string& previewHeader() {
    static const auto header = [] {
        constexpr COLORREF colors[] = {
            brand::ink, brand::accentInk, brand::muted, brand::fieldSurface,
            brand::stripe, brand::background, brand::panel, brand::bayGroup,
            brand::mintKey, brand::mintKeyInk, brand::muted,
            brand::blueKey, brand::blueKeyInk, brand::violetKey, brand::violetKeyInk, brand::searchHit
        };
        std::string text = R"({\rtf1\ansi\deff0\uc1{\fonttbl{\f0 Microsoft YaHei UI;}{\f1 Consolas;}}{\colortbl;)";
        for (const auto c : colors) {
            text += "\\red" + std::to_string(GetRValue(c)) + "\\green" + std::to_string(GetGValue(c)) +
                    "\\blue" + std::to_string(GetBValue(c)) + ";";
        }
        return text + R"(}\pard\sa100\f0\fs23\cf1 )";
    }();
    return header;
}

// Only emit our own RTF controls. Never load images, follow links or pass raw
// clipboard strings (including HTML and RTF) to the rich edit parser.
struct Renderer {
    explicit Renderer(int width) : textWidth(width) {}

    std::string rtf = previewHeader();
    struct List { bool numbered; unsigned next; };
    std::vector<List> lists;
    int textWidth;
    unsigned quotes = 0;
    // Empty table cells generate RTF even without a text callback.
    // Keep both dense and sparse input inside the same preview budget.
    bool withinBudget() const { return rtf.size() <= 2 * 1024 * 1024; }
    int tableColumns = 0;
    int columnIndex = 0;
    std::bitset<63> keyColumns;
    std::wstring cellText;
    size_t headerStart = 0;
    size_t tableEnd = 0;
    size_t keyParagraph = 0;
    bool hasKeycaps = false;
    bool tableHeader = false;
    bool striped = false;
    bool newParagraph = false;

    bool inKeys() const {
        return tableColumns && !tableHeader && columnIndex < tableColumns && keyColumns[columnIndex];
    }

    int keyWidth() const {
        if (tableColumns != 2 || keyColumns.count() != 1) return textWidth / tableColumns;
        return std::min(textWidth / 2, std::max(2880, MulDiv(textWidth, 37, 100)));
    }

    // md4c may split a chord or a separator across several inline spans.
    // Treat the visible label as one string before applying the key style.
    void keyCell() {
        // Fit the common single-line chords before letting RichEdit wrap long
        // labels. Never substitute non-breaking spaces in copyable key names.
        int units = 0, separators = 0;
        keys::splitLabels(cellText, [&](std::wstring_view part, bool isKey) {
            if (!isKey) ++separators;
            else for (wchar_t ch : part) units += ch >= 0x2e80 ? 2 : 1;
        });
        const int available = keyWidth() - 570 - separators * 540; // twips
        if (units * 105 > available) rtf.insert(keyParagraph, "\\sl425\\slmult0");
        const auto size = units * 110 <= available ? "\\fs20" : "\\fs19";
        keys::splitLabels(cellText, [&](std::wstring_view part, bool isKey) {
            if (isKey) {
                hasKeycaps = true;
                rtf += "{\\f1";
                rtf += size;
                // Separate literal keys, chords, and in-app @ commands.
                if (part.front() == L'@') rtf += "\\b\\cf15\\highlight14 ";
                else if (part.find(L'+') != part.npos) rtf += "\\b\\cf13\\highlight12 ";
                else rtf += "\\b\\cf10\\highlight9 ";
                literal(part);
            } else {
                // Widen existing spaces around a separator without inserting
                // padding characters into selected or copied text.
                rtf += "{\\cf11 ";
                for (const auto c : part) {
                    if (c == L' ') rtf += "{\\expndtw146  }";
                    else literal({&c, 1});
                }
            }
            rtf += "}";
        });
    }

    void literal(std::wstring_view text, bool paragraphs = false) {
        for (const wchar_t ch : text) {
            if (ch == '\r') continue;
            if (ch == '\n') rtf += paragraphs ? "\\par " : "\\line ";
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
        const bool shortcuts = keyColumns.any();
        const int padding = std::min(225, width / tableColumns / 6);
        // RichEdit substitutes a grey grid for missing borders. Match each
        // edge to its row so that stripes, not grid lines, guide the eye.
        striped = !tableHeader && !striped;
        const char* fill = tableHeader ? "6" : striped ? "5" : "7";
        auto edge = [this, fill](const char* side) {
            rtf += side;
            rtf += "\\brdrs\\brdrw15\\brdrcf";
            rtf += fill;
        };
        rtf += "\\trowd\\trgaph" + std::to_string(padding) + "\\trleft0";
        rtf += tableHeader ? "\\trrh495" : "\\trrh555"; // 33 and 37 DIP minimums.
        for (int column = 1; column <= tableColumns; ++column) {
            rtf += "\\clvertalc";
            for (auto side : {"\\clbrdrt", "\\clbrdrl", "\\clbrdrr", "\\clbrdrb"}) edge(side);
            rtf += "\\clcbpat";
            rtf += fill;
            // Reserve 192 logical pixels for keys when possible, capped at
            // half the table. Non-shortcut tables keep their usual split.
            int end = MulDiv(width, column, tableColumns);
            if (tableColumns == 2 && column == 1) {
                if (shortcuts) {
                    end = keyColumns[0] ? keyWidth() : width - keyWidth();
                } else end = std::min(end, std::max(1920, MulDiv(width, 35, 100)));
            }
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
            keyColumns.reset();
            tableColumns = static_cast<int>(static_cast<MD_BLOCK_TABLE_DETAIL*>(detail)->col_count);
            if (tableColumns < 1 || tableColumns > 63) return 1;
            break;
        case MD_BLOCK_THEAD: tableHeader = true; break;
        case MD_BLOCK_TR:
            columnIndex = 0;
            // md4c reports the column labels after the row begins. Defer
            // the RTF row definition until the whole header is available.
            if (tableHeader) headerStart = rtf.size();
            else tableRow();
            break;
        case MD_BLOCK_TH:
        case MD_BLOCK_TD: {
            if (columnIndex >= tableColumns) return 1;
            cellText.clear();
            const auto alignment = static_cast<MD_BLOCK_TD_DETAIL*>(detail)->align;
            rtf += "\\pard\\intbl\\li0\\ri0\\fi0\\sb30\\sa30";
            if (inKeys()) {
                rtf += "\\li150";
                keyParagraph = rtf.size();
            }
            if (alignment == MD_ALIGN_RIGHT) rtf += "\\qr ";
            else if (alignment == MD_ALIGN_CENTER) rtf += "\\qc ";
            else rtf += "\\ql ";
            rtf += type == MD_BLOCK_TH ? "{\\b\\fs18\\cf3 " : "{\\fs21\\cf1 ";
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
        case MD_BLOCK_TH:
            keyColumns.set(columnIndex, keys::isKeyHeader(cellText));
            [[fallthrough]];
        case MD_BLOCK_TD:
            if (inKeys()) keyCell();
            rtf += "}\\cell "; ++columnIndex; break;
        case MD_BLOCK_TR:
            if (tableHeader) {
                auto labels = rtf.substr(headerStart);
                rtf.resize(headerStart);
                tableRow();
                rtf += labels;
            }
            rtf += "\\row ";
            break;
        case MD_BLOCK_THEAD: tableHeader = false; break;
        case MD_BLOCK_TABLE:
            tableColumns = 0;
            rtf += "\\pard\\sa100\\ql ";
            tableEnd = rtf.size();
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
        if (inKeys()) return 0;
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
        ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | ES_NOHIDESEL, 0, 0, 0, 0, parent, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (view) {
        ui::themeScrollbars(view);
        SetWindowSubclass(view, keys::paintKeycaps, 1, 0);
        SendMessageW(view, EM_SETBKGNDCOLOR, 0, background);
        SendMessageW(view, EM_EXLIMITTEXT, 0, 1024 * 1024);
        SendMessageW(view, EM_SETUNDOLIMIT, 0, 0);
    }
    return view;
}

namespace {

int availableWidth(HWND preview) {
    RECT area{};
    SendMessageW(preview, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&area));
    const auto dpi = GetDpiForWindow(preview);
    const auto width = area.right - area.left;
    return width > 0 && dpi ? MulDiv(width, 1440, static_cast<int>(dpi)) : 7200;
}

bool streamPreview(HWND preview, const Renderer& out) {
    std::string_view data(out.rtf);
    EDITSTREAM stream{reinterpret_cast<DWORD_PTR>(&data), 0, streamIn};
    const bool visible = (GetWindowLongW(preview, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) SendMessageW(preview, WM_SETREDRAW, FALSE, 0);
    // A stream alone can carry the previous table's tiny trailing paragraph
    // into the next document, collapsing real text to one-pixel lines.
    SetWindowTextW(preview, L"");
    SetWindowSubclass(preview, keys::paintKeycaps, 1, out.hasKeycaps);
    SendMessageW(preview, EM_STREAMIN, SF_RTF, reinterpret_cast<LPARAM>(&stream));
    SendMessageW(preview, EM_SETSEL, 0, 0);
    SendMessageW(preview, WM_VSCROLL, SB_TOP, 0);
    if (visible) SendMessageW(preview, WM_SETREDRAW, TRUE, 0);
    // RichEdit paints the whole document. Do not erase the visible text
    // between the two layout passes that may be needed by a table.
    RedrawWindow(preview, nullptr, nullptr, RDW_INVALIDATE | RDW_NOERASE | RDW_FRAME);
    return stream.dwError == 0;
}

bool renderAtWidth(HWND preview, std::wstring_view source, std::wstring_view footer, int width, bool& hasTable) {
    MD_PARSER parser{};
    // Keep the original dialect explicit: newer releases added extensions to GITHUB.
    parser.flags = MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_TABLES | MD_FLAG_STRIKETHROUGH |
                   MD_FLAG_TASKLISTS | MD_FLAG_NOHTML;
    parser.enter_block = [](MD_BLOCKTYPE t, void* d, void* p) { return static_cast<Renderer*>(p)->enter(t, d); };
    parser.leave_block = [](MD_BLOCKTYPE t, void*, void* p) { return static_cast<Renderer*>(p)->leave(t); };
    parser.enter_span = [](MD_SPANTYPE t, void*, void* p) { return static_cast<Renderer*>(p)->span(t); };
    parser.leave_span = [](MD_SPANTYPE, void*, void* p) {
        auto& out = *static_cast<Renderer*>(p);
        if (!out.inKeys()) out.rtf += "}";
        return 0;
    };
    parser.text = [](MD_TEXTTYPE type, const wchar_t* text, MD_SIZE size, void* p) {
        auto& out = *static_cast<Renderer*>(p);
        if (out.tableHeader || out.inKeys()) out.cellText.append(text, size);
        if (!out.inKeys()) {
            if (type == MD_TEXT_BR || type == MD_TEXT_SOFTBR) out.rtf += "\\line ";
            else out.literal({text, size});
        }
        return out.withinBudget() ? 0 : 1;
    };
    Renderer out(width);
    constexpr size_t limit = 65536;
    auto length = std::min(source.size(), limit);
    if (length && IS_HIGH_SURROGATE(source[length - 1])) --length;
    if (length && md_parse(source.data(), static_cast<MD_SIZE>(length), &parser, &out)) return false;
    if (length < source.size()) out.literal(L"\n…（仅预览前 65,536 个字符）");
    if (!footer.empty()) {
        out.rtf += "\\li0\\fi0\\cf3\\fs20 ";
        out.literal(footer);
    }
    // RichEdit insists on a final empty paragraph after a table. Reserve only
    // one DIP for it, never for actual text or a footer following the table.
    if (out.tableEnd == out.rtf.size()) out.rtf += "\\pard\\sa0\\sb0\\sl-15\\slmult0\\fs2 ";
    out.rtf += "}";
    if (!out.withinBudget()) return false;
    hasTable = out.tableEnd != 0;
    return streamPreview(preview, out);
}

}  // namespace

bool renderMatches(HWND preview, std::wstring_view source, const std::vector<TextHit>& hits) {
    if (!preview) return false;
    Renderer out(availableWidth(preview));
    out.rtf += "\\sa0 ";
    // Preserve source punctuation, link URLs, and hard line breaks. The
    // original clipboard data is never parsed as a rich edit stream.
    std::wstring page(source);
    for (size_t i = 0; i < page.size(); ++i)
        if (page[i] == L'\r' && (i + 1 == page.size() || page[i + 1] != L'\n')) page[i] = L'\n';
    const std::wstring_view text(page);
    size_t at = 0;
    for (size_t i = 0; i < hits.size();) {
        const auto start = hits[i].start;
        if (start < at || start > text.size()) return false;
        out.literal(text.substr(at, start - at), true);
        at = start;
        do {
            if (hits[i].length > text.size() - at) return false;
            at += hits[i++].length;
        } while (i < hits.size() && hits[i].start == at);
        out.rtf += "{\\highlight16 ";
        out.literal(text.substr(start, at - start), true);
        out.rtf += "}";
    }
    out.literal(text.substr(at), true);
    out.rtf += "}";
    return out.withinBudget() && streamPreview(preview, out);
}

bool renderMarkdown(HWND preview, std::wstring_view source, std::wstring_view footer) {
    if (!preview) return false;
    const auto width = availableWidth(preview);
    bool hasTable = false;
    if (!renderAtWidth(preview, source, footer, width, hasTable)) return false;
    if (!hasTable) return true;
    // RichEdit adds/removes its scrollbar when the new document is streamed.
    // Only fixed-width tables need a second layout when that changes the width.
    const auto actual = availableWidth(preview);
    return actual == width || renderAtWidth(preview, source, footer, actual, hasTable);
}

}  // namespace clipnest

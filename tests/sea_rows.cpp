// Build from an x64 Native Tools prompt with cl /std:c++17 /EHsc /utf-8 /Fo:build\ /Fe:build\sea-rows.exe tests\sea_rows.cpp user32.lib
#include "../src/sea_rows.h"
#include <cassert>
#include <cstdio>

int main() {
    using namespace clipnest;
    Clip note;
    note.kind = Kind::Markdown;
    note.title = L"快捷键";
    note.text = L"---\r\ntags: 示例\r\n---\r\n# 快捷键\r\n"
                L"| 键位 | 操作 |\r\n| :--- | ---: |\r\n| `Ctrl+F` | **查找** |";
    assert(sea::subtitle(note) == L"Ctrl+F · 查找");
    assert(sea::noteBadge(note).icon);
    note.text = L"# 快捷键\n\n- 当前分组\n- 子分类";
    assert(sea::subtitle(note) == L"当前分组");
    note.text.clear();
    note.keyword = L"quick";
    assert(sea::subtitle(note) == L"缩写 · quick");
    note.keyword.clear();
    assert(sea::subtitle(note) == L"空白笔记");
    note.kind = Kind::Text;
    note.text = L"快捷键\nA | B";
    assert(sea::subtitle(note) == L"A | B");
    note.text.assign(95, L'测');
    note.text += L"\U0001f600其他";
    const auto result = sea::subtitle(note);
    assert(result.size() == 97 && IS_LOW_SURROGATE(result.back()));
    std::puts("PASS sea row summaries and icon selection");
}

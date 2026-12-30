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
    assert(sea::noteBadge(note).symbol == ui::Icon::Keyboard);
    {
        using sea::BadgeMark;
        Clip app;
        app.kind = Kind::Markdown;
        app.title = L"Microsoft Edge地址栏搜索快捷键";
        assert(sea::noteBadge(app).mark == BadgeMark::Edge);
        app.title = L"Knowledge Base";
        app.text = L"| Edge | CopiPop |";
        assert(sea::noteBadge(app).mark == BadgeMark::Vector);
        assert(sea::noteBadge(app).symbol == ui::Icon::Markdown);
        app.text = L"# CopiPop 快捷键\n";
        assert(sea::noteBadge(app).mark == BadgeMark::CopiPop);
        app.text.clear();
        app.title = L"WINDOWS 11 常用快捷键";
        assert(sea::noteBadge(app).mark == BadgeMark::Windows);
        app.title = L"轨迹球快捷键";
        const auto mouse = sea::noteBadge(app);
        app.title = L"墨奇码快捷键";
        const auto language = sea::noteBadge(app);
        app.title = L"Vial 快捷键";
        const auto layers = sea::noteBadge(app);
        assert(mouse.foreground != language.foreground && mouse.foreground != layers.foreground &&
               language.foreground != layers.foreground);
        assert(mouse.icon && language.icon && layers.icon);
    }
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

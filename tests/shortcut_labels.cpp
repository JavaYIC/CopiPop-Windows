// cl /nologo /std:c++17 /utf-8 /EHsc /W4 /WX /Fo:build\ /Fe:build\shortcut-labels.exe tests\shortcut_labels.cpp
#include "../src/shortcut_labels.h"

#include <cassert>
#include <cstdio>
#include <initializer_list>
#include <string>

using namespace clipnest::keys;
using View = std::wstring_view;

static void check(View input, std::initializer_list<View> expected) {
    auto key = expected.begin();
    std::wstring joined;
    splitLabels(input, [&](View part, bool isKey) {
        assert(!part.empty());
        joined += part;
        if (isKey) {
            assert(key != expected.end() && *key == part);
            ++key;
        }
    });
    assert(joined == input && key == expected.end());
}

int main() {
    for (View name : {L"按键 / 模式", L"模式或按键", L"快捷键或操作", L"Windows 快捷键",
                      L"快捷键", L"键位", L"笔画键", L"搜索简写", L"搜索快捷键", L" Keyboard SHORTCUTS "})
        assert(isKeyHeader(name));
    for (View name : {L"", L"操作说明", L"快捷键说明", L"搜索简写说明", L"高频快捷键速记", L"Keyboard description"})
        assert(!isKeyHeader(name));
    check(L"DPI + / DPI −", {L"DPI +", L"DPI −"});
    check(L"  SNP+ / SNP− ", {L"SNP+", L"SNP−"});
    check(L"Drg / Drg T", {L"Drg", L"Drg T"});
    check(L"Ctrl + A / Ctrl + B / F3", {L"Ctrl + A", L"Ctrl + B", L"F3"});
    check(L"Ctrl+/ / Ctrl+Shift+/", {L"Ctrl+/", L"Ctrl+Shift+/"});
    check(L"Ctrl + / / Ctrl + K", {L"Ctrl + /", L"Ctrl + K"});
    check(L"Ctrl + /", {L"Ctrl + /"});
    check(L"小键盘 /", {L"小键盘 /"});
    check(L"/help", {L"/help"});
    check(L"/", {L"/"});
    check(L" / ", {});
    check(L"↑　／　↓", {L"↑", L"↓"});
    check(L"", {});
    check(L"  ", {});
    std::puts("PASS shortcut headers, chords and separators");
}

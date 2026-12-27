// Run from the project root in an x64 Native Tools prompt after scripts\build.cmd:
// cl /nologo /std:c++17 /utf-8 /EHsc /MT /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /Fo:build\ /Fe:build\sync-tests.exe tests\favorites_sync.cpp build\store.obj build\favorites.obj build\clipboard.obj /link /LTCG user32.lib gdi32.lib shell32.lib ole32.lib uuid.lib windowscodecs.lib winsqlite3.lib
#include "test_support.h"
#include "../src/store.h"
#include "../src/clipboard.h"
#include "../src/favorites.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

using namespace clipnest;
namespace fs = std::filesystem;
using qa::checks;


static void writeFile(const fs::path& path, const char* text) {
    std::ofstream stream(path, std::ios::binary);
    stream.exceptions(std::ios::failbit | std::ios::badbit);
    stream << text;
}

static size_t pins(const Store& db) {
    return std::count_if(db.items().begin(), db.items().end(), [](const Clip& c) { return c.pinned; });
}

int main() try {
    // Never read the live database or clipboard.
    qa::TempDir data;
    const auto& root = data.root;
    const auto directory = root / L"Favorites";
    fs::create_directories(directory / L"assets");
    const auto file = directory / L"外部文件.MD";
    writeFile(file, "");
    writeFile(directory / L"assets/ignored.md", "internal");
    writeFile(directory / L"ignored.txt", "text");
    const auto identity = noteIdentity(file);
    bool changed = false;
    Payload payload;
    Store db(root);
    CHECK(db.open() && db.syncFavorites(changed) && changed);
    CHECK(db.items().size() == 1 && pins(db) == 1 && db.items()[0].title == L"外部文件");
    CHECK(db.items()[0].kind == Kind::Markdown && db.favoriteFile(1) == file);
    CHECK(db.readPayload(1, payload) == PayloadRead::Loaded && plainText(payload).empty());
    CHECK(!identity.empty() && identity == noteIdentity(file));
    CHECK(db.saveShortcut(2, 1));
    for (int i = 0; i < 3; ++i) CHECK(db.syncFavorites(changed) && !changed && pins(db) == 1);

    writeFile(file, u8"\uFEFF# 标题\n内容 🌤");
    CHECK(db.syncFavorites(changed) && changed && db.items()[0].text == L"# 标题\n内容 🌤");
    const auto temp = directory / L"editing.tmp";
    fs::rename(file, temp);
    CHECK(db.syncFavorites(changed) && db.pendingRemovals() && !fs::exists(file));
    writeFile(file, "replacement");
    CHECK(db.syncFavorites(changed) && changed && !db.pendingRemovals());
    CHECK(db.items().size() == 1 && db.items()[0].id == 1 && db.items()[0].text == L"replacement");
    auto edited = db.items()[0];
    edited.title = L"应用改名";
    edited.text = L"应用修改";
    CHECK(db.replace(edited, makeTextPayload(edited.text)));
    const auto renamed = directory / L"应用改名.md";
    std::wstring body;
    CHECK(!fs::exists(file) && readNote(renamed, body) && body == edited.text);
    CHECK(db.syncFavorites(changed) && !changed);
    fs::rename(directory, root / L"offline");
    CHECK(!db.syncFavorites(changed) && !fs::exists(directory) && pins(db) == 1);
    CHECK(!db.add(edited, makeTextPayload(edited.text)) && !fs::exists(directory));
    fs::rename(root / L"offline", directory);
    CHECK(db.syncFavorites(changed) && !changed && pins(db) == 1);

    // New files with identical content must be independent. Invalid input
    // must not prevent a different file from being imported.
    const auto a = directory / L"A.md", b = directory / L"B.md", bad = directory / L"bad.md";
    writeFile(a, "same");
    writeFile(b, "same");
    const char invalid[] = {static_cast<char>(0xff), 0};
    writeFile(bad, invalid);
    CHECK(!db.syncFavorites(changed) && changed && pins(db) == 3);
    CHECK(fs::remove(bad) && db.syncFavorites(changed) && !changed);
    fs::rename(a, directory / L"renamed.md");
    fs::remove(b);
    fs::remove(renamed);
    writeFile(directory / L"new.md", "offline change");

    Store restarted(root);
    CHECK(restarted.open() && restarted.syncFavorites(changed) && changed);
    CHECK(restarted.pendingRemovals() && !fs::exists(renamed) && !fs::exists(b));
    CHECK(restarted.syncFavorites(changed) && !changed && restarted.pendingRemovals());
    Sleep(1650);
    CHECK(restarted.syncFavorites(changed) && changed && !restarted.pendingRemovals());
    CHECK(pins(restarted) == 2 && restarted.items().size() == 4);
    CHECK(restarted.favoriteFile(1).empty() && restarted.shortcut(2) == 1);
    CHECK(restarted.readPayload(1, payload) == PayloadRead::Loaded && plainText(payload) == edited.text);
    CHECK(!fs::exists(renamed) && !fs::exists(b) && !fs::exists(a));
    CHECK(restarted.syncFavorites(changed) && !changed && pins(restarted) == 2);
    for (const auto& clip : restarted.items()) {
        if (clip.pinned) CHECK(clip.title == L"renamed" || clip.title == L"new");
    }
    CHECK(restarted.changeFavoritesFolder(root / L"backup"));
    CHECK(restarted.changeFavoritesFolder(directory));
    CHECK(restarted.syncFavorites(changed) && !changed && pins(restarted) == 2);

    // An unpinned favorite no longer consumes one of the 300 history slots.
    // A different document reusing its name must receive a separate ID.
    Store full(root / L"full");
    CHECK(full.open());
    Clip old;
    old.kind = Kind::Markdown;
    old.pinned = true;
    old.title = L"old";
    old.copied = 1;
    old.text = L"retain";
    CHECK(full.add(old, makeTextPayload(old.text)));
    Clip item;
    for (int i = 0; i < 300; ++i) {
        item.copied = i + 2;
        CHECK(full.add(item, makeTextPayload(L"history")));
    }
    auto last = full.favoriteFile(1);
    CHECK(fs::remove(last) && full.syncFavorites(changed) && full.pendingRemovals());
    Sleep(1650);
    CHECK(full.syncFavorites(changed) && changed && pins(full) == 0 && full.items().size() == 301);
    CHECK(full.items().front().id == 1 && !fs::exists(last) && full.favoriteFile(1).empty());
    CHECK(full.readPayload(1, payload) == PayloadRead::Loaded && plainText(payload) == L"retain");
    CHECK(full.syncFavorites(changed) && !changed && !fs::exists(last));
    writeFile(last, "another");
    CHECK(full.syncFavorites(changed) && changed && pins(full) == 1 && full.items().size() == 302);
    CHECK(full.syncFavorites(changed) && !changed && pins(full) == 1);
    Store tree(root / L"tree");
    CHECK(tree.open() && tree.syncFavorites(changed));
    const auto base = tree.favoritesFolder();
    CHECK(!tree.createGroup(L"..\\escape") && !tree.createGroup(L"assets") && !tree.createGroup(L"C:\\escape"));
    CHECK(!tree.createGroup(L".obsidian") && !tree.createGroup(L"bad\\..") && !tree.createGroup(L"aux"));
    CHECK(tree.createGroup(L"工作\\资料") && tree.syncFavorites(changed) && changed && tree.groups().size() == 2);
    CHECK(tree.createGroup(L"生活") && tree.syncFavorites(changed) && tree.groups().size() == 3);
    const auto groupA = base / L"工作\\资料", groupB = base / L"生活";
    writeFile(groupA / L"同名.md", "one");
    writeFile(groupB / L"同名.md", "two");
    CHECK(tree.syncFavorites(changed) && changed && pins(tree) == 2);
    auto findByText = [](const Store& store, const std::wstring& text) {
        for (const auto& c : store.items()) if (c.text == text) return c;
        return Clip{};
    };
    auto one = findByText(tree, L"one"), two = findByText(tree, L"two");
    CHECK(one.group == L"工作\\资料" && two.group == L"生活" && one.id != two.id);
    CHECK(tree.saveShortcut(4, one.id));
    one.group = two.group;
    CHECK(tree.update(one) && tree.favoriteFile(one.id) == groupB / L"同名 (2).md");
    CHECK(!fs::exists(groupA / L"同名.md") && tree.syncFavorites(changed) && !changed);
    CHECK(tree.renameGroup(L"生活", L"生活区") && tree.syncFavorites(changed) && changed);
    CHECK(findByText(tree, L"one").title == L"同名" && findByText(tree, L"two").group == L"生活区");
    CHECK(tree.favoriteFile(one.id) == base / L"生活区\\同名 (2).md" && !fs::exists(groupB));
    fs::rename(tree.favoriteFile(one.id), groupA / L"新标题.md");
    CHECK(tree.syncFavorites(changed) && changed && findByText(tree,L"one").group == L"工作\\资料");
    CHECK(findByText(tree,L"one").title == L"新标题" && tree.shortcut(4) == one.id && pins(tree) == 2);
    fs::rename(base / L"工作", base / L"项目");
    Store after(root / L"tree");
    CHECK(after.open() && after.syncFavorites(changed) && changed && pins(after) == 2);
    CHECK(after.favoriteFile(one.id) == base / L"项目\\资料\\新标题.md");
    CHECK(findByText(after,L"one").group == L"项目\\资料");
    fs::rename(after.favoriteFile(one.id), base / L"新标题.md");
    CHECK(after.syncFavorites(changed) && changed && findByText(after,L"one").group.empty());
    one = findByText(after, L"one");
    one.group = L"培训/常用";
    CHECK(after.update(one) && after.favoriteFile(one.id) == base / L"培训\\常用\\新标题.md");
    CHECK(!fs::exists(base / L"新标题.md") && after.syncFavorites(changed) && changed);
    CHECK(after.syncFavorites(changed) && !changed && after.items().size() == 2);
    fs::rename(base / L"培训", root / L"moved-out");
    CHECK(after.syncFavorites(changed) && after.pendingRemovals());
    Sleep(1650);
    CHECK(after.syncFavorites(changed) && changed && pins(after) == 1 && after.items().size() == 2);
    CHECK(!fs::exists(base / L"培训") && findByText(after, L"one").group.empty() && after.shortcut(4) == one.id);
    CHECK(after.syncFavorites(changed) && !changed && !fs::exists(base / L"培训"));
    CHECK(!after.changeFavoritesFolder(base / L"生活区"));
    CHECK(!after.moveGroup(L"项目", L"项目\\资料"));
    CHECK(!after.moveGroup(L"项目", L"项目"));
    CHECK(!after.moveGroup(L"项目", L".."));
    CHECK(after.createGroup(L"项目\\生活区") && !after.moveGroup(L"生活区", L"项目"));
    CHECK(after.moveGroup(L"生活区", L"项目\\资料") && after.syncFavorites(changed) && changed);
    CHECK(after.favoriteFile(two.id) == base / L"项目\\资料\\生活区\\同名.md");
    CHECK(after.moveGroup(L"项目\\资料\\生活区", L"") && after.syncFavorites(changed) && changed);
    CHECK(after.favoriteFile(two.id) == base / L"生活区\\同名.md");
    CHECK(!after.moveFavorites({two.id, one.id}, L"项目"));
    CHECK(fs::exists(base / L"生活区\\同名.md") && !fs::exists(base / L"项目\\同名.md"));
    CHECK(after.moveFavorites({two.id}, L"项目") && after.favoriteFile(two.id) == base / L"项目\\同名.md");
    CHECK(after.moveFavorites({two.id}, L"") && after.favoriteFile(two.id) == base / L"同名.md");
    CHECK(after.syncFavorites(changed) && !changed && after.items().size() == 2);
    std::printf("PASS %d favorite sync checks\n", checks);
    return 0;
} catch (const std::exception& error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
}

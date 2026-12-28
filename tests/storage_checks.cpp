#include "test_support.h"
#include "../src/clipboard.h"
#include "../src/favorites.h"
#include "../src/store.h"
#include "../src/history_writer.h"
#include "../src/note_snapshot.h"
#include "../src/note_watch.h"
#include <winsqlite/winsqlite3.h>
#include <algorithm>
#include <cstring>
#include <shellapi.h>
#include <shlobj.h>

namespace qa {
using namespace clipnest;

static Clip note(std::wstring title, std::wstring text, bool pinned = true) {
    Clip clip;
    clip.title = std::move(title);
    clip.kind = Kind::Markdown;
    clip.text = std::move(text);
    clip.pinned = pinned;
    return clip;
}

static Clip lookup(const Store& db, uint64_t id) {
    for (const auto& c : db.items()) if (c.id == id) return c;
    throw std::runtime_error("missing test clip");
}

static void noteChanges(const fs::path& path) {
    Store db(path);
    CHECK(db.open());
    const auto root = db.favoritesFolder();
    const auto group = root / L"docs";
    CHECK(fs::create_directories(group));
    for (int i = 0; i < 100; ++i) writeFile(group / (std::to_wstring(i) + L".md"), "old");
    auto scan = scanNotes(root);
    CHECK(scan.index && scan.inspected == 100 && !scan.incremental);
    bool changed = false;
    CHECK(db.syncFavorites(changed, false, &scan) && changed && db.items().size() == 100);
    const auto id = db.items().front().id;
    const auto file = db.favoriteFile(id);
    const auto relative = file.lexically_relative(root);
    NoteWatch watch;
    watch.open(root);
    CHECK(watch.active() && !watch.poll());
    const auto event = [&] {
        const auto until = GetTickCount64() + 3000;
        while (!watch.signalled() && GetTickCount64() < until) Sleep(2);
        return watch.poll();
    };
    auto never = [] { return false; };
    writeFile(file, "updated");
    auto modified = event();
    CHECK(modified && modified->count(relative));
    auto single = scanNotes(root, scan.index, *modified, never);
    CHECK(single.incremental && single.inspected == 1 && single.bodies.size() == 1);
    CHECK(db.syncFavorites(changed, false, &single) && changed && db.lastRowsRead() == 1);
    CHECK(lookup(db, id).text == L"updated");
    writeFile(file, "stale edit");
    auto stale = scanNotes(root, single.index, {relative}, never);
    writeFile(file, "newest edition");
    CHECK(!db.syncFavorites(changed, false, &stale) && !changed && lookup(db, id).text == L"updated");
    auto fresh = scanNotes(root, single.index, {relative}, never);
    CHECK(db.syncFavorites(changed, false, &fresh) && lookup(db, id).text == L"newest edition");
    while (watch.signalled()) watch.poll();
    fs::rename(file, root / L"moved.md");
    const auto renamed = event();
    CHECK(renamed && renamed->empty());
    auto full = scanNotes(root, fresh.index, *renamed, never);
    CHECK(full.index && !full.incremental && full.inspected == 100);
    CHECK(db.syncFavorites(changed, false, &full) && db.items().size() == 100);
    CHECK(lookup(db, id).title == L"moved" && lookup(db, id).group.empty());
    auto cancelled = scanNotes(root, {}, {}, [] { return true; });
    CHECK(!cancelled.index && !db.syncFavorites(changed, false, &cancelled) && db.items().size() == 100);
    CHECK(!db.pendingRemovals() && db.heldCount() == 0);
    watch.close();
    CHECK(!watch.active());
}

static void writerQueue(const fs::path& path) {
    Store db(path);
    CHECK(db.open());
    auto saved = note(L"protected", L"do not remove");
    saved.copied = 10;
    CHECK(db.add(saved, makeTextPayload(saved.text)));
    const auto name = db.favoriteFile(1);
    const auto stamp = fs::last_write_time(name);
    auto item = note(L"old", L"old", false);
    item.copied = 100;
    for (int i = 0; i < 288; ++i) CHECK(db.add(item, makeTextPayload(item.text)));

    HistoryWriter writer;
    const auto submit = [&](int i) {
        auto seq = std::to_wstring(i);
        auto clip = note(seq, seq, false);
        clip.copied = 200 + i;
        auto data = makeTextPayload(seq);
        CHECK(writer.submit(nullptr, WM_APP, path, clip, data));
    };
    for (int i = 0; i < 24; ++i) submit(i);
    submit(23);
    const auto changes = writer.collect(true);
    CHECK(changes.saved == 25 && !changes.failed && !changes.changes.full);
    CHECK(db.applyChanges(changes.changes) && db.lastRowsRead() == 24);
    CHECK(db.items().size() == 301 && !db.find(2) && db.find(14));
    auto newest = lookup(db, 313);
    CHECK(newest.text == L"23");
    newest.source = manualSource;
    CHECK(db.update(newest));
    submit(23);
    submit(24);
    // The writer must finish all accepted snapshots, including on immediate exit.
    writer.stop();
    const auto finalBatch = writer.collect();
    CHECK(finalBatch.saved == 2 && !finalBatch.failed);
    Store reopened(path);
    CHECK(reopened.open() && reopened.items().size() == 301);
    CHECK(lookup(reopened, 313).source == manualSource && lookup(reopened, 314).text == L"24");
    CHECK(lookup(reopened, 1).pinned && fs::last_write_time(name) == stamp);
    auto data = makeTextPayload(item.text);
    CHECK(!writer.submit(nullptr, WM_APP, path, item, data) && plainText(data) == L"old");
}

static void longBody(const fs::path& path) {
    Store db(path);
    CHECK(db.open());
    const auto body = std::wstring(383, L'测') + L"🌤 后半部 TEXT" + std::wstring(18000, L'字') + L"END";
    auto original = note(L"长文", body, false);
    CHECK(db.capture(original, makeTextPayload(body)));
    auto row = lookup(db, 1);
    CHECK(row.abbreviated && row.text.size() == 383 && !IS_HIGH_SURROGATE(row.text.back()));
    row.pinned = true;
    row.group = L"示例";
    CHECK(db.update(row));
    row.title = L"新标题";
    row.tags = L"保留";
    CHECK(db.update(row));
    Clip detail;
    std::wstring file;
    CHECK(db.readPreview(1, detail) && detail.text == body.substr(0, 16384) && detail.tags == row.tags);
    CHECK(readNote(db.favoriteFile(1), file) && file == body);
    Payload stored;
    CHECK(db.load(1, stored) && plainText(stored) == body);
    CHECK(db.exportLibrary(path / L"full.cnl"));
    Store copy(path / L"copy");
    CHECK(copy.open() && copy.importLibrary(path / L"full.cnl"));
    CHECK(copy.readPreview(1, detail) && detail.text == body.substr(0, 16384));
    CHECK(copy.load(1, stored) && plainText(stored) == body);
}

static void rollback(const fs::path& root) {
    CHECK(fs::create_directory(root));
    auto clip = note(L"草稿", L"draft");
    const auto file = root / L"one.md", other = root / L"two.md";
    writeFile(file, "initial");
    {
        NoteChanges pending(root);
        CHECK(pending.update(file, L"initial", L"replacement"));
        CHECK(pending.rename(file, other));
        CHECK(!fs::exists(file));
    }
    CHECK(!fs::exists(other) && readFile(file) == "initial");
    {
        NoteChanges pending(root);
        CHECK(pending.update(file, L"initial", L"new"));
        CHECK(pending.create(other, clip, makeTextPayload(clip.text)));
        writeFile(file, "saved outside");
        writeFile(other, "external replacement");
    }
    CHECK(readFile(file) == "saved outside" && readFile(other) == "external replacement");
    bool kept = false;
    for (const auto& entry : fs::directory_iterator(root))
        if (entry.path().extension() == L".tmp" && readFile(entry.path()) == "initial") kept = true;
    CHECK(kept);
}

static void newestSource(const fs::path& root) {
    Store store(root);
    CHECK(store.open());
    auto clip = note(L"模板", L"{{date}}", false);
    clip.source = manualSource;
    CHECK(store.add(clip, makeTextPayload(clip.text)));
    auto browser = note(L"网页", clip.text, false);
    browser.source = L"msedge.exe";
    uint64_t saved = 0;
    CHECK(store.capture(browser, makeTextPayload(browser.text), &saved));
    CHECK(saved == 1 && store.find(1)->source == manualSource);
    browser.text = L"网页正文 {{date}}";
    CHECK(store.capture(browser, makeTextPayload(browser.text), &saved));
    CHECK(saved == 2 && store.find(2)->source == L"msedge.exe" && store.find(1)->source == manualSource);
}

static void openingKeys(const fs::path& root) {
    Store store(root);
    CHECK(store.open());
    const auto defaults = store.openHotkeys();
    CHECK(hotkeyName(defaults[0]) == L"Ctrl+Alt+V" && hotkeyName(defaults[1]) == L"Ctrl+Alt+F");
    CHECK(!store.saveOpenHotkeys({defaults[1], defaults[1]}));
    CHECK(!store.saveOpenHotkeys({{{MOD_CONTROL, 'V'}, {MOD_ALT, 'F'}}}));
    CHECK(!store.saveOpenHotkeys({{{0, 'A'}, {MOD_ALT, 'F'}}}));
    CHECK(!store.saveOpenHotkeys({{{MOD_CONTROL | MOD_ALT | MOD_SHIFT, VK_F9}, {MOD_ALT, 'F'}}}));
    CHECK(store.saveOpenHotkeys({{{MOD_WIN | MOD_SHIFT, 'V'}, {0, VK_F8}}}));
    CHECK(hotkeyName(store.openHotkeys()[0]) == L"Win+Shift+V" && hotkeyName(store.openHotkeys()[1]) == L"F8");
    CHECK(store.saveOpenHotkeys(defaultOpenKeys));
    CHECK(store.openHotkeys()[0].id() == defaults[0].id() && store.openHotkeys()[1].id() == defaults[1].id());
}

static void favoriteView(const fs::path& root) {
    {
        Store store(root);
        CHECK(store.open());
        const auto initial = store.favoriteView();
        CHECK(initial.group.empty() && !initial.rootOnly && !initial.selected && !initial.top);
        CHECK(store.saveFavoriteView({L"", true}));
        CHECK(store.favoriteView().rootOnly);
        CHECK(store.saveFavoriteView({L"快捷键\\编辑器", false, 12345678901ULL, 17, 5, 412}));
        CHECK(!store.saveFavoriteView({L"..\\bad", false}));
    }
    Store reopened(root);
    CHECK(reopened.open());
    const auto view = reopened.favoriteView();
    CHECK(view.group == L"快捷键\\编辑器" && !view.rootOnly && view.selected == 12345678901ULL);
    CHECK(view.top == 17 && view.offset == 5 && view.preview == 412);
    CHECK(reopened.items().empty() && !fs::exists(reopened.favoritesFolder()));
}

static void favoritePins(const fs::path& root) {
    {
        Store db(root);
        CHECK(db.open() && db.favoritePins().empty());
        auto a = note(L"快捷键", L"original"), b = note(L"历史", L"ordinary", false);
        CHECK(db.add(a, makeTextPayload(a.text)) && db.add(b, makeTextPayload(b.text)));
        CHECK(!db.setFavoritePin(2, true) && !db.setFavoritePin(99, true));
        const auto path = db.favoriteFile(1);
        const auto stamp = fs::last_write_time(path);
        CHECK(db.setFavoritePin(1, true) && db.setFavoritePin(1, true));
        CHECK(db.favoritePins() == std::set<uint64_t>{1});
        CHECK(db.setFavoritePin(1, false) && db.favoritePins().empty() && lookup(db, 1).pinned);
        CHECK(db.setFavoritePin(1, true));
        CHECK(db.favoriteFile(1) == path && readFile(path) == "original" && fs::last_write_time(path) == stamp);
        a = lookup(db, 1);
        a.text = L"edited";
        CHECK(db.replace(a, makeTextPayload(a.text)));
        a.title = L"重命名";
        CHECK(db.update(a) && db.favoritePins().count(1) && readFile(db.favoriteFile(1)) == "edited");
    }
    Store db(root);
    CHECK(db.open() && db.favoritePins() == std::set<uint64_t>{1});
    auto clip = lookup(db, 1);
    clip.pinned = false;
    CHECK(db.update(clip) && db.favoritePins().empty() && !db.setFavoritePin(1, true));
    CHECK(lookup(db, 1).text == L"edited");
    clip.pinned = true;
    CHECK(db.update(clip) && db.favoritePins().empty());
    CHECK(db.setFavoritePin(1, true) && db.erase(1) && db.favoritePins().empty());
}

static void retention(const fs::path& root) {
    Store store(root);
    CHECK(store.open());
    uint64_t saved = 0;
    auto clip = note(L"模板", L"{{date}}", false);
    clip.source = manualSource;
    clip.copied = 2;
    CHECK(store.add(clip, makeTextPayload(clip.text), &saved) && saved == 1);
    clip.source = L"editor.exe";
    CHECK(store.capture(clip, makeTextPayload(clip.text), &saved) && saved == 1);
    CHECK(store.items().size() == 1 && store.items()[0].source == manualSource);
    CHECK(store.saveShortcut(1, 1) && store.saveShortcut(2, 1));
    CHECK(!store.saveShortcut(0, 1) && !store.saveShortcut(10, 1));
    CHECK(!store.saveShortcut(1, 9999) && store.shortcut(1) == 1);
    auto rich = note(L"格式", L"original");
    rich.kind = Kind::RichText;
    rich.copied = 1;
    auto formats = makeTextPayload(rich.text);
    formats.push_back({Format::Rtf, {'{','\\','r','t','f','1','}',0}});
    CHECK(store.add(rich, formats));
    clip = note(L"普通", L"history", false);
    for (int i = 0; i != 300; ++i) {
        clip.copied = 10 + i;
        CHECK(store.add(clip, makeTextPayload(clip.text)));
    }
    CHECK(store.shortcut(1) == 1 && store.items().size() == 302);
    CHECK(store.saveShortcut(1, 0) && store.shortcut(2) == 1 && store.items().size() == 302);
    CHECK(store.saveShortcut(2, 0) && store.items().size() == 301);
    Payload content;
    CHECK(!store.load(1, content));
    rich = lookup(store, 2);
    rich.kind = Kind::Markdown;
    rich.text = L"edited";
    CHECK(store.replace(rich, makeTextPayload(rich.text), true));
    CHECK(store.load(2, content) && plainText(content) == L"edited");
    const auto old = std::find_if(store.items().begin(), store.items().end(),
        [](const Clip& c) { return c.kind == Kind::RichText; });
    CHECK(old != store.items().end() && !old->pinned && store.load(old->id, content));
    CHECK(plainText(content) == L"original" && content.size() == 2 && content[1].bytes == formats[1].bytes);
    clip.copied = 3;
    CHECK(store.capture(clip, makeTextPayload(L"new"), &saved));
    CHECK(saved != store.items().front().id && store.load(saved, content) && plainText(content) == L"new");
    CHECK(!store.capture(clip, {}, &saved) && saved == 0);
}

static void deletion(const fs::path& root) {
    Store store(root);
    CHECK(store.open());
    auto a = note(L"原稿", L"original"), b = note(L"复核", L"second");
    CHECK(store.add(a, makeTextPayload(a.text)) && store.add(b, makeTextPayload(b.text)));
    const auto first = store.favoriteFile(1), second = store.favoriteFile(2);
    CHECK(store.saveShortcut(2, 1));
    CHECK(!store.moveFavorites({1, 1}, L""));
    CHECK(!store.eraseMany({}) && !store.eraseMany({1, 1}) && !store.eraseMany({1, 9}));
    CHECK(store.items().size() == 2 && readFile(first) == "original" && store.shortcut(2) == 1);
    const auto lock = CreateFileW(second.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(!store.eraseMany({1,2}));
    CloseHandle(lock);
    CHECK(store.items().size() == 2 && readFile(first) == "original" && readFile(second) == "second");
    writeFile(second, "changed outside");
    CHECK(!store.eraseMany({1,2}));
    CHECK(store.items().size() == 2 && readFile(first) == "original" && readFile(second) == "changed outside");
    CHECK(store.shortcut(2) == 1);
    auto stale = lookup(store, 2);
    stale.text = L"stale editor";
    CHECK(!store.replace(stale, makeTextPayload(stale.text)) && readFile(second) == "changed outside");
    bool changed = false;
    CHECK(store.syncFavorites(changed) && changed && lookup(store, 2).text == L"changed outside");
    CHECK(store.eraseMany({1,2}) && store.items().empty() && !store.shortcut(2));
    CHECK(!fs::exists(first) && !fs::exists(second));
}

static void archives(const fs::path& root) {
    const auto backup = root / L"notes.clipnest";
    Store original(root / L"source"), imported(root / L"destination");
    CHECK(original.open() && imported.open());
    auto a = note(L"日记 🌿", L"明日 📚\n\n## 笔记\n- 任务一\n- 任务二");
    a.group = L"项目\\资料";
    a.keyword = L"abc";
    a.tags = L"工作";
    auto b = note(L"other", L"", true);
    CHECK(original.add(a, makeTextPayload(a.text)));
    CHECK(original.add(b, makeTextPayload(b.text)));
    CHECK(!original.exportLibrary(root / L"source/clipnest.sqlite3"));
    CHECK(!original.exportLibrary(root / L"source/clipnest.sqlite3-wal"));
    const auto protectedNote = original.favoriteFile(1);
    const auto beforeExport = readFile(protectedNote);
    CHECK(!original.exportLibrary(protectedNote) && readFile(protectedNote) == beforeExport);
    CHECK(!original.exportLibrary(protectedNote.wstring() + L". "));
    CHECK(!original.exportLibrary(protectedNote.wstring() + L":backup"));
    CHECK(!original.exportLibrary(original.favoritesFolder() / L"cover.PNG"));
    CHECK(!original.exportLibrary(root / L"source/CLIPNEST.SQLITE3-SHM."));
    CHECK(!original.exportLibrary(root / L"missing/nonexistent.clipnest"));
    CHECK(readFile(protectedNote) == beforeExport);
    CHECK(original.exportLibrary(backup));
    const auto bytes = readFile(backup);
    const auto bad = root / L"invalid.copipop";
    const auto reject = [&](std::string corrupt) {
        writeFile(bad, corrupt);
        CHECK(!imported.importLibrary(bad));
        CHECK(imported.items().empty());
        CHECK(!fs::exists(imported.favoritesFolder()) || fs::is_empty(imported.favoritesFolder()));
    };
    reject({});
    reject(bytes + "extra");
    reject(bytes.substr(0, bytes.size() - 1));
    auto malformed = bytes;
    malformed.back() = 'X'; // Last payload lacks its UTF-16 terminator.
    reject(malformed);
    malformed = bytes;
    CHECK(malformed.size() > 28);
    malformed[26] = malformed[27] = 0; // NUL in the first title.
    reject(malformed);
    malformed = bytes;
    malformed[8] = malformed[9] = static_cast<char>(0xff);
    reject(malformed);
    CHECK(imported.importLibrary(backup) && imported.items().size() == 2);
    CHECK(imported.importLibrary(backup) && imported.items().size() == 2);
    auto x = lookup(imported, 1);
    CHECK(x.title == a.title && x.group == a.group && x.tags == a.tags && x.keyword == a.keyword);
    Payload data;
    CHECK(imported.load(1, data) && plainText(data) == a.text);
    CHECK(imported.load(2, data) && plainText(data).empty());
    CHECK(imported.exportLibrary(root / L"roundtrip.copipop"));
    CHECK(readFile(root / L"roundtrip.copipop") == bytes);
}

static void externalEdits(const fs::path& root) {
    Store db(root / L"db");
    CHECK(db.open());
    bool changed = false;
    CHECK(db.syncFavorites(changed) && !changed);
    const auto folder = db.favoritesFolder();
    CHECK(!db.changeFavoritesFolder(folder / L"not-created") && !fs::exists(folder / L"not-created"));
    auto a = note(L"first", L"one");
    auto b = note(L"second", L"two");
    CHECK(db.add(a, makeTextPayload(a.text)) && db.add(b, makeTextPayload(b.text)));
    const auto first = db.favoriteFile(1), second = db.favoriteFile(2);
    CHECK(db.syncFavorites(changed) && !changed);
    const auto originalTime = fs::last_write_time(first);
    writeFile(first, "ONE");
    fs::last_write_time(first, originalTime);
    CHECK(db.syncFavorites(changed, true) && changed && lookup(db, 1).text == L"ONE");
    CHECK(db.syncFavorites(changed) && !changed);
    CHECK(db.saveShortcut(4, 1));
    CHECK(db.setFavoritePin(1, true) && db.setFavoritePin(2, true));
    fs::rename(first, folder / L"swap.tmp");
    fs::rename(second, first);
    fs::rename(folder / L"swap.tmp", second);
    Payload content;
    CHECK(db.load(1, content) && plainText(content) == L"ONE");
    writeFile(second, "after moving");
    CHECK(db.syncFavorites(changed) && changed);
    CHECK(db.favoriteFile(1) == second && db.favoriteFile(2) == first && db.shortcut(4) == 1);
    CHECK(db.favoritePins().size() == 2);
    CHECK(lookup(db, 1).title == L"second" && lookup(db, 1).text == L"after moving");
    CHECK(lookup(db, 2).title == L"first" && lookup(db, 2).text == L"two");
    CHECK(db.syncFavorites(changed, true) && !changed);
    CHECK(fs::remove(first));
    fs::rename(second, first); // rename over the reserved name of a missing favorite
    CHECK(!db.syncFavorites(changed) && !changed && db.pendingRemovals());
    CHECK(db.load(2, content) && plainText(content) == L"two");
    Sleep(1600);
    CHECK(db.syncFavorites(changed) && changed && !db.pendingRemovals());
    CHECK(!lookup(db, 2).pinned && lookup(db, 1).title == L"first" && db.favoriteFile(1) == first);
    CHECK(db.favoritePins() == std::set<uint64_t>{1});
    CHECK(db.items().size() == 2 && db.shortcut(4) == 1);
    fs::rename(folder, root / L"offline");
    CHECK(!db.syncFavorites(changed) && !fs::exists(folder) && lookup(db, 1).pinned);
    fs::rename(root / L"offline", folder);
    CHECK(db.syncFavorites(changed) && !changed);
}

static void attachments(const fs::path& root) {
    Store db(root / L"db");
    CHECK(db.open());
    auto picture = note(L"截图", L"");
    picture.kind = Kind::Image;
    picture.group = L"收集";
    BITMAPINFOHEADER header{};
    header.biSize = sizeof header;
    header.biWidth = 1; header.biHeight = 1; header.biBitCount = 32; header.biPlanes = 1;
    std::vector<uint8_t> dib(sizeof header + 4, 0x7f);
    std::memcpy(dib.data(), &header, sizeof header);
    CHECK(db.add(picture, {{Format::Dib, dib}}));
    auto ref = note(L"文件", L"C:\\example.txt");
    ref.kind = Kind::Files;
    DROPFILES drop{};
    drop.pFiles = sizeof drop;
    drop.fWide = TRUE;
    std::vector<uint8_t> names(sizeof drop + (ref.text.size() + 2) * sizeof(wchar_t));
    std::memcpy(names.data(), &drop, sizeof drop);
    std::memcpy(names.data() + sizeof drop, ref.text.data(), ref.text.size() * sizeof(wchar_t));
    CHECK(db.add(ref, {{Format::Files, names}}));
    bool changed = false;
    CHECK(db.syncFavorites(changed));
    const auto before = db.favoritesFolder();
    const auto png = before / L"assets/CopiPop-1.png";
    const auto image = readFile(png);
    CHECK(image.size() > 32 && image.substr(1,3) == "PNG");
    CHECK(db.changeFavoritesFolder(root / L"new") && db.syncFavorites(changed));
    CHECK(db.changeFavoritesFolder(before) && db.syncFavorites(changed) && db.items().size() == 2);
    CHECK(db.favoriteFile(1).filename() == L"截图.md" && db.favoriteFile(2).filename() == L"文件.md");
    CHECK(readFile(png) == image && readFile(db.favoriteFile(1)).find("../assets/") != std::string::npos);
    auto moved = lookup(db, 1);
    moved.group.clear();
    CHECK(db.update(moved) && readFile(db.favoriteFile(1)).find("../assets/") == std::string::npos);
    CHECK(db.eraseMany({1, 2}) && !fs::exists(png));
    CHECK(fs::exists(root / L"new/assets/CopiPop-1.png"));
}

static void groupRelocation(const fs::path& root) {
    Store db(root);
    bool changed = false;
    CHECK(db.open() && db.syncFavorites(changed));
    CHECK(db.createGroup(L"A\\nested") && db.createGroup(L"B"));
    const auto& folder = db.favoritesFolder();
    const auto child = fs::path(L"nested") / (std::wstring(34, L'x') + L".md");
    const auto notePath = folder / L"A" / child;
    writeFile(notePath, "keep");
    CHECK(db.syncFavorites(changed) && changed && db.items().size() == 1);
    CHECK(!db.renameGroup(L"A", L"B") && !db.renameGroup(L"A", L"B\\other"));
    const auto prefix = folder.native().size() + 1;
    CHECK(prefix + child.native().size() + 3 < MAX_PATH);
    const auto name = std::wstring(MAX_PATH - prefix - 24, L'r');
    CHECK((folder / name).native().size() < MAX_PATH);
    CHECK((folder / name / child).native().size() >= MAX_PATH);
    CHECK(!db.renameGroup(L"A", name) && readFile(notePath) == "keep");
    CHECK(db.renameGroup(L"A", L"renamed") && db.syncFavorites(changed) && changed);
    CHECK(lookup(db, 1).group == L"renamed\\nested" && readFile(db.favoriteFile(1)) == "keep");
    CHECK(db.moveGroup(L"renamed", L"B") && db.syncFavorites(changed) && changed);
    CHECK(lookup(db, 1).group == L"B\\renamed\\nested" && readFile(db.favoriteFile(1)) == "keep");
}

static void recovery(const fs::path& root) {
    Store db(root);
    CHECK(db.open());
    auto clip = note(L"工作", L"first");
    clip.group = L"工作\\文档";
    clip.tags = L"常用";
    clip.copied = 1;
    CHECK(db.add(clip, makeTextPayload(clip.text)));
    CHECK(db.setFavoritePin(1, true) && db.saveShortcut(6, 1));
    const auto path = db.favoriteFile(1);
    auto removed = lookup(db, 1);
    removed.pinned = false;
    CHECK(db.update(removed) && !fs::exists(path));
    auto entries = db.recoveryItems();
    CHECK(entries.size() == 1 && entries[0].kind == RecoveryKind::Removed && !entries[0].hidden);
    CHECK(!lookup(db, 1).pinned && db.shortcut(6) == 1);
    writeFile(path, "other content");
    CHECK(!db.recoverFavorites(entries) && readFile(path) == "other content");
    fs::remove(path);
    CHECK(db.recoverFavorites(entries) && db.favoriteFile(1) == path);
    CHECK(db.favoritePins().count(1) && db.shortcut(6) == 1 && lookup(db, 1).tags == clip.tags);
    CHECK(db.erase(1) && db.items().empty() && !db.shortcut(6));
    entries = db.recoveryItems();
    CHECK(entries.size() == 1 && entries[0].hidden);
    CHECK(db.add(note(L"another", L"other", false), makeTextPayload(L"other")));
    CHECK(db.saveShortcut(6, 2));
    CHECK(db.recoverFavorites(entries) && lookup(db, 1).group == clip.group && db.favoritePins().count(1));
    CHECK(db.shortcut(6) == 2 && readFile(path) == "first");
    bool changed = false;
    for (int i = 0; i < 5; ++i) {
        writeFile(path, "edit" + std::to_string(i));
        CHECK(db.syncFavorites(changed, true) && changed);
    }
    entries = db.recoveryItems();
    CHECK(entries.size() == 3 && entries.front().kind == RecoveryKind::Version);
    writeFile(path, "outside");
    CHECK(!db.recoverFavorites({entries.front()}) && readFile(path) == "outside");
    writeFile(path, "edit4");
    CHECK(db.recoverFavorites({entries.front()}) && readFile(path) == "edit3");
    CHECK(lookup(db, 1).text == L"edit3" && db.recoveryItems().size() == 3);
    CHECK(db.recoverFavorites({db.recoveryItems().front()}) && readFile(path) == "edit4");
    CHECK(db.saveShortcut(6, 1));
    fs::rename(path, root / L"offline.md");
    CHECK(db.syncFavorites(changed) && db.pendingRemovals());
    Sleep(1550);
    CHECK(db.syncFavorites(changed) && !lookup(db, 1).pinned);
    writeFile(root / L"offline.md", "edited while out");
    fs::rename(root / L"offline.md", path);
    CHECK(db.syncFavorites(changed) && lookup(db, 1).text == L"edited while out");
    CHECK(db.items().size() == 2 && db.favoritePins().count(1) && db.shortcut(6) == 1);
    CHECK(db.syncFavorites(changed) && !changed);
}

static void restoredHistory(const fs::path& path) {
    {
        Store db(path);
        CHECK(db.open());
        auto item = note(L"title", L"older", false);
        for (int i = 1; i <= 300; ++i) {
            item.copied = i;
            CHECK(db.add(item, makeTextPayload(item.text)));
        }
    }
    const auto mark = [&](const char* sql) {
        sqlite3* raw = nullptr;
        CHECK(sqlite3_open_v2((path / L"clipnest.sqlite3").u8string().c_str(), &raw,
                              SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
        CHECK(sqlite3_exec(raw, sql, nullptr, nullptr, nullptr) == SQLITE_OK);
        CHECK(sqlite3_close(raw) == SQLITE_OK);
    };
    mark("INSERT INTO recovered_history(clip_id) VALUES(1),(2);");
    {
        Store check(path);
        CHECK(check.open());
        for (int i = 0; i < 3; ++i) CHECK(check.add(note(L"new", L"more", false), makeTextPayload(L"more")));
        CHECK(check.items().size() == 302 && check.find(1) && check.find(2) && !check.find(3));
        CHECK(check.erase(2) && !check.find(2));
    }
    mark("UPDATE recovered_history SET restored=0;");
    Store expired(path);
    CHECK(expired.open() && expired.find(1) && expired.items().size() == 301);
    CHECK(expired.add(note(L"new", L"latest", false), makeTextPayload(L"latest")));
    CHECK(expired.items().size() == 300 && !expired.find(1));
}

static void recoveryLifecycle(const fs::path& path) {
    {
        Store db(path);
        CHECK(db.open());
        auto original = note(L"before", L"original");
        original.group = L"folder";
        CHECK(db.add(original, makeTextPayload(original.text)));
        CHECK(db.setFavoritePin(1, true) && db.saveShortcut(1, 1));
        const auto file = db.favoriteFile(1);
        CHECK(db.toggleFavorite(1) && !fs::exists(file));
        auto edited = lookup(db, 1);
        edited.text = L"modified in history";
        CHECK(db.replace(edited, makeTextPayload(edited.text)));
        CHECK(db.toggleFavorite(1) && db.favoriteFile(1) == file && db.favoritePins().count(1));
        CHECK(readFile(file) == "modified in history" && db.recoveryItems().size() == 1);
        CHECK(db.recoverFavorites(db.recoveryItems()) && readFile(file) == "original");
        CHECK(db.toggleFavorite(1) && db.saveShortcut(1, 0) && db.saveShortcut(2, 1));
        CHECK(db.erase(1) && !db.shortcut(2));
        CHECK(db.recoverFavorites({db.recoveryItems().front()}));
        CHECK(!db.shortcut(1) && db.shortcut(2) == 1 && db.favoriteFile(1) == file);
        CHECK(db.erase(1));
        CHECK(db.add(note(L"visible", L"keep"), makeTextPayload(L"keep")) && db.toggleFavorite(2));
        CHECK(db.add(note(L"kept", L"recent"), makeTextPayload(L"recent")) && db.erase(3));
        CHECK(db.add(note(L"still pinned", L"pinned"), makeTextPayload(L"pinned")));
        auto pinned = lookup(db, 4);
        pinned.text = L"new pinned";
        CHECK(db.replace(pinned, makeTextPayload(pinned.text)));
    }
    // Advance only the fixtures' timestamps. No system clock changes.
    sqlite3* raw = nullptr;
    CHECK(sqlite3_open_v2((path / L"clipnest.sqlite3").u8string().c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK);
    CHECK(sqlite3_exec(raw, "UPDATE favorite_trash SET removed=strftime('%s','now','-31 days') WHERE clip_id<3;"
                            "UPDATE favorite_versions SET saved=strftime('%s','now','-31 days');",
                       nullptr, nullptr, nullptr) == SQLITE_OK);
    CHECK(sqlite3_close(raw) == SQLITE_OK);
    Store reopened(path);
    CHECK(reopened.open() && reopened.items().size() == 2);
    CHECK(!reopened.find(1) && !reopened.find(3) && lookup(reopened, 2).text == L"keep");
    CHECK(reopened.recoveryItems().size() == 1 && reopened.recoveryItems().front().clip == 3);
    CHECK(reopened.recoverFavorites(reopened.recoveryItems()));
    CHECK(lookup(reopened, 3).pinned && lookup(reopened, 4).text == L"new pinned");
}

static void bulkRecovery(const fs::path& root) {
    bool changed = false;
    const auto group = root / L"Favorites" / L"bulk";
    {
        Store db(root);
        CHECK(db.open() && db.syncFavorites(changed) && db.createGroup(L"bulk"));
        for (int i = 0; i < 301; ++i) writeFile(group / (std::to_wstring(i) + L".md"), std::to_string(i));
        CHECK(db.syncFavorites(changed) && db.items().size() == 301);
        auto history = note(L"history", L"ordinary", false);
        for (int i = 0; i < 300; ++i) CHECK(db.add(history, makeTextPayload(history.text)));
        CHECK(db.lastRowsRead() == 1);
        CHECK(db.setFavoritePin(1, true) && db.saveShortcut(4, 1));
        fs::rename(group, root / L"offline");
        CHECK(db.syncFavorites(changed) && changed && db.heldCount() == 301);
        CHECK(db.items().size() == 601 && lookup(db, 1).pinned);
        CHECK(db.syncFavorites(changed) && !changed && db.heldCount() == 301);
    }
    Store db(root);
    CHECK(db.open() && db.heldCount() == 301);
    fs::rename(root / L"offline", group);
    CHECK(db.syncFavorites(changed) && db.heldCount() == 0 && db.items().size() == 601);
    fs::rename(group, root / L"offline");
    CHECK(db.syncFavorites(changed) && db.heldCount() == 301);
    auto held = db.recoveryItems();
    CHECK(held.size() == 301 && held.front().kind == RecoveryKind::Missing);
    CHECK(db.recoverFavorites({held.front()}) && fs::exists(db.favoriteFile(held.front().clip)));
    CHECK(db.heldCount() == 300 && db.syncFavorites(changed));
    CHECK(db.recoverFavorites(db.recoveryItems(), true));
    CHECK(db.heldCount() == 0 && db.items().size() == 601 && db.recoveryItems().size() == 300);
    for (uint64_t i = 1; i <= 601; ++i) CHECK(db.find(i));
    const auto firstGeneration = lookup(db, 1).revision;
    CHECK(db.capture(note(L"new", L"different", false), makeTextPayload(L"different")));
    CHECK(db.lastRowsRead() == 1 && lookup(db, 1).revision == firstGeneration);
    CHECK(!db.find(302) && db.find(602));
    CHECK(db.capture(note(L"newest", L"different", false), makeTextPayload(L"different")));
    CHECK(db.lastRowsRead() == 1 && db.items().front().id == 602);
    for (uint64_t i = 1; i <= 301; ++i) CHECK(db.find(i));
    CHECK(db.items().size() == 601);
    CHECK(db.recoverFavorites({db.recoveryItems().back()}));
    CHECK(db.shortcut(4) == 1 && db.favoritePins().count(1));
}

void storageTests(const fs::path& root) {
    {
        const auto folder = root / L"privacy";
        PrivacyPolicy policy;
        CHECK(parseExclusions(L"Editor.exe, EDITOR.EXE;  My App.exe",policy.excluded));
        CHECK(policy.blocks(L"editor.exe") && policy.blocks(L"my APP.exe") && policy.blocks(L""));
        CHECK(!policy.blocks(L"noteditor.exe") && !parseExclusions(L"*.exe",policy.excluded));
        CHECK(sensitiveText(L"例子 密码：示例") && sensitiveText(std::wstring(4093,L' ') + L"验证码 1234"));
        CHECK(sensitiveText(L" 123456 ") && !sensitiveText(L"今天 2026-12-28"));
        CHECK(noteFileName(L"password=example", 40, 1).find(L"example") == std::wstring::npos);
        Store db(folder);
        CHECK(db.open());
        auto value = makeTextPayload(L"before");
        value.push_back({Format::NoCloud,{0,0,0,0}});
        CHECK(db.add(note(L"test", L"before"), value));
        CHECK(db.replace(lookup(db,1),makeTextPayload(L"before"),false));
        Payload copy;
        CHECK(db.load(1,copy) && copy.size()==2 && copy.back().format==Format::NoCloud);
        restrictClipboard(copy);
        CHECK(!db.add(note(L"private",L"before"),copy));
    }
    {
        Store db(root / L"retention-policy");
        CHECK(db.open() && db.privacy().active() && !db.privacy().days);
        auto addCapture = [&](const wchar_t* value) {
            uint64_t id = 0;
            CHECK(db.capture(note(value,value,false), makeTextPayload(value), &id));
            return id;
        };
        const auto existing = addCapture(L"old");
        PrivacyPolicy config;
        config.days = 7;
        config.pausedUntil = std::time(nullptr)+60;
        config.excluded = L"editor.exe";
        CHECK(db.savePrivacy(config));
        CHECK(db.privacy().days == 7 && !db.privacy().active() && db.privacy().blocks(L"Editor.EXE"));
        config.pausedUntil = 0;
        CHECK(db.savePrivacy(config));
        CHECK(addCapture(L"old") == existing);
        const auto recent = addCapture(L"recent");
        const auto favorite = addCapture(L"favorite");
        CHECK(db.toggleFavorite(favorite));
        const auto slot = addCapture(L"slot");
        CHECK(db.saveShortcut(2,slot));
        int count = -1;
        CHECK(db.expireHistory(std::time(nullptr)+86400,count) && !count);
        CHECK(db.expireHistory(std::time(nullptr)+86400*8,count) && count==1);
        CHECK(!db.find(recent) && db.find(existing) && db.find(favorite) && db.find(slot));
        const auto cancelled = addCapture(L"cancelled");
        config.days = 0;
        CHECK(db.savePrivacy(config) && db.expireHistory(std::time(nullptr)+86400*8,count) && !count);
        CHECK(db.find(cancelled));
    }
    noteChanges(root / L"changes");
    writerQueue(root / L"writer");
    longBody(root / L"long");
    recovery(root / L"recovery");
    restoredHistory(root / L"restored-history");
    recoveryLifecycle(root / L"expiration");
    bulkRecovery(root / L"mass");
    newestSource(root / L"sources");
    favoriteView(root / L"favorite-view");
    favoritePins(root / L"favorite-pins");
    openingKeys(root / L"opening-keys");
    rollback(root / L"rollback");
    retention(root / L"history");
    deletion(root / L"batch");
    archives(root / L"backup");
    externalEdits(root / L"external");
    attachments(root / L"assets");
    groupRelocation(root / L"relocate");
}
}

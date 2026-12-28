#include "store.h"
#include "store_sql.h"
#include "favorites.h"
#include "clipboard.h"

#include <algorithm>
#include <ctime>

namespace clipnest {
using namespace storage;
namespace {
namespace fs = std::filesystem;

bool run(sqlite3* db, const char* sql, int64_t id) {
    Statement q(db, sql);
    return q && q.bind(1, id) && q.step() == SQLITE_DONE;
}

bool absent(const fs::path& path) {
    if (path.empty() || GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const auto reason = GetLastError();
    return reason == ERROR_FILE_NOT_FOUND || reason == ERROR_PATH_NOT_FOUND;
}
} // namespace

// Keep a single payload in clips. A tombstone protects it from BOTH rotation
// limits. Only explicit deletion hides a row; unpinning keeps it in History.
bool Store::setupRecovery() {
    return execute(db_,
        // An explicitly recovered history row keeps its original ID and
        // timestamp. Reserve it separately so the next capture cannot
        // immediately evict the oldest entry that was just brought back.
        "CREATE TABLE IF NOT EXISTS recovered_history("
        "clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,"
        "restored INTEGER NOT NULL DEFAULT (strftime('%s','now')));"
        "CREATE TABLE IF NOT EXISTS favorite_trash("
        "clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,removed INTEGER NOT NULL,"
        "filename TEXT NOT NULL COLLATE NOCASE,identity TEXT NOT NULL,featured INTEGER NOT NULL,"
        "slots INTEGER NOT NULL,hidden INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS trash_name ON favorite_trash(filename);"
        "CREATE INDEX IF NOT EXISTS trash_identity ON favorite_trash(identity);"
        "CREATE TABLE IF NOT EXISTS favorite_missing("
        "clip_id INTEGER PRIMARY KEY REFERENCES favorite_notes(clip_id) ON DELETE CASCADE,since INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS favorite_versions("
        "version INTEGER PRIMARY KEY AUTOINCREMENT,clip_id INTEGER NOT NULL REFERENCES clips(id) ON DELETE CASCADE,"
        "saved INTEGER NOT NULL,kind INTEGER NOT NULL,preview TEXT NOT NULL,payload BLOB NOT NULL);"
        "CREATE INDEX IF NOT EXISTS old_versions ON favorite_versions(clip_id,version);");
}

bool Store::toggleFavorite(uint64_t id) {
    const auto* current = find(id);
    if (!current) return false;
    if (!current->pinned) {
        bool archived = false;
        {
            Statement saved(db_, "SELECT 1 FROM favorite_trash WHERE clip_id=? AND hidden=0");
            if (!saved || !saved.bind(1, static_cast<int64_t>(id))) return false;
            const auto state = saved.step();
            if (state != SQLITE_DONE && state != SQLITE_ROW) return false;
            archived = state == SQLITE_ROW;
        }
        // Clicking the star again should restore the same group and pin, just
        // like Undo. An occupied filename is a conflict, never a new sibling.
        if (archived) return recoverFavorites({RecoveryItem{RecoveryKind::Removed, id, 0, 0, {}, false, {}}});
    }
    auto item = *current;
    item.pinned = !item.pinned;
    return update(std::move(item));
}

bool Store::archiveFavorite(uint64_t id, bool erase) {
    Statement save(db_,
        "INSERT INTO favorite_trash SELECT n.clip_id,strftime('%s','now'),n.filename,coalesce(f.identity,''),"
        "EXISTS(SELECT 1 FROM favorite_pins WHERE clip_id=n.clip_id),"
        "coalesce((SELECT sum(1 << slot) FROM shortcuts WHERE clip_id=n.clip_id),0),? "
        "FROM favorite_names n LEFT JOIN favorite_file_ids f USING(clip_id) WHERE n.clip_id=?");
    if (!save || !save.bind(1, static_cast<int64_t>(erase)) || !save.bind(2, static_cast<int64_t>(id)) ||
        save.step() != SQLITE_DONE || sqlite3_changes(db_) != 1) return false;
    return run(db_, "DELETE FROM favorite_notes WHERE clip_id=?", id) &&
        (!erase || run(db_, "DELETE FROM shortcuts WHERE clip_id=?", id));
}

bool Store::detachFavorite(uint64_t id, bool erase) {
    return archiveFavorite(id, erase) &&
        run(db_, "UPDATE clips SET pinned=0,group_name='',copied=max(copied,CAST(strftime('%s','now') AS INTEGER)) "
                 "WHERE id=? AND pinned<>0", id) && sqlite3_changes(db_) == 1;
}

size_t Store::heldCount() const {
    Statement q(db_, "SELECT count(*) FROM favorite_missing");
    return q && q.step() == SQLITE_ROW ? static_cast<size_t>(q.number(0)) : 0;
}

std::vector<RecoveryItem> Store::recoveryItems() const {
    std::vector<RecoveryItem> result;
    Statement rows(db_,
        "SELECT 0,clip_id,0,since,filename,0,'' FROM favorite_missing JOIN favorite_names USING(clip_id) "
        "UNION ALL SELECT 1,clip_id,0,removed,filename,hidden,'' FROM favorite_trash "
        "UNION ALL SELECT 2,clip_id,version,saved,filename,0,substr(preview,1,90) FROM favorite_versions JOIN favorite_names USING(clip_id) "
        "ORDER BY 1,4 DESC,3 DESC,2 DESC");
    if (rows) while (rows.step() == SQLITE_ROW)
        result.push_back({static_cast<RecoveryKind>(rows.number(0)), static_cast<uint64_t>(rows.number(1)),
            rows.number(2), rows.number(3), rows.text(4), rows.number(5) != 0, rows.text(6)});
    return result;
}

bool Store::saveVersion(uint64_t id) {
    // Snapshot the actual persisted formats, including RTF/HTML. Bound disk
    // growth independently from the clipboard and protected recovery records.
    if (!run(db_, "INSERT INTO favorite_versions(clip_id,saved,kind,preview,payload) "
                  "SELECT id,strftime('%s','now'),kind,preview,payload FROM clips WHERE id=? AND "
                  "(pinned=1 OR id IN (SELECT clip_id FROM favorite_trash))", id)) return false;
    if (!sqlite3_changes(db_)) return true;
    if (!run(db_, "DELETE FROM favorite_versions WHERE version IN (SELECT version FROM favorite_versions "
                  "WHERE clip_id=? ORDER BY version DESC LIMIT -1 OFFSET 3)", id)) return false;
    Statement sizes(db_, "SELECT version,length(payload) FROM favorite_versions ORDER BY version DESC");
    if (!sizes) return false;
    int64_t remaining = 64 * 1024 * 1024;
    int step;
    while ((step = sizes.step()) == SQLITE_ROW) {
        remaining -= sizes.number(1);
        if (remaining < 0) return run(db_, "DELETE FROM favorite_versions WHERE version<=?", sizes.number(0));
    }
    return step == SQLITE_DONE;
}

bool Store::restoreFavorite(NoteChanges& files, uint64_t id, const fs::path& existing) {
    const auto columns = std::string("SELECT ") + Columns + ",filename,featured,slots,hidden "
        "FROM clips JOIN favorite_trash ON id=clip_id WHERE id=? AND pinned=0";
    Statement row(db_, columns.c_str());
    if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_ROW) return false;
    auto clip = readClip(row);
    const auto name = fs::path(row.text(10));
    const bool featured = row.number(11) != 0, hidden = row.number(13) != 0;
    const auto slots = row.number(12);
    clip.pinned = true;
    const auto relative = existing.empty() ? name : existing.lexically_relative(favorites_);
    clip.group = relative.parent_path().wstring();
    if (!validGroup(clip.group) || relative.has_root_path() || _wcsicmp(relative.extension().c_str(), L".md") ||
        relative.native().find_first_of(L"/:") != std::wstring::npos) return false;
    if (relative.filename() != name.filename()) clip.title = relative.stem().wstring();
    const auto dir = groupPath(favorites_, clip.group, true);
    if (dir.empty()) return false;
    const auto path = dir / relative.filename();
    Payload data;
    if (readPayload(id, data) != PayloadRead::Loaded) return false;
    if (existing.empty()) {
        // An unrelated new file must never be overwritten or attached to an old shortcut.
        if (!absent(path) || !files.create(path, clip, data)) return false;
    } else {
        if (path != existing) return false;
        if (clip.kind == Kind::Image && relative.parent_path() != name.parent_path()) {
            auto original = clip;
            original.group = name.parent_path().wstring();
            if (!files.update(path, noteBody(original, data), noteBody(clip, data))) return false;
        }
    }
    if (!run(db_, "INSERT INTO favorite_notes VALUES(?)", id)) return false;
    Statement link(db_, "INSERT INTO favorite_names VALUES(?,?)");
    Statement update(db_, "UPDATE clips SET pinned=1,group_name=?,title=? WHERE id=?");
    if (!link || !link.bind(1, static_cast<int64_t>(id)) || !link.bind(2, relative.native()) ||
        link.step() != SQLITE_DONE || !recordIdentity(id, path) ||
        !update || !update.bind(1, clip.group) || !update.bind(2, clip.title) ||
        !update.bind(3, static_cast<int64_t>(id)) || update.step() != SQLITE_DONE ||
        (featured && !run(db_, "INSERT INTO favorite_pins VALUES(?)", id))) return false;
    if (hidden) for (int slot = 1; slot <= 9; ++slot) {
        if (!(slots & (int64_t{1} << slot))) continue;
        Statement bind(db_, "INSERT OR IGNORE INTO shortcuts VALUES(?,?)");
        if (!bind || !bind.bind(1, slot) || !bind.bind(2, static_cast<int64_t>(id)) ||
            bind.step() != SQLITE_DONE) return false;
    }
    return run(db_, "DELETE FROM favorite_trash WHERE clip_id=?", id);
}

bool Store::reconnectFavorite(NoteChanges& files, const fs::path& path, const std::wstring& key, bool& found) {
    found = false;
    const auto relative = path.lexically_relative(favorites_);
    Statement matches(db_, "SELECT clip_id,identity,filename FROM favorite_trash "
                            "WHERE (identity=?1 AND ?1<>'') OR filename=?2");
    if (!matches || !matches.bind(1, key) || !matches.bind(2, relative.native())) return false;
    uint64_t candidate = 0;
    int rc;
    while ((rc = matches.step()) == SQLITE_ROW) {
        const auto id = static_cast<uint64_t>(matches.number(0));
        const auto original = fs::path(matches.text(2));
        const bool sameId = !key.empty() && key == matches.text(1);
        if (!sameId && CompareStringOrdinal(original.c_str(), -1, relative.c_str(), -1, TRUE) != CSTR_EQUAL) continue;
        Statement clipRow(db_, (std::string("SELECT ") + Columns + " FROM clips WHERE id=?").c_str());
        if (!clipRow || !clipRow.bind(1, static_cast<int64_t>(id)) || clipRow.step() != SQLITE_ROW) return false;
        auto clip = readClip(clipRow);
        clip.group = original.parent_path().wstring();
        Payload data;
        if (readPayload(id, data) != PayloadRead::Loaded) return false;
        // Editors that create new inodes need both a matching path and matching bytes.
        if (!sameId && !files.matches(path, clip, data)) continue;
        if (candidate) return true; // ambiguous; never guess a shortcut owner
        candidate = id;
        if (sameId) break;
    }
    if (!candidate) return rc == SQLITE_DONE;
    found = true;
    return restoreFavorite(files, candidate, path) && readRestoredText(candidate, path);
}

bool Store::recoverFavorites(const std::vector<RecoveryItem>& items, bool confirmMissing) {
    if (items.empty() || !db_ || recoveryPending_ || !ensureFavoritesFolder()) return false;
    Transaction tx(db_);
    if (!tx) return false;
    NoteChanges files(favorites_, db_);
    for (const auto& item : items) {
        if (confirmMissing && item.kind != RecoveryKind::Missing) return false;
        if (item.kind == RecoveryKind::Version) {
            if (items.size() != 1 || !restoreVersion(files, item.clip, item.version)) return false;
        } else if (item.kind == RecoveryKind::Removed) {
            if (!restoreFavorite(files, item.clip)) return false;
        } else {
            const auto* clip = find(item.clip);
            const auto path = favoriteFile(item.clip);
            if (!clip || !clip->pinned || !absent(path) ||
                !run(db_, "DELETE FROM favorite_missing WHERE clip_id=?", item.clip) || sqlite3_changes(db_) != 1)
                return false;
            if (confirmMissing) {
                if (!detachFavorite(item.clip, false)) return false;
            } else {
                Payload payload;
                if (groupPath(favorites_, clip->group, true).empty() ||
                    readPayload(item.clip, payload) != PayloadRead::Loaded ||
                    !files.create(path, *clip, payload) || !recordIdentity(item.clip, path)) return false;
            }
        }
    }
    if (!tx.commit()) return false;
    files.commit();
    for (const auto& item : items) lastRead_.erase(item.clip);
    return refresh();
}

bool Store::expireRecovery() {
    if (!db_) return false;
    Transaction tx(db_);
    if (!tx || !execute(db_,
        "DELETE FROM clips WHERE pinned=0 AND id IN (SELECT clip_id FROM favorite_trash "
        "WHERE hidden=1 AND removed < strftime('%s','now','-30 days')) AND id NOT IN (SELECT clip_id FROM shortcuts);"
        "DELETE FROM favorite_trash WHERE removed < strftime('%s','now','-30 days');"
        "DELETE FROM recovered_history WHERE restored < strftime('%s','now','-30 days');"
        "DELETE FROM favorite_versions WHERE saved < strftime('%s','now','-30 days');")) return false;
    return tx.commit();
}
} // namespace clipnest

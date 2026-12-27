#include "favorites.h"

#include <windows.h>
#include <winsqlite/winsqlite3.h>
#include <cstring>
#include <memory>

namespace clipnest {
namespace {
namespace fs = std::filesystem;
using Database = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Query = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;

bool execute(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

Query query(sqlite3* db, const char* sql) {
    sqlite3_stmt* stmt = nullptr;
    sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr);
    return Query(stmt, sqlite3_finalize);
}

std::wstring field(sqlite3_stmt* stmt, int i) {
    const auto p = static_cast<const wchar_t*>(sqlite3_column_text16(stmt, i));
    return p ? std::wstring(p, sqlite3_column_bytes16(stmt, i) / sizeof(wchar_t)) : L"";
}

fs::path journalFile(sqlite3* db) {
    return fs::u8path(sqlite3_db_filename(db, "main")).parent_path() / L"favorite-operations.sqlite3";
}

Database openJournal(const fs::path& file, bool create) {
    sqlite3* db = nullptr;
    const auto code = sqlite3_open_v2(file.u8string().c_str(), &db,
        SQLITE_OPEN_READWRITE | (create ? SQLITE_OPEN_CREATE : 0), nullptr);
    Database result(db, sqlite3_close);
    if (code != SQLITE_OK || !execute(db,
        "PRAGMA trusted_schema=OFF;PRAGMA synchronous=FULL;PRAGMA secure_delete=ON;"
        "CREATE TABLE IF NOT EXISTS operations(token TEXT NOT NULL,root TEXT NOT NULL,action INTEGER NOT NULL,"
        "target TEXT NOT NULL,backup TEXT NOT NULL,before_blob BLOB,after_blob BLOB)")) result.reset();
    return result;
}

std::wstring token(sqlite3* db) {
    auto q = query(db, "SELECT token FROM favorite_fs_commit WHERE id=1");
    if (!q) return {};
    const int rc = sqlite3_step(q.get());
    return rc == SQLITE_DONE ? L"none" : rc == SQLITE_ROW ? field(q.get(), 0) : L"";
}

bool missing(const fs::path& path) {
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    const auto error = GetLastError();
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

// Recovery never follows a link or uses an absolute path supplied by the journal.
fs::path checked(const fs::path& root, const std::wstring& relative, bool temporary) {
    const fs::path part(relative);
    if (relative.empty() || part.has_root_path() || relative.find_first_of(L":/") != relative.npos ||
        relative.find(L'\0') != relative.npos || relative != part.lexically_normal().native()) return {};
    const auto name = part.filename().wstring();
    const auto extension = part.extension().wstring();
    const auto group = part.parent_path().wstring();
    if (temporary) {
        if (name.size() != 51 || name.find(L".copipop-{") != 0 || extension != L".tmp") return {};
    } else if (group == L"assets") {
        if (name.find(L"CopiPop-") != 0 || extension != L".png") return {};
    } else if (_wcsicmp(extension.c_str(), L".md")) return {};
    const auto parent = group == L"assets" ? root / L"assets" : groupPath(root, group);
    return parent.empty() || !plainDirectory(parent) ? fs::path{} : parent / name;
}
} // namespace

// The intent is durable before the filesystem mutation. The token becomes visible
// in the main database only if the matching application transaction commits.
bool NoteChanges::prepare(Action action, const fs::path& path, const fs::path& backup, const fs::path& staged) {
    if (!database_) return true;
    if (sqlite3_get_autocommit(database_)) return false;
    if (!journal_) {
        const auto file = journalFile(database_);
        if (!missing(file) && !revision(file)) return false;
        auto db = openJournal(file, true);
        if (!db) return false;
        auto prior = query(db.get(), "SELECT 1 FROM operations LIMIT 1");
        if (!prior || sqlite3_step(prior.get()) != SQLITE_DONE ||
            !execute(database_, "INSERT OR REPLACE INTO favorite_fs_commit VALUES(1,lower(hex(randomblob(16))))"))
            return false;
        journal_ = db.release();
    }
    const auto id = token(database_);
    if (id.size() != 32) return false;
    const auto before = action == Action::Created ? std::optional<Revision>{} :
        revision(action == Action::Renamed ? backup : path);
    const auto after = action == Action::Renamed ? before : staged.empty() ? std::optional<Revision>{} : revision(staged);
    if ((!before && action != Action::Created) || (!after && action != Action::Removed)) return false;
    auto q = query(journal_, "INSERT INTO operations VALUES(?,?,?,?,?,?,?)");
    const auto bind = [&](int index, const std::wstring& value) {
        return sqlite3_bind_text16(q.get(), index, value.c_str(), -1, SQLITE_TRANSIENT) == SQLITE_OK;
    };
    return q && bind(1, id) && bind(2, directory_.native()) &&
        sqlite3_bind_int(q.get(), 3, static_cast<int>(action)) == SQLITE_OK &&
        bind(4, path.lexically_relative(directory_).native()) &&
        bind(5, backup.empty() ? L"" : backup.lexically_relative(directory_).wstring()) &&
        (!before || sqlite3_bind_blob(q.get(), 6, before->data(), sizeof(Revision), SQLITE_STATIC) == SQLITE_OK) &&
        (!after || sqlite3_bind_blob(q.get(), 7, after->data(), sizeof(Revision), SQLITE_STATIC) == SQLITE_OK) &&
        sqlite3_step(q.get()) == SQLITE_DONE;
}

void NoteChanges::finishJournal(bool resolved) noexcept {
    if (!journal_) return;
    if (resolved) execute(journal_, "DELETE FROM operations");
    sqlite3_close(journal_);
    journal_ = nullptr;
}

FileRecovery NoteChanges::recover(sqlite3* database, const fs::path& directory) {
    constexpr auto stop = FileRecovery::Unavailable;
    const auto file = journalFile(database);
    if (missing(file)) return FileRecovery::Ready;
    if (!revision(file)) return stop;
    auto db = openJournal(file, false);
    if (!db) return stop;
    const auto id = token(database);
    if (id.empty()) return stop;
    auto q = query(db.get(), "SELECT * FROM operations ORDER BY rowid DESC");
    if (!q) return stop;
    auto result = FileRecovery::Ready;
    int rc;
    while ((rc = sqlite3_step(q.get())) == SQLITE_ROW) {
        const auto kind = sqlite3_column_int(q.get(), 2);
        if (kind < 0 || kind > static_cast<int>(Action::Renamed)) return stop;
        const auto action = static_cast<Action>(kind);
        const bool committed = field(q.get(), 0) == id;
        if (field(q.get(), 1) != directory.native()) {
            // An interrupted folder switch can only leave new copies. Keep them.
            if (action != Action::Created) return stop;
            result = FileRecovery::PreservedConflict;
            continue;
        }
        if (!plainDirectory(directory)) return stop;
        const auto path = checked(directory, field(q.get(), 3), false);
        const bool displaced = action == Action::Removed || action == Action::Replaced;
        const auto old = checked(directory, field(q.get(), 4), displaced);
        if (path.empty() || (old.empty() && action != Action::Created)) return stop;
        const auto matches = [&](const fs::path& target, int column) {
            const auto stamp = revision(target);
            return stamp && sqlite3_column_bytes(q.get(), column) == sizeof(Revision) &&
                !std::memcmp(stamp->data(), sqlite3_column_blob(q.get(), column), sizeof(Revision));
        };
        if (committed) {
            if (!displaced || missing(old)) continue;
            if (!matches(old, 5)) { result = FileRecovery::PreservedConflict; continue; }
            if (!DeleteFileW(old.c_str())) return stop;
        } else if (action == Action::Created) {
            if (missing(path)) continue;
            if (!matches(path, 6)) { result = FileRecovery::PreservedConflict; continue; }
            if (!DeleteFileW(path.c_str())) return stop;
        } else if (action == Action::Renamed) {
            if (matches(old, 5)) continue;
            if (!matches(path, 6) || !missing(old)) { result = FileRecovery::PreservedConflict; continue; }
            if (!MoveFileExW(path.c_str(), old.c_str(), MOVEFILE_WRITE_THROUGH)) return stop;
        } else {
            if (missing(old)) continue; // Intent only, or a completed rollback.
            if (!matches(old, 5) || (!missing(path) && (action != Action::Replaced || !matches(path, 6)))) {
                result = FileRecovery::PreservedConflict;
                continue;
            }
            if (!MoveFileExW(old.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH |
                (action == Action::Replaced ? MOVEFILE_REPLACE_EXISTING : 0))) return stop;
        }
    }
    if (rc != SQLITE_DONE || !execute(db.get(), "DELETE FROM operations")) return stop;
    return result;
}
} // namespace clipnest

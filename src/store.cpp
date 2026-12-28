#include "store.h"
#include "clipboard.h"
#include "favorites.h"
#include "store_sql.h"
#include "note_snapshot.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <array>
#include <iterator>
#include <chrono>
#include <climits>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <set>
#include <utility>

namespace clipnest {
using namespace storage;
namespace {

constexpr size_t MiB = 1024 * 1024;
constexpr size_t MaxPayload = 32 * MiB + 64;
constexpr int64_t MaxStoredPayload = 256 * MiB;
constexpr uint32_t MaxClips = 1200;
constexpr size_t TextLimit = 16'384;
constexpr size_t TitleLimit = 512;
constexpr size_t SourceLimit = 1024;
constexpr size_t GroupLimit = 256;
constexpr size_t TagsLimit = 1024;
constexpr size_t KeywordLimit = 128;
constexpr unsigned SlotCount = 9;
constexpr std::array<char, 8> LibraryMagic{'C', 'N', 'L', 'I', 'B', '1', '\r', '\n'};

static_assert(sizeof(wchar_t) == 2, "ClipNest uses Windows UTF-16 strings");

constexpr const char* Library = "(pinned<>0 OR group_name<>'' OR keyword<>'')";
bool validKind(int64_t kind) { return kind >= 0 && kind <= static_cast<int64_t>(Kind::Markdown); }

void truncate(std::wstring& value, size_t limit) {
    if (value.size() <= limit) return;
    value.resize(limit);
    if (value.back() >= 0xD800 && value.back() <= 0xDBFF) value.pop_back();
}

bool normalize(Clip& clip) {
    truncate(clip.title, TitleLimit);
    truncate(clip.text, TextLimit);
    truncate(clip.source, SourceLimit);
    if (clip.pinned) {
        std::replace(clip.group.begin(), clip.group.end(), L'/', L'\\');
        if (!validGroup(clip.group)) return false;
    } else truncate(clip.group, GroupLimit);
    truncate(clip.tags, TagsLimit);
    truncate(clip.keyword, KeywordLimit);
    if (clip.copied <= 0) {
        using namespace std::chrono;
        clip.copied = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    }
    return validKind(static_cast<int64_t>(clip.kind));
}

bool bindClip(Statement& row, const Clip& clip) {
    return row.bind(1, clip.copied) && row.bind(2, static_cast<int64_t>(clip.kind)) &&
           row.bind(3, static_cast<int64_t>(clip.pinned)) && row.bind(4, clip.title) &&
           row.bind(5, clip.text) && row.bind(6, clip.source) && row.bind(7, clip.group) &&
           row.bind(8, clip.tags) && row.bind(9, clip.keyword);
}

template<class T>
void append(std::vector<uint8_t>& output, T value) {
    const auto* data = reinterpret_cast<const uint8_t*>(&value);
    output.insert(output.end(), data, data + sizeof(value));
}

constexpr size_t FormatCount = static_cast<size_t>(Format::NoCloud) + 1;

bool validPart(size_t format, size_t length, std::array<bool, FormatCount>& used) {
    if (format >= FormatCount || used[format] || length == 0 || length > MaxPayload) return false;
    used[format] = true;
    return true;
}

std::vector<uint8_t> encodePayload(const Payload& payload) {
    if (payload.empty() || payload.size() > FormatCount || (payload.size() == 1 && payload.front().format == Format::NoCloud)) return {};
    size_t total = sizeof(uint8_t) + payload.size() * (sizeof(uint8_t) + sizeof(uint32_t));
    std::array<bool, FormatCount> used{};
    for (const auto& part : payload) {
        if (!validPart(static_cast<size_t>(part.format), part.bytes.size(), used) ||
            !validClipboardPart(part.format, part.bytes.data(), part.bytes.size())) return {};
        total += part.bytes.size();
    }
    if (total > 32 * MiB + 1 + 5 * payload.size()) return {};

    std::vector<uint8_t> encoded;
    encoded.reserve(total);
    append(encoded, static_cast<uint8_t>(payload.size()));
    for (const auto& part : payload) {
        append(encoded, static_cast<uint8_t>(part.format));
        append(encoded, static_cast<uint32_t>(part.bytes.size()));
        encoded.insert(encoded.end(), part.bytes.begin(), part.bytes.end());
    }
    return encoded;
}

bool decodePayload(const uint8_t* data, size_t size, Payload* output) {
    if (!data || size < 1 || size > MaxPayload) return false;
    const unsigned count = *data++;
    if (count == 0 || count > FormatCount || size > 32 * MiB + 1 + 5 * count) return false;
    --size;
    Payload decoded;
    std::array<bool, FormatCount> used{};
    for (unsigned part = 0; part < count; ++part) {
        if (size < sizeof(uint8_t) + sizeof(uint32_t)) return false;
        const unsigned format = *data++;
        uint32_t length = 0;
        std::memcpy(&length, data, sizeof(length));
        data += sizeof(length);
        size -= sizeof(uint8_t) + sizeof(uint32_t);
        if (length > size || !validPart(format, length, used) ||
            !validClipboardPart(static_cast<Format>(format), data, length)) return false;
        if (output) decoded.push_back({static_cast<Format>(format), {data, data + length}});
        data += length;
        size -= length;
    }
    if (size != 0 || (count == 1 && used[static_cast<size_t>(Format::NoCloud)])) return false;
    if (output) *output = std::move(decoded);
    return true;
}

bool insert(sqlite3* db, const Clip& clip, const std::vector<uint8_t>& payload) {
    Statement row(db, "INSERT INTO clips(copied,kind,pinned,title,preview,source,group_name,tags,keyword,payload)"
                      " VALUES(?,?,?,?,?,?,?,?,?,?)");
    return row && bindClip(row, clip) && row.bind(10, payload) && row.step() == SQLITE_DONE;
}

bool storageUsage(sqlite3* db, int64_t& amount, int64_t& bytes) {
    Statement totals(db, "SELECT COUNT(*),COALESCE(SUM(length(payload)),0) FROM clips INDEXED BY clips_sizes");
    if (!totals || totals.step() != SQLITE_ROW) return false;
    amount = totals.number(0);
    bytes = totals.number(1);
    return true;
}

bool prune(sqlite3* db, int64_t keep, int64_t backup = 0) {
    // Protect bound clips from both limits. Their slots would otherwise cascade away.
    const auto ordinary = std::string("pinned=0 AND group_name='' AND keyword=''") +
        " AND id NOT IN (SELECT clip_id FROM shortcuts) AND id NOT IN (SELECT clip_id FROM favorite_trash)"
        " AND id NOT IN (SELECT clip_id FROM recovered_history)";
    const auto eligible = ordinary + " AND id NOT IN (?1,?2)";
    const auto oldest = "SELECT id FROM clips WHERE " + eligible + " ORDER BY copied ASC,id ASC";
    // Reserve slots for edited timestamps and for a rich-text backup saved at the same time.
    const auto excess = "DELETE FROM clips WHERE id IN (SELECT id FROM clips WHERE " + eligible +
        " ORDER BY copied DESC,id DESC LIMIT -1 OFFSET (300-(SELECT COUNT(*) FROM clips "
        "WHERE id IN (?1,?2) AND " + ordinary + ")))";
    Statement trim(db, excess.c_str());
    if (!trim || !trim.bind(1, keep) || !trim.bind(2, backup) || trim.step() != SQLITE_DONE) return false;

    int64_t amount = 0;
    int64_t bytes = 0;
    if (!storageUsage(db, amount, bytes)) return false;
    while (amount > MaxClips || bytes > MaxStoredPayload) {
        int64_t id = 0;
        int64_t length = 0;
        {
            const auto query = "SELECT id,length(payload) FROM clips WHERE id=(" + oldest + " LIMIT 1)";
            Statement item(db, query.c_str());
            if (!item || !item.bind(1, keep) || !item.bind(2, backup) || item.step() != SQLITE_ROW) return false;
            id = item.number(0);
            length = item.number(1);
        }
        Statement remove(db, "DELETE FROM clips WHERE id=?");
        if (!remove || !remove.bind(1, id) || remove.step() != SQLITE_DONE) return false;
        --amount;
        bytes -= length;
    }
    return true;
}

template<class T>
bool writeNumber(std::ostream& out, T value) {
    return static_cast<bool>(out.write(reinterpret_cast<const char*>(&value), sizeof(value)));
}

template<class T>
bool readNumber(std::istream& in, T& value) {
    return static_cast<bool>(in.read(reinterpret_cast<char*>(&value), sizeof(value)));
}

bool writeText(std::ostream& out, const std::wstring& value) {
    return writeNumber(out, static_cast<uint32_t>(value.size())) &&
           static_cast<bool>(out.write(reinterpret_cast<const char*>(value.data()),
                                       static_cast<std::streamsize>(value.size() * sizeof(wchar_t))));
}

bool readText(std::istream& in, std::wstring& value, size_t limit) {
    uint32_t count = 0;
    if (!readNumber(in, count) || count > limit) return false;
    value.resize(count);
    if (!in.read(reinterpret_cast<char*>(value.data()), count * sizeof(wchar_t))) return false;
    return value.find(L'\0') == value.npos &&
           (value.empty() || WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
               static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr) > 0);
}

bool writeClip(std::ostream& out, const Clip& clip, const uint8_t* payload, size_t size) {
    if (!decodePayload(payload, size, nullptr)) return false;
    return writeNumber(out, clip.copied) && writeNumber(out, static_cast<uint8_t>(clip.kind)) &&
           writeNumber(out, static_cast<uint8_t>(clip.pinned)) && writeText(out, clip.title) &&
           writeText(out, clip.text) && writeText(out, clip.source) && writeText(out, clip.group) &&
           writeText(out, clip.tags) && writeText(out, clip.keyword) &&
           writeNumber(out, static_cast<uint32_t>(size)) &&
           static_cast<bool>(out.write(reinterpret_cast<const char*>(payload), size));
}

bool readLibraryClip(std::istream& in, Clip& clip, std::vector<uint8_t>& payload) {
    uint8_t kind = 0;
    uint8_t pinned = 0;
    uint32_t size = 0;
    if (!readNumber(in, clip.copied) || clip.copied <= 0 || !readNumber(in, kind) || !validKind(kind) ||
        !readNumber(in, pinned) || pinned > 1 || !readText(in, clip.title, TitleLimit) ||
        !readText(in, clip.text, TextLimit) || !readText(in, clip.source, SourceLimit) ||
        !readText(in, clip.group, GroupLimit) || !readText(in, clip.tags, TagsLimit) ||
        !readText(in, clip.keyword, KeywordLimit) || !readNumber(in, size) || size > MaxPayload) return false;
    clip.kind = static_cast<Kind>(kind);
    clip.pinned = pinned != 0;
    if (clip.pinned) {
        std::replace(clip.group.begin(), clip.group.end(), L'/', L'\\');
        if (!validGroup(clip.group)) return false;
    } else if (clip.group.empty() && clip.keyword.empty()) return false;
    payload.resize(size);
    return in.read(reinterpret_cast<char*>(payload.data()), size) && decodePayload(payload.data(), size, nullptr);
}

bool importClip(sqlite3* db, const Clip& clip, const std::vector<uint8_t>& payload) {
    Statement existing(db, "SELECT id FROM clips WHERE copied=? AND kind=? AND pinned=? AND title=? AND preview=?"
                           " AND source=? AND group_name=? AND tags=? AND keyword=? AND payload=? LIMIT 1");
    if (!existing || !bindClip(existing, clip)) return false;
    if (!existing.bind(10, payload)) return false;
    const int match = existing.step();
    return match == SQLITE_ROW || (match == SQLITE_DONE && insert(db, clip, payload));
}

} // namespace

Store::Store(std::filesystem::path folder) : folder_(std::move(folder)) {}

Store::~Store() {
    if (db_) sqlite3_close(db_);
}

bool Store::open() {
    if (db_) return true;
    std::error_code error;
    std::filesystem::create_directories(folder_, error);
    if (error) return false;

    const auto database = (folder_ / L"clipnest.sqlite3").u8string();
    if (sqlite3_open_v2(database.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db_, 500);
        sqlite3_limit(db_, SQLITE_LIMIT_LENGTH, static_cast<int>(MaxPayload + MiB));
        const char* schema =
            "PRAGMA foreign_keys=ON;PRAGMA trusted_schema=OFF;PRAGMA cache_size=-512;PRAGMA synchronous=FULL;"
            "CREATE TABLE IF NOT EXISTS clips("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,copied INTEGER NOT NULL,kind INTEGER NOT NULL,"
            "pinned INTEGER NOT NULL,title TEXT NOT NULL,preview TEXT NOT NULL,source TEXT NOT NULL,"
            "group_name TEXT NOT NULL,tags TEXT NOT NULL,keyword TEXT NOT NULL,payload BLOB NOT NULL);"
            "CREATE INDEX IF NOT EXISTS clips_copied ON clips(copied DESC,id DESC);"
            "CREATE INDEX IF NOT EXISTS clips_sizes ON clips(length(payload));"
            "CREATE INDEX IF NOT EXISTS clips_ordinary ON clips(copied DESC,id DESC) "
            "WHERE pinned=0 AND group_name='' AND keyword='';"
            "CREATE TABLE IF NOT EXISTS privacy_settings(id INTEGER PRIMARY KEY CHECK(id=1),"
            "recording INTEGER NOT NULL,detect INTEGER NOT NULL,hide INTEGER NOT NULL,minutes INTEGER NOT NULL,"
            "days INTEGER NOT NULL,paused_until INTEGER NOT NULL,excluded TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS history_expiry(clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE,"
            "expires INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS shortcuts(slot INTEGER PRIMARY KEY CHECK(slot BETWEEN 1 AND 9),"
            "clip_id INTEGER NOT NULL REFERENCES clips(id) ON DELETE CASCADE);"
            "CREATE TABLE IF NOT EXISTS favorite_fs_commit(id INTEGER PRIMARY KEY CHECK(id=1),token TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS favorite_notes(clip_id INTEGER PRIMARY KEY REFERENCES clips(id) ON DELETE CASCADE);"
            "CREATE TABLE IF NOT EXISTS favorite_pins(clip_id INTEGER PRIMARY KEY REFERENCES favorite_notes(clip_id) "
            "ON DELETE CASCADE);"
            "CREATE TABLE IF NOT EXISTS favorite_names(clip_id INTEGER PRIMARY KEY REFERENCES favorite_notes(clip_id) "
            "ON DELETE CASCADE, filename TEXT NOT NULL COLLATE NOCASE UNIQUE);"
            "CREATE TABLE IF NOT EXISTS favorite_file_ids(clip_id INTEGER PRIMARY KEY REFERENCES favorite_notes(clip_id) "
            "ON DELETE CASCADE, identity TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS favorite_config(id INTEGER PRIMARY KEY CHECK(id=1),folder TEXT NOT NULL);"
            "CREATE TABLE IF NOT EXISTS open_hotkeys(id INTEGER PRIMARY KEY CHECK(id=1),"
            "history INTEGER NOT NULL,favorites INTEGER NOT NULL);"
            "CREATE TABLE IF NOT EXISTS favorite_view(id INTEGER PRIMARY KEY CHECK(id=1),"
            "group_name TEXT NOT NULL,root_only INTEGER NOT NULL,selected_id INTEGER NOT NULL,"
            "top_id INTEGER NOT NULL,row_offset INTEGER NOT NULL,preview_offset INTEGER NOT NULL);";
        if (execute(db_, schema) && setupRecovery() && refresh()) {
            favorites_ = folder_ / L"Favorites";
            Statement config(db_, "SELECT folder FROM favorite_config WHERE id=1");
            if (config && config.step() == SQLITE_ROW) {
                const std::filesystem::path path(config.text(0));
                if (path.is_absolute()) favorites_ = path;
            }
            if (checkFileRecovery()) expireRecovery();
            watchChanges();
            return true;
        }
    }
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    return false;
}

// Capture workers attach only to a fully initialized database. They never
// migrate, expire data on startup, or reconcile the user's Markdown files.
bool Store::openHistoryWriter() {
    if (db_) return historyWriter_;
    const auto database = (folder_ / L"clipnest.sqlite3").u8string();
    if (sqlite3_open_v2(database.c_str(), &db_, SQLITE_OPEN_READWRITE, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db_, 2500);
        sqlite3_limit(db_, SQLITE_LIMIT_LENGTH, static_cast<int>(MaxPayload + MiB));
        if (execute(db_, "PRAGMA foreign_keys=ON;PRAGMA trusted_schema=OFF;PRAGMA cache_size=-512;PRAGMA synchronous=FULL;")) {
            historyWriter_ = true;
            fullRefresh_ = false;
            watchChanges();
            return true;
        }
    }
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    return false;
}

ChangeSet Store::takeChanges() {
    if (!historyWriter_) return {};
    ChangeSet changes;
    changes.ids.swap(dirty_);
    changes.full = std::exchange(fullRefresh_, false);
    return changes;
}

bool Store::openReadOnly() {
    if (db_) return true;
    const auto database = (folder_ / L"clipnest.sqlite3").u8string();
    if (sqlite3_open_v2(database.c_str(), &db_, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        sqlite3_busy_timeout(db_, 100);
        sqlite3_limit(db_, SQLITE_LIMIT_LENGTH, static_cast<int>(MaxPayload + MiB));
        execute(db_, "PRAGMA trusted_schema=OFF;PRAGMA cache_size=-512;");
        return true;
    }
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    return false;
}

PrivacyPolicy Store::privacy() const {
    PrivacyPolicy value;
    Statement row(db_, "SELECT recording,detect,hide,minutes,days,paused_until,excluded FROM privacy_settings WHERE id=1");
    const auto step = row ? row.step() : SQLITE_ERROR;
    if (step == SQLITE_DONE) return value;
    if (step == SQLITE_ROW) {
        value.recording = row.number(0) == 1;
        value.detect = row.number(1) != 0;
        value.hide = row.number(2) != 0;
        value.minutes = static_cast<int>(row.number(3));
        value.days = static_cast<int>(row.number(4));
        value.pausedUntil = row.number(5);
        if (value.valid() && parseExclusions(row.text(6), value.excluded)) return value;
    }
    value = {};
    value.recording = false; // Never silently drop exclusions on a read failure.
    return value;
}

bool Store::savePrivacy(const PrivacyPolicy& value) {
    std::wstring names;
    if (!value.valid() || !parseExclusions(value.excluded,names)) return false;
    Transaction tx(db_);
    Statement save(db_, "INSERT OR REPLACE INTO privacy_settings VALUES(1,?,?,?,?,?,?,?)");
    if (!tx || !save || !save.bind(1,value.recording) || !save.bind(2,value.detect) || !save.bind(3,value.hide) ||
        !save.bind(4,value.minutes) || !save.bind(5,value.days) || !save.bind(6,value.pausedUntil) ||
        !save.bind(7,names) || save.step() != SQLITE_DONE) return false;
    // Turning off timed retention cancels schedules, never the clips themselves.
    return (value.days || execute(db_, "DELETE FROM history_expiry")) && tx.commit();
}

bool Store::expireHistory(int64_t now, int& removed) {
    removed = 0;
    Transaction tx(db_);
    Statement purge(db_, "DELETE FROM clips WHERE id IN (SELECT clip_id FROM history_expiry WHERE expires<=?) "
        "AND pinned=0 AND group_name='' AND keyword='' AND id NOT IN (SELECT clip_id FROM shortcuts) "
        "AND id NOT IN (SELECT clip_id FROM favorite_trash) AND id NOT IN (SELECT clip_id FROM recovered_history)");
    if (!tx || !purge || !purge.bind(1,now) || purge.step()!=SQLITE_DONE) return false;
    const auto n = sqlite3_changes(db_);
    if (!tx.commit()) return false;
    removed = n;
    return !n || refresh();
}

OpenHotkeys Store::openHotkeys() const {
    Statement row(db_, "SELECT history,favorites FROM open_hotkeys WHERE id=1");
    if (!row || row.step() != SQLITE_ROW) return defaultOpenKeys;
    OpenHotkeys keys{};
    for (int i = 0; i < 2; ++i) {
        const auto n = row.number(i);
        if (n <= 0 || n > 0xfff) return defaultOpenKeys;
        keys[i] = {static_cast<UINT>(n >> 8), static_cast<UINT>(n & 255)};
    }
    return hotkeyError(keys) ? defaultOpenKeys : keys;
}

bool Store::saveOpenHotkeys(const OpenHotkeys& keys) {
    if (hotkeyError(keys)) return false;
    Statement save(db_, "INSERT OR REPLACE INTO open_hotkeys(id,history,favorites) VALUES(1,?,?)");
    return save && save.bind(1, keys[0].value()) && save.bind(2, keys[1].value()) && save.step() == SQLITE_DONE;
}

FavoriteView Store::favoriteView() const {
    if (!db_) return {};
    Statement row(db_, "SELECT group_name,root_only,selected_id,top_id,row_offset,preview_offset "
                       "FROM favorite_view WHERE id=1");
    if (!row || row.step() != SQLITE_ROW) return {};
    const auto root = row.number(1), selected = row.number(2), top = row.number(3);
    const auto offset = row.number(4), preview = row.number(5);
    if ((root != 0 && root != 1) || selected < 0 || top < 0 ||
        offset < 0 || offset > INT_MAX || preview < 0 || preview > INT_MAX) return {};
    auto group = row.text(0);
    if (!validGroup(group) || (root && !group.empty())) return {};
    return {std::move(group), root != 0, static_cast<uint64_t>(selected), static_cast<uint64_t>(top),
            static_cast<int>(offset), static_cast<int>(preview)};
}

bool Store::saveFavoriteView(const FavoriteView& view) {
    constexpr uint64_t maxId = INT64_MAX;
    if (!db_ || !validGroup(view.group) || (view.rootOnly && !view.group.empty()) ||
        view.selected > maxId || view.top > maxId || view.offset < 0 || view.preview < 0) return false;
    Statement row(db_, "INSERT OR REPLACE INTO favorite_view(id,group_name,root_only,selected_id,top_id,"
                       "row_offset,preview_offset) VALUES(1,?,?,?,?,?,?)");
    return row && row.bind(1, view.group) && row.bind(2, view.rootOnly) &&
           row.bind(3, static_cast<int64_t>(view.selected)) && row.bind(4, static_cast<int64_t>(view.top)) &&
           row.bind(5, view.offset) && row.bind(6, view.preview) && row.step() == SQLITE_DONE;
}

std::set<uint64_t> Store::favoritePins() const {
    if (!db_) return {};
    Statement rows(db_, "SELECT clip_id FROM favorite_pins");
    if (!rows) return {};
    std::set<uint64_t> pins;
    int result;
    while ((result = rows.step()) == SQLITE_ROW) pins.insert(static_cast<uint64_t>(rows.number(0)));
    if (result != SQLITE_DONE) return {};
    return pins;
}

bool Store::setFavoritePin(uint64_t id, bool enabled) {
    const auto* clip = find(id);
    if (!db_ || !clip || !clip->pinned) return false;
    Statement row(db_, enabled ? "INSERT OR IGNORE INTO favorite_pins(clip_id) VALUES(?)"
                               : "DELETE FROM favorite_pins WHERE clip_id=?");
    return row && row.bind(1, static_cast<int64_t>(id)) && row.step() == SQLITE_DONE;
}

void Store::watchChanges() {
    sqlite3_update_hook(db_, [](void* self, int, const char*, const char* table, sqlite3_int64 id) noexcept {
        // Rolled-back rows are harmless: re-read their committed state after
        // the next success. Never propagate C++ exceptions through SQLite.
        if (std::strcmp(table, "clips") && std::strcmp(table, "favorite_trash")) return;
        auto& store = *static_cast<Store*>(self);
        if (store.fullRefresh_) return;
        try { store.dirty_.insert(static_cast<uint64_t>(id)); }
        catch (...) { store.fullRefresh_ = true; }
    }, this);
}

bool Store::applyChanges(const ChangeSet& delta) {
    fullRefresh_ |= delta.full;
    dirty_.insert(delta.ids.begin(), delta.ids.end());
    return refresh();
}

bool Store::readPreview(uint64_t id, Clip& clip, bool* possibleTail) const {
    if (!db_) return false;
    Statement row(db_, (std::string("SELECT ") + Columns + ",length(payload) FROM clips WHERE id=?").c_str());
    if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_ROW) return false;
    clip = readClip(row);
    if (possibleTail) {
        // At the 16K boundary a complete Unicode clipboard part needs the
        // count, format, length and trailing NUL. Avoid loading it twice.
        const auto minimum = 2 * sizeof(uint8_t) + sizeof(uint32_t) + (clip.text.size() + 1) * sizeof(wchar_t);
        *possibleTail = clip.text.size() >= TextLimit - 1 && clip.kind != Kind::Image &&
            (clip.kind == Kind::Files || row.number(10) > static_cast<int64_t>(minimum));
    }
    return true;
}

bool Store::refresh() {
    if (historyWriter_) return true;
    if (!fullRefresh_ && dirty_.empty()) return true;
    const bool all = fullRefresh_ || dirty_.size() > 256;
    // Fetch one extra character to distinguish a prefix from an exact fit.
    std::string select = "SELECT id,copied,kind,pinned,title,substr(preview,1,385),source,group_name,tags,keyword FROM clips WHERE "
        "NOT EXISTS (SELECT 1 FROM favorite_trash WHERE clip_id=clips.id AND hidden=1)";
    if (!all) {
        select += " AND id IN (";
        for (auto id : dirty_) select += std::to_string(id) + ",";
        select.back() = ')';
    }
    select += " ORDER BY copied DESC,id DESC";
    Statement row(db_, select.c_str());
    if (!row) return false;
    std::vector<Clip> next;
    next.reserve(all ? items_.size() : dirty_.size());
    int result = SQLITE_DONE;
    while ((result = row.step()) == SQLITE_ROW) {
        auto& item = next.emplace_back(readClip(row));
        item.abbreviated = item.text.size() > 384;
        if (item.abbreviated) truncate(item.text, 384);
        item.revision = revision_ + 1;
    }
    if (result != SQLITE_DONE) return false;
    lastRowsRead_ = next.size();
    if (all) {
        items_.swap(next);
        positions_.clear();
    } else {
        for (auto id : dirty_) positions_.erase(id);
        items_.erase(std::remove_if(items_.begin(), items_.end(), [this](const Clip& clip) {
            return dirty_.count(clip.id) != 0;
        }), items_.end());
        const auto first = items_.size();
        items_.insert(items_.end(), std::make_move_iterator(next.begin()), std::make_move_iterator(next.end()));
        std::inplace_merge(items_.begin(), items_.begin() + first, items_.end(), [](const Clip& a, const Clip& b) {
            return a.copied != b.copied ? a.copied > b.copied : a.id > b.id;
        });
    }
    positions_.reserve(items_.size());
    for (size_t i = 0; i < items_.size(); ++i) positions_[items_[i].id] = i;
    dirty_.clear();
    fullRefresh_ = false;
    ++revision_;
    return true;
}

const Clip* Store::find(uint64_t id) const {
    const auto entry = positions_.find(id);
    return entry != positions_.end() ? &items_[entry->second] : nullptr;
}

std::filesystem::path Store::favoriteFile(uint64_t id) const {
    Statement row(db_, "SELECT filename FROM favorite_notes LEFT JOIN favorite_names USING(clip_id) WHERE clip_id=?");
    if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_ROW) return {};
    const auto name = row.text(0);
    if (name.empty()) return plainDirectory(favorites_) ?
        favorites_ / (L"CopiPop-" + std::to_wstring(id) + L".md") : std::filesystem::path{};
    const std::filesystem::path part(name);
    if (name.find_first_of(L"/:") != name.npos || name.find(L'\0') != name.npos ||
        part.has_root_path() || _wcsicmp(part.extension().c_str(), L".md") != 0) return {};
    const auto dir = groupPath(favorites_, part.parent_path().wstring());
    return dir.empty() ? std::filesystem::path{} : dir / part.filename();
}

std::filesystem::path Store::assignNoteName(const NoteChanges& files, const Clip& clip,
                                             const std::filesystem::path& previous) {
    const auto id = static_cast<int64_t>(clip.id);
    const auto dir = groupPath(files.directory(), clip.group, true);
    if (dir.empty()) return {};
    Statement mark(db_, "INSERT OR IGNORE INTO favorite_notes VALUES(?)");
    if (!mark || !mark.bind(1, id) || mark.step() != SQLITE_DONE) return {};
    for (unsigned attempt = 1; attempt <= 10000; ++attempt) {
        const auto leaf = noteFileName(clip.title, dir.native().size(), attempt);
        if (leaf.empty()) return {};
        const auto path = dir / leaf;
        const auto name = path.lexically_relative(files.directory()).wstring();
        std::error_code error;
        if (std::filesystem::exists(path, error) &&
            CompareStringOrdinal(path.c_str(), -1, previous.c_str(), -1, TRUE) != CSTR_EQUAL) continue;
        if (error) return {};
        // Also reserve names of temporarily missing files. A sibling's name must
        // remain stable when one of several identically titled clips is removed.
        Statement taken(db_, "SELECT 1 FROM favorite_names WHERE filename=? AND clip_id<>?");
        if (!taken || !taken.bind(1, name) || !taken.bind(2, id)) return {};
        const auto result = taken.step();
        if (result == SQLITE_ROW) continue;
        if (result != SQLITE_DONE) return {};
        Statement save(db_, "INSERT INTO favorite_names(clip_id,filename) VALUES(?,?) "
                            "ON CONFLICT(clip_id) DO UPDATE SET filename=excluded.filename");
        if (!save || !save.bind(1, id) || !save.bind(2, name) || save.step() != SQLITE_DONE) return {};
        return path;
    }
    return {};
}

// Write only newly pinned or migrated clips. A registered note with a missing
// file must go through reconciliation, never through file creation.
bool Store::materializeNotes(NoteChanges& files, bool all) {
    auto query = std::string("SELECT ") + Columns + " FROM clips WHERE pinned<>0";
    if (!all) query += " AND id NOT IN (SELECT clip_id FROM favorite_names)";
    query += " ORDER BY id";
    std::vector<Clip> pending;
    {
        Statement rows(db_, query.c_str());
        if (!rows) return false;
        int result;
        while ((result = rows.step()) == SQLITE_ROW) pending.push_back(readClip(rows));
        if (result != SQLITE_DONE) return false;
    }
    if (!all && !pending.empty() && !ensureFavoritesFolder()) return false;
    for (const auto& clip : pending) {
        // A registered numeric note may contain unsynchronized external edits.
        // Rename the file itself, never regenerate it from the cached text.
        const auto old = all ? std::filesystem::path{} : favoriteFile(clip.id);
        Payload payload;
        if (all) {
            // Switching back to a previous folder can find our own backup.
            // Reuse an exact match instead of creating and importing a sibling.
            const auto registered = favoriteFile(clip.id);
            const auto dir = groupPath(files.directory(), clip.group, true);
            if (dir.empty()) return false;
            const auto existing = dir / registered.filename();
            if (!registered.empty() && readPayload(clip.id, payload) == PayloadRead::Loaded &&
                files.matches(existing, clip, payload)) {
                if (!recordIdentity(clip.id, existing)) return false;
                continue;
            }
        }
        const auto path = assignNoteName(files, clip, old);
        if (path.empty()) return false;
        std::error_code error;
        if (!old.empty() && std::filesystem::exists(old, error)) {
            if (!files.rename(old, path) || !recordIdentity(clip.id, path)) return false;
            continue;
        }
        if (error) return false;
        if (readPayload(clip.id, payload) != PayloadRead::Loaded || !files.create(path, clip, payload) ||
            !recordIdentity(clip.id, path)) return false;
    }
    return true;
}

bool Store::createGroup(const std::wstring& group) {
    if (group.empty() || !ensureFavoritesFolder()) return false;
    const auto target = groupPath(favorites_, group);
    return !target.empty() && GetFileAttributesW(target.c_str()) == INVALID_FILE_ATTRIBUTES &&
           !groupPath(favorites_, group, true).empty();
}

// A short group name can still put a child file outside the range of
// Windows APIs we use. Check the complete subtree before moving anything.
static bool canRelocateGroup(const std::filesystem::path& from, const std::filesystem::path& to) {
    namespace fs = std::filesystem;
    if (!plainDirectory(from) || to.native().size() >= MAX_PATH) return false;
    std::error_code error;
    for (fs::recursive_directory_iterator it(from, error), end; !error && it != end; it.increment(error)) {
        const auto& path = it->path();
        const auto attributes = GetFileAttributesW(path.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
            (to / path.lexically_relative(from)).native().size() >= MAX_PATH) return false;
    }
    return !error;
}

bool Store::renameGroup(const std::wstring& group, const std::wstring& next) {
    if (group.empty() || next.empty() || group == next) return false;
    const auto from = groupPath(favorites_, group);
    const auto to = groupPath(favorites_, next);
    if (from.empty() || to.empty() || from.parent_path() != to.parent_path()) return false;
    return canRelocateGroup(from, to) && MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool Store::moveGroup(const std::wstring& group, const std::wstring& parent) {
    namespace fs = std::filesystem;
    if (group.empty() || !validGroup(group) || !validGroup(parent)) return false;
    const auto from = groupPath(favorites_, group);
    const auto dest = groupPath(favorites_, parent);
    if (from.empty() || dest.empty() || from.parent_path() == dest) return false;
    for (auto p = fs::path(parent); !p.empty(); p = p.parent_path()) {
        if (CompareStringOrdinal(p.c_str(), -1, group.c_str(), -1, TRUE) == CSTR_EQUAL) return false;
    }
    const auto next = dest / from.filename();
    if (GetFileAttributesW(next.c_str()) != INVALID_FILE_ATTRIBUTES || !canRelocateGroup(from, next)) return false;
    return MoveFileExW(from.c_str(), next.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool Store::moveFavorites(const std::vector<uint64_t>& ids, const std::wstring& target) {
    if (!db_ || ids.empty() || ids.size() > items_.size() ||
        std::set<uint64_t>(ids.begin(), ids.end()).size() != ids.size()) return false;
    const auto dir = groupPath(favorites_, target);
    std::error_code error;
    if (dir.empty() || !std::filesystem::is_directory(dir, error)) return false;
    Transaction tx(db_);
    if (!tx) return false;
    NoteChanges files(favorites_, db_);
    for (const auto id : ids) {
        const auto* it = find(id);
        if (!it || !it->pinned) return false;
        if (it->group == target) continue;
        auto moved = *it;
        moved.group = target;
        Statement row(db_, "UPDATE clips SET group_name=? WHERE id=? AND pinned<>0");
        if (!updateNote(files, moved, nullptr) || !row || !row.bind(1, target) ||
            !row.bind(2, static_cast<int64_t>(id)) || row.step() != SQLITE_DONE ||
            sqlite3_changes(db_) != 1) return false;
    }
    if (!tx.commit()) return false;
    files.commit();
    return refresh();
}

bool Store::changeFavoritesFolder(const std::filesystem::path& path) {
    if (!db_ || heldCount() || !path.is_absolute()) return false;
    std::error_code error;
    if (path != path.lexically_normal() || path == path.root_path()) return false;
    if (std::filesystem::equivalent(path, favorites_, error)) return plainDirectory(path);
    // Check ancestry before creating anything, including when a nested path doesn't yet exist.
    // Never import the old tree as a child of its own copy, or vice versa.
    for (auto p = path.parent_path(); !p.empty(); p = p.parent_path()) {
        if (_wcsicmp(p.c_str(), favorites_.c_str()) == 0 || std::filesystem::equivalent(p, favorites_, error))
            return false;
        if (p == p.root_path()) break;
    }
    for (auto p = favorites_.parent_path(); !p.empty(); p = p.parent_path()) {
        if (_wcsicmp(p.c_str(), path.c_str()) == 0 || std::filesystem::equivalent(p, path, error)) return false;
        if (p == p.root_path()) break;
    }
    std::filesystem::create_directories(path, error);
    if (error || !plainDirectory(path)) return false;
    Transaction tx(db_);
    NoteChanges files(path, db_);
    for (const auto& group : groups_) if (groupPath(path, group, true).empty()) return false;
    if (!tx || !materializeNotes(files, true)) return false;
    Statement save(db_, "INSERT OR REPLACE INTO favorite_config VALUES(1,?)");
    const bool portable = std::filesystem::equivalent(path, folder_ / L"Favorites", error);
    if (!save || !save.bind(1, portable ? std::wstring{} : path.wstring()) ||
        save.step() != SQLITE_DONE || !tx.commit()) return false;
    files.commit();
    favorites_ = path;
    missingSince_.clear();
    lastRead_.clear();
    return true;
}

bool Store::recordIdentity(uint64_t id, const std::filesystem::path& path) {
    const auto key = noteIdentity(path);
    if (key.empty()) return true; // Preserve the last known identity during a temporary lock.
    Statement save(db_, "INSERT OR REPLACE INTO favorite_file_ids(clip_id,identity) VALUES(?,?)");
    return save && save.bind(1, static_cast<int64_t>(id)) && save.bind(2, key) && save.step() == SQLITE_DONE;
}

// Bind an existing file in the caller's transaction. save() would export it
// again under a different name, which would turn into another new favorite.
bool Store::adoptNote(const std::filesystem::path& path, const std::wstring& body,
                      const std::vector<uint8_t>& encoded) {
    Clip clip;
    clip.kind = Kind::Markdown;
    clip.pinned = true;
    clip.title = path.stem().wstring();
    const auto relative = path.lexically_relative(favorites_);
    clip.group = relative.parent_path().wstring();
    clip.text = body.substr(0, TextLimit + 1);
    clip.source = L"Markdown";
    if (!normalize(clip) || !insert(db_, clip, encoded)) return false;
    const auto id = sqlite3_last_insert_rowid(db_);
    Statement mark(db_, "INSERT INTO favorite_notes(clip_id) VALUES(?)");
    Statement name(db_, "INSERT INTO favorite_names(clip_id,filename) VALUES(?,?)");
    return mark && mark.bind(1, id) && mark.step() == SQLITE_DONE &&
           name && name.bind(1, id) && name.bind(2, relative.wstring()) &&
           name.step() == SQLITE_DONE && recordIdentity(id, path);
}

bool Store::reconcileNotes(NoteChanges& edits, std::vector<std::wstring>& groups, bool& changed, bool& complete,
                           NoteStamps& nextRead, NoteSnapshot& snapshot) {
    namespace fs = std::filesystem;
    std::map<int64_t, const Clip*> byId;
    for (const auto& clip : items_)
        if (clip.pinned) byId.emplace(static_cast<int64_t>(clip.id), &clip);
    struct Note {
        int64_t id;
        std::wstring name, key;
        const Clip* clip;
        const fs::path* match = nullptr;
    };
    std::vector<Note> notes;
    {
        Statement rows(db_, "SELECT n.clip_id,n.filename,f.identity FROM favorite_names n "
                            "LEFT JOIN favorite_file_ids f ON n.clip_id=f.clip_id");
        if (!rows) return false;
        int result;
        while ((result = rows.step()) == SQLITE_ROW) {
            const auto id = rows.number(0);
            const auto it = byId.find(id);
            if (it != byId.end()) notes.push_back({id, rows.text(1), rows.text(2), it->second});
        }
        if (result != SQLITE_DONE) return false;
    }
    // Older builds kept the group only in SQLite. Move the registered file
    // once, and only if it hasn't already been moved by the user.
    for (auto& note : notes) {
        if (note.clip->group.empty() || fs::path(note.name).has_parent_path()) continue;
        const auto old = favoriteFile(note.id);
        if (old.empty() || GetFileAttributesW(old.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        Clip grouped = *note.clip;
        if (!normalize(grouped)) { complete = false; continue; }
        if (!note.key.empty() && noteIdentity(old) != note.key) continue;
        const auto next = assignNoteName(edits, grouped, old);
        if (next.empty() || !edits.rename(old, next)) return false;
        if (grouped.kind == Kind::Image) {
            Clip flat = grouped;
            flat.group.clear();
            if (!edits.update(next, noteBody(flat, {}), noteBody(grouped, {}))) return false;
        }
        if (!recordIdentity(note.id, next)) return false;
        note.name = next.lexically_relative(favorites_).wstring();
        note.key = noteIdentity(next);
        changed = true;
    }
    // Legacy migrations above may have changed the tree since observation.
    if (changed) snapshot = scanNotes(favorites_);
    if (!snapshot.index || snapshot.index->root != favorites_) return false;
    const auto& observed = *snapshot.index;
    groups = observed.groups;
    struct File { fs::path path, relative; std::wstring key; bool claimed = false; };
    std::vector<File> files;
    std::map<std::wstring, size_t> identities;
    for (const auto& [relative, entry] : observed.files) {
        if (!entry.identity.empty()) {
            auto [pos, unique] = identities.emplace(entry.identity, files.size());
            if (!unique) pos->second = SIZE_MAX; // Ambiguous hard links.
        }
        files.push_back({favorites_ / relative, relative, entry.identity});
    }
    // Resolve all file identities before looking at names. This also handles
    // exchanging the names of two different files, even with identical bodies.
    for (auto& note : notes) {
        const auto found = identities.find(note.key);
        if (found == identities.end() || found->second == SIZE_MAX) continue;
        auto& file = files[found->second];
        if (file.claimed) return false;
        note.match = &file.relative;
        file.claimed = true;
    }
    // Editors often replace a file on save. Index the remaining names
    // once instead of repeatedly scanning the entire folder.
    const auto lessName = [](const fs::path& a, const fs::path& b) {
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    };
    std::map<fs::path, File*, decltype(lessName)> available(lessName);
    for (auto& file : files)
        if (!file.claimed && !available.emplace(file.relative, &file).second) return false;
    for (auto& note : notes) {
        if (note.match) continue;
        const auto slot = available.find(note.name);
        if (slot == available.end()) continue;
        auto& file = *slot->second;
        note.match = &file.relative;
        file.claimed = true;
        if (file.key != note.key && !recordIdentity(note.id, file.path)) return false;
        available.erase(slot);
    }

    // Some sync clients move by copy + delete, changing the file ID. Match
    // orphaned files by body only when unique in both directions. For modern
    // entries also require the same filename to avoid unrelated text matches.
    std::set<fs::path> unclaimed;
    for (const auto& pair : available) unclaimed.insert(pair.first.filename());
    std::map<std::wstring, Note*> legacy;
    for (auto& note : notes) {
        if (unclaimed.empty() || note.match) continue;
        if (!note.key.empty() && !unclaimed.count(fs::path(note.name).filename())) continue;
        Payload payload;
        if (readPayload(note.clip->id, payload) != PayloadRead::Loaded) continue;
        auto [pos, unique] = legacy.emplace(noteBody(*note.clip, payload), &note);
        if (!unique) pos->second = nullptr;
    }
    if (!legacy.empty()) {
        for (auto& file : files) {
            std::wstring body;
            if (file.claimed || !snapshot.read(file.relative, body)) continue;
            auto found = legacy.find(body);
            if (found == legacy.end() || !found->second) continue;
            auto& note = *found->second;
            if (!note.key.empty() && fs::path(note.name).filename() != file.relative.filename()) continue;
            if (!note.match) note.match = &file.relative;
            else { note.match = nullptr; found->second = nullptr; }
        }
        for (const auto& note : notes) {
            if (!note.match) continue;
            const auto it = available.find(*note.match);
            if (it != available.end()) it->second->claimed = true;
        }
    }

    // A directory notification also fires between the two halves of a save.
    // Require two complete scans separated in time before detaching a note.
    const auto now = GetTickCount64();
    std::map<int64_t, uint64_t> pending;
    bool reservedName = false;
    std::set<int64_t> held;
    {
        Statement holds(db_, "SELECT clip_id FROM favorite_missing");
        if (!holds) return false;
        int rc;
        while ((rc = holds.step()) == SQLITE_ROW) held.insert(holds.number(0));
        if (rc != SQLITE_DONE) return false;
    }
    const auto absentCount = static_cast<size_t>(std::count_if(notes.begin(), notes.end(),
        [](const Note& note) { return !note.match; }));
    // A folder move or cloud placeholder must not look like a series of ordinary deletes.
    const bool bulk = absentCount >= 5 || (absentCount >= 3 && absentCount * 2 >= notes.size());
    std::set<fs::path, decltype(lessName)> occupied(lessName);
    if (absentCount) for (const auto& note : notes) if (note.match) occupied.insert(*note.match);
    bool blockingRename = false;
    for (const auto& note : notes) {
        if (note.match) {
            if (held.count(note.id)) {
                Statement release(db_, "DELETE FROM favorite_missing WHERE clip_id=?");
                if (!release || !release.bind(1, note.id) || release.step() != SQLITE_DONE) return false;
                changed = true;
            }
            continue;
        }
        const auto previous = missingSince_.find(note.id);
        const auto since = previous == missingSince_.end() ? now : previous->second;
        const auto path = favoriteFile(note.id);
        if (path.empty()) { complete = false; continue; }
        const bool replacedByRename = occupied.count(note.name) != 0;
        const auto attrs = GetFileAttributesW(path.c_str());
        const auto reason = GetLastError();
        if (!replacedByRename && (attrs != INVALID_FILE_ATTRIBUTES ||
            (reason != ERROR_FILE_NOT_FOUND && reason != ERROR_PATH_NOT_FOUND) ||
            GetFileAttributesW(favorites_.c_str()) == INVALID_FILE_ATTRIBUTES)) {
            complete = false; // Inaccessible, reparse point, or directory offline.
            continue;
        }
        if (bulk || held.count(note.id)) {
            if (!held.count(note.id)) {
                Statement hold(db_, "INSERT INTO favorite_missing VALUES(?,strftime('%s','now'))");
                if (!hold || !hold.bind(1, note.id) || hold.step() != SQLITE_DONE) return false;
                changed = true;
            }
            blockingRename |= replacedByRename;
            continue;
        }
        if (now - since < 1500) {
            pending.emplace(note.id, since);
            reservedName |= replacedByRename;
            continue;
        }
        if (!detachFavorite(note.id, false)) return false;
        changed = true;
    }
    // Only the observation of a missing path survives a deferred rename. Never
    // import the incoming file as the old clip while its old name is reserved.
    missingSince_.swap(pending);
    if (reservedName) return false;
    if (blockingRename) {
        complete = false;
        syncProblem_ = L"缺失的文件名已被移动中的收藏占用，请先检查收藏目录。";
        return true;
    }

    // Free the old unique names inside the transaction before a batch rename.
    // ':' cannot occur in a real Windows filename. No files are written here.
    for (const auto& note : notes) {
        if (!note.match || note.match->native() == note.name) continue;
        Statement release(db_, "UPDATE favorite_names SET filename=':moving:'||clip_id WHERE clip_id=?");
        if (!release || !release.bind(1, note.id) || release.step() != SQLITE_DONE) return false;
    }
    for (const auto& note : notes) {
        if (!note.match || note.match->native() == note.name) continue;
        const auto path = favorites_ / *note.match;
        auto moved = *note.clip;
        moved.group = note.match->parent_path().wstring();
        if (note.match->filename() != fs::path(note.name).filename()) moved.title = note.match->stem().wstring();
        if (moved.kind == Kind::Image && noteBody(*note.clip, {}) != noteBody(moved, {})) {
            std::wstring current;
            if (readNote(path, current) && current == noteBody(*note.clip, {}) &&
                !edits.update(path, current, noteBody(moved, {}))) return false;
        }
        Statement name(db_, "UPDATE favorite_names SET filename=? WHERE clip_id=?");
        Statement title(db_, "UPDATE clips SET title=?,group_name=? WHERE id=? AND pinned<>0");
        if (!name || !name.bind(1, note.match->native()) || !name.bind(2, note.id) ||
            name.step() != SQLITE_DONE || !title || !title.bind(1, moved.title) || !title.bind(2, moved.group) ||
            !title.bind(3, note.id) || title.step() != SQLITE_DONE || !recordIdentity(note.id, path)) return false;
        changed = true;
    }
    // Apply all external text edits in the same transaction. A successful scan
    // refreshes the in-memory list once. The stamps contain no clipboard data.
    int64_t count = -1, bytes = 0;
    for (const auto& note : notes) {
        if (!note.match || !isTextNote(*note.clip)) continue;
        const auto& stamp = observed.files.at(*note.match).stamp;
        const auto previous = lastRead_.find(note.id);
        if (!stamp.empty() && previous != lastRead_.end() && previous->second == stamp) {
            nextRead.emplace(note.id, stamp);
            continue;
        }
        std::wstring body;
        Payload old;
        if (!snapshot.read(*note.match, body) ||
            readPayload(note.id, old) != PayloadRead::Loaded) {
            complete = false;
            syncProblem_ = L"无法读取 " + note.match->wstring() + L"，请检查文件占用、大小或编码。";
            continue;
        }
        if (body != plainText(old)) {
            if (count < 0 && !storageUsage(db_, count, bytes)) return false;
            const auto encoded = encodePayload(makeTextPayload(body));
            const bool rich = note.clip->kind == Kind::RichText;
            int64_t delta = static_cast<int64_t>(encoded.size());
            if (!rich) {
                delta -= 1;
                for (const auto& part : old) delta -= 5 + static_cast<int64_t>(part.bytes.size());
            }
            if (encoded.empty() || (rich && count >= MaxClips) || bytes + delta > MaxStoredPayload) {
                complete = false;
                syncProblem_ = L"容量不足，未更新 " + note.match->wstring();
                continue;
            }
            auto updated = *note.clip;
            updated.kind = Kind::Markdown;
            updated.group = note.match->parent_path().wstring();
            if (note.match->filename() != fs::path(note.name).filename())
                updated.title = note.match->stem().wstring();
            updated.text = body.substr(0, TextLimit + 1);
            if (!normalize(updated) || !replaceRow(updated, encoded, rich, rich)) return false;
            if (rich) count = -1; // The backup may have displaced an ordinary history item.
            else bytes += delta;
            changed = true;
        }
        if (!stamp.empty()) nextRead.emplace(note.id, stamp);
    }
    // New files must not evict clipboard history. A single oversized import
    // should not roll back successful renames and removals.
    for (const auto& file : files) {
        if (file.claimed) continue;
        if (!file.key.empty() && identities.at(file.key) == SIZE_MAX) continue;
        bool restored = false;
        if (!reconnectFavorite(edits, file.path, file.key, restored)) return false;
        if (restored) {
            changed = true;
            count = -1;
            continue;
        }
        if (count < 0 && !storageUsage(db_, count, bytes)) return false;
        if (count >= MaxClips) { complete = false; syncProblem_ = L"记录已达上限，未导入 " + file.relative.wstring(); break; }
        std::wstring body;
        if (!snapshot.read(file.relative, body)) {
            complete = false;
            syncProblem_ = L"无法读取 " + file.relative.wstring() + L"，请检查文件占用、大小或 UTF-8 编码。";
            continue;
        }
        const auto encoded = encodePayload(makeTextPayload(body));
        const auto size = static_cast<int64_t>(encoded.size());
        if (!size || bytes + size > MaxStoredPayload) {
            complete = false;
            syncProblem_ = L"空间不足，未导入 " + file.relative.wstring();
            continue;
        }
        if (!adoptNote(file.path, body, encoded)) return false;
        const auto& stamp = observed.files.at(file.relative).stamp;
        if (!stamp.empty()) nextRead.emplace(sqlite3_last_insert_rowid(db_), stamp);
        ++count;
        bytes += size;
        changed = true;
    }
    return true;
}

bool Store::ensureFavoritesFolder() {
    std::error_code error;
    if (plainDirectory(favorites_)) return true;
    if (GetFileAttributesW(favorites_.c_str()) != INVALID_FILE_ATTRIBUTES) {
        missingSince_.clear();
        return false;
    }
    // Never turn a missing drive or a moved folder into a mass unpin.
    Statement known(db_, "SELECT 1 FROM favorite_names LIMIT 1");
    if (!known || known.step() != SQLITE_DONE) { missingSince_.clear(); return false; }
    std::filesystem::create_directories(favorites_, error);
    return !error && plainDirectory(favorites_);
}

bool Store::checkFileRecovery() {
    const auto state = NoteChanges::recover(db_, favorites_);
    recoveryPending_ = state == FileRecovery::Unavailable;
    recoveryConflict_ |= state == FileRecovery::PreservedConflict;
    return !recoveryPending_;
}

bool Store::syncFavorites(bool& changed, bool forceRead, NoteSnapshot* observed) {
    changed = false;
    syncProblem_.clear();
    if (forceRead) lastRead_.clear();
    if (!db_ || (recoveryPending_ && !checkFileRecovery()) || !ensureFavoritesFolder()) return false;
    NoteSnapshot local;
    if (!observed) {
        local = scanNotes(favorites_);
        observed = &local;
    }
    if (!observed->index || observed->index->root != favorites_) {
        syncProblem_ = L"收藏目录读取不完整，本次未处理删除，稍后重试。";
        return false;
    }
    bool ok = true;
    std::vector<std::wstring> groups;
    NoteStamps nextRead;
    {
        Transaction tx(db_);
        NoteChanges files(favorites_, db_);
        const auto before = sqlite3_total_changes(db_);
        if (!tx || !materializeNotes(files, false)) return false;
        if (sqlite3_total_changes(db_) != before) *observed = scanNotes(favorites_);
        if (!reconcileNotes(files, groups, changed, ok, nextRead, *observed) || !tx.commit()) {
            changed = false;
            return false;
        }
        files.commit();
    }
    if (changed && !refresh()) return false;
    if (groups != groups_) { groups_ = std::move(groups); changed = true; }
    lastRead_.swap(nextRead);
    return ok;
}

bool Store::updateNote(NoteChanges& files, const Clip& clip, const Payload* replacement) {
    const auto* it = find(clip.id);
    if (!it) return false;
    if (!it->pinned && !clip.pinned) return true;
    if (it->pinned && clip.pinned) {
        const auto old = favoriteFile(clip.id);
        if (old.empty()) return false;
        if (replacement) {
            Payload previous;
            if (readPayload(clip.id, previous) != PayloadRead::Loaded ||
                !files.update(old, plainText(previous), plainText(*replacement))) return false;
        }
        if (it->title == clip.title && it->group == clip.group)
            return !replacement || recordIdentity(clip.id, old);
        if (clip.kind == Kind::Image && noteBody(*it, {}) != noteBody(clip, {}) &&
            !files.update(old, noteBody(*it, {}), noteBody(clip, {}))) return false;
        const auto next = assignNoteName(files, clip, old);
        return !next.empty() && files.rename(old, next) && recordIdentity(clip.id, next);
    }
    Payload previous;
    if (readPayload(clip.id, previous) != PayloadRead::Loaded) return false;
    if (!it->pinned) {
        if (!ensureFavoritesFolder()) return false;
        Statement discard(db_, "DELETE FROM favorite_trash WHERE clip_id=?");
        if (!discard || !discard.bind(1, static_cast<int64_t>(clip.id)) || discard.step() != SQLITE_DONE) return false;
        const auto path = assignNoteName(files, clip);
        return !path.empty() && files.create(path, clip, replacement ? *replacement : previous) &&
               recordIdentity(clip.id, path);
    }
    const auto path = favoriteFile(clip.id);
    if (path.empty() || !files.remove(path, *it, previous)) return false;
    return archiveFavorite(clip.id, false);
}

bool Store::capture(Clip clip, Payload payload, uint64_t* savedId) {
    return save(std::move(clip), payload, true, savedId);
}

bool Store::add(Clip clip, Payload payload, uint64_t* savedId) {
    return save(std::move(clip), payload, false, savedId);
}

bool Store::save(Clip clip, const Payload& payload, bool deduplicate, uint64_t* savedId) {
    if (savedId) *savedId = 0;
    if (!db_ || (historyWriter_ && (clip.pinned || !deduplicate)) || !normalize(clip)) return false;
    const auto encoded = encodePayload(payload);
    if (encoded.empty()) return false;

    Transaction edit(db_);
    if (!edit) return false;
    if (deduplicate) {
        // Resolve the most recent row under the write lock, including commits
        // from other connections not yet displayed by the window.
        int64_t id = 0;
        {
            Statement latest(db_, "SELECT id FROM clips WHERE NOT EXISTS "
                "(SELECT 1 FROM favorite_trash WHERE clip_id=clips.id AND hidden=1) "
                "ORDER BY copied DESC,id DESC LIMIT 1");
            if (!latest) return false;
            const auto step = latest.step();
            if (step == SQLITE_ROW) id = latest.number(0);
            else if (step != SQLITE_DONE) return false;
        }
        // A user-authored template must not lose expansion on an identical copy.
        if (id) {
            Statement recent(db_, "UPDATE clips SET copied=?,source=CASE WHEN source=? THEN source ELSE ? END "
                                  "WHERE id=? AND payload=?");
            if (!recent || !recent.bind(1, clip.copied) || !recent.bind(2, std::wstring(manualSource)) ||
                !recent.bind(3, clip.source) || !recent.bind(4, id) || !recent.bind(5, encoded) ||
                recent.step() != SQLITE_DONE) return false;
            if (sqlite3_changes(db_) != 0) {
                Statement extend(db_, "UPDATE history_expiry SET expires=? + "
                    "(SELECT days*86400 FROM privacy_settings WHERE id=1) WHERE clip_id=?");
                if (!extend || !extend.bind(1,std::time(nullptr)) || !extend.bind(2,id) ||
                    extend.step()!=SQLITE_DONE || !edit.commit() || !refresh()) return false;
                if (savedId) *savedId = static_cast<uint64_t>(id);
                return true;
            }
        }
    }
    NoteChanges files(favorites_, db_);
    if (!insert(db_, clip, encoded)) return false;
    const auto id = sqlite3_last_insert_rowid(db_);
    // Only new automatic captures are eligible. Never schedule pre-existing
    // history, an explicit note, or a deduplication hit for removal.
    if (deduplicate && !clip.pinned) {
        Statement schedule(db_, "INSERT INTO history_expiry SELECT ?,? + days*86400 FROM privacy_settings "
                                 "WHERE id=1 AND days IN (1,7,30,90)");
        if (!schedule || !schedule.bind(1,id) || !schedule.bind(2,std::time(nullptr)) ||
            schedule.step()!=SQLITE_DONE) return false;
    }
    if (!prune(db_, id) || (clip.pinned && !materializeNotes(files, false)) || !edit.commit()) return false;
    files.commit();
    if (!refresh()) return false;
    if (savedId) *savedId = static_cast<uint64_t>(id);
    return true;
}

static bool cancelExpiry(sqlite3* db, uint64_t id) {
    Statement remove(db, "DELETE FROM history_expiry WHERE clip_id=?");
    return remove && remove.bind(1, static_cast<int64_t>(id)) && remove.step() == SQLITE_DONE;
}

bool Store::update(Clip clip) {
    if (!db_ || !normalize(clip)) return false;
    if (!clip.pinned && !favoriteFile(clip.id).empty()) {
        clip.group.clear();
        clip.copied = (std::max)(clip.copied, static_cast<int64_t>(std::time(nullptr)));
    }
    Transaction edit(db_);
    NoteChanges files(favorites_, db_);
    if (!edit || !updateNote(files, clip, nullptr)) return false;
    Statement row(db_, "UPDATE clips SET copied=?,kind=?,pinned=?,title=?,preview=CASE WHEN ?11 THEN preview ELSE ?5 END,"
                       "source=?6,group_name=?7,tags=?8,keyword=?9 WHERE id=?10");
    const auto id = static_cast<int64_t>(clip.id);
    if (!row || !bindClip(row, clip) || !row.bind(10, id) || !row.bind(11, clip.abbreviated) || row.step() != SQLITE_DONE ||
        sqlite3_changes(db_) != 1 || !cancelExpiry(db_,id) || !prune(db_, id) || !edit.commit()) return false;
    files.commit();
    return refresh();
}

bool Store::replace(Clip clip, Payload payload, bool preserveRich) {
    if (!db_ || !normalize(clip)) return false;
    if (!clip.pinned && !favoriteFile(clip.id).empty()) {
        clip.group.clear();
        clip.copied = (std::max)(clip.copied, static_cast<int64_t>(std::time(nullptr)));
    }
    const auto encoded = encodePayload(payload);
    if (encoded.empty()) return false;

    Transaction edit(db_);
    NoteChanges files(favorites_, db_);
    if (!edit || !updateNote(files, clip, &payload)) return false;
    if (!replaceRow(clip, encoded, preserveRich, true) || !edit.commit()) return false;
    files.commit();
    return refresh();
}

bool Store::replaceRow(const Clip& clip, const std::vector<uint8_t>& encoded, bool preserveRich, bool trimHistory) {
    const auto id = static_cast<int64_t>(clip.id);
    int64_t original = 0;
    if (!saveVersion(clip.id)) return false;
    Payload previous;
    if (readPayload(clip.id, previous) != PayloadRead::Loaded) return false;
    std::vector<uint8_t> restricted;
    if (std::any_of(previous.begin(), previous.end(), [](const Part& p) { return p.format == Format::NoCloud; })) {
        Payload next;
        if (!decodePayload(encoded.data(), encoded.size(), &next)) return false;
        preservePrivacy(previous, next);
        restricted = encodePayload(next);
        if (restricted.empty()) return false;
    }
    if (preserveRich) {
        // Copy the original formats atomically. The edited row keeps its ID, pins and shortcut bindings.
        Statement backup(db_, "INSERT INTO clips(copied,kind,pinned,title,preview,source,group_name,tags,keyword,payload) "
            "SELECT ?,kind,0,'[原富文本] ' || substr(title,1,240),preview,source,'','','',payload "
            "FROM clips WHERE id=? AND kind=?");
        if (!backup || !backup.bind(1, std::max<int64_t>(1, clip.copied - 1)) || !backup.bind(2, id) ||
            !backup.bind(3, static_cast<int64_t>(Kind::RichText)) ||
            backup.step() != SQLITE_DONE || sqlite3_changes(db_) != 1) return false;
        original = sqlite3_last_insert_rowid(db_);
    }
    Statement row(db_, "UPDATE clips SET copied=?,kind=?,pinned=?,title=?,preview=?,source=?,group_name=?,tags=?,"
                       "keyword=?,payload=? WHERE id=?");
    if (!row || !bindClip(row, clip) || !row.bind(10, restricted.empty() ? encoded : restricted) || !row.bind(11, id) ||
        row.step() != SQLITE_DONE || sqlite3_changes(db_) != 1) return false;
    return cancelExpiry(db_,id) && (!trimHistory || prune(db_, id, original));
}

bool Store::readRestoredText(uint64_t id, const std::filesystem::path& path) {
    Statement row(db_, (std::string("SELECT ") + Columns + ",length(payload) FROM clips WHERE id=?").c_str());
    if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_ROW) return false;
    auto clip = readClip(row);
    if (!isTextNote(clip)) return true;
    Payload data;
    std::wstring text;
    if (!readNote(path, text) || readPayload(id, data) != PayloadRead::Loaded) return false;
    if (plainText(data) == text) return true;
    const auto encoded = encodePayload(makeTextPayload(text));
    int64_t count = 0, used = 0;
    if (encoded.empty() || !storageUsage(db_, count, used) ||
        used - row.number(10) + static_cast<int64_t>(encoded.size()) > MaxStoredPayload) return false;
    clip.text = text.substr(0, TextLimit + 1);
    clip.kind = Kind::Markdown;
    return normalize(clip) && replaceRow(clip, encoded, false, false);
}

bool Store::restoreVersion(NoteChanges& files, uint64_t id, int64_t version) {
    const auto* source = find(id);
    if (!source || !source->pinned || !isTextNote(*source)) return false;
    auto clip = *source;
    Payload body;
    {
        Statement row(db_, "SELECT kind,preview,payload FROM favorite_versions WHERE version=? AND clip_id=?");
        if (!row || !row.bind(1, version) || !row.bind(2, static_cast<int64_t>(id)) ||
            row.step() != SQLITE_ROW || !validKind(row.number(0)) ||
            !decodePayload(row.blob(2), row.bytes(2), &body)) return false;
        clip.kind = static_cast<Kind>(row.number(0));
        clip.text = row.text(1);
    }
    const auto bytes = encodePayload(body);
    // Restoring a version must not evict unrelated history.
    int64_t count = 0, used = 0;
    Statement original(db_, "SELECT length(payload) FROM clips WHERE id=?");
    if (!original || !original.bind(1, static_cast<int64_t>(id)) || original.step() != SQLITE_ROW ||
        !storageUsage(db_, count, used) || bytes.empty() ||
        used - original.number(0) + static_cast<int64_t>(bytes.size()) > MaxStoredPayload) return false;
    return isTextNote(clip) && updateNote(files, clip, &body) && replaceRow(clip, bytes, false, false);
}

bool Store::eraseMany(const std::vector<uint64_t>& ids) {
    if (!db_ || ids.empty() || ids.size() > items_.size()) return false;
    const std::set<uint64_t> unique(ids.begin(), ids.end());
    if (unique.size() != ids.size() || unique.count(0)) return false;
    Transaction edit(db_);
    if (!edit) return false;
    NoteChanges files(favorites_, db_);
    for (const auto id : ids) {
        const auto* clip = find(id);
        if (!clip) return false;
        if (clip->pinned) {
            Payload previous;
            const auto path = favoriteFile(id);
            if (path.empty() || readPayload(id, previous) != PayloadRead::Loaded ||
                !files.remove(path, *clip, previous) || !detachFavorite(id, true)) return false;
            continue;
        }
        // Bindings can change while a removed favorite remains in History.
        Statement hide(db_, "UPDATE favorite_trash SET hidden=1,slots=coalesce("
                            "(SELECT sum(1 << slot) FROM shortcuts WHERE clip_id=?1),0) WHERE clip_id=?1");
        if (!hide || !hide.bind(1, static_cast<int64_t>(id)) || hide.step() != SQLITE_DONE) return false;
        if (sqlite3_changes(db_)) {
            Statement clear(db_, "DELETE FROM shortcuts WHERE clip_id=?");
            if (!clear || !clear.bind(1, static_cast<int64_t>(id)) || clear.step() != SQLITE_DONE) return false;
            continue;
        }
        Statement row(db_, "DELETE FROM clips WHERE id=?");
        if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_DONE ||
            sqlite3_changes(db_) != 1) return false;
    }
    if (!edit.commit()) return false;
    files.commit();
    return refresh();
}

bool Store::load(uint64_t id, Payload& payload) const {
    if (!find(id) || readPayload(id, payload) != PayloadRead::Loaded) return false;
    const auto* it = find(id);
    if (it && it->pinned && isTextNote(*it)) {
        std::wstring body;
        const auto path = favoriteFile(id);
        // During a filename swap another note can briefly occupy this path.
        // Keep using the cached payload until reconciliation confirms the mapping.
        Statement identity(db_, "SELECT identity FROM favorite_file_ids WHERE clip_id=?");
        if (identity && identity.bind(1, static_cast<int64_t>(id)) && identity.step() == SQLITE_ROW &&
            !path.empty() && noteIdentity(path) == identity.text(0) &&
            readNote(path, body) && body != plainText(payload)) payload = makeTextPayload(body);
    }
    return !payload.empty();
}

PayloadRead Store::outputSnapshot(uint64_t id, Payload& payload) const {
    payload.clear();
    const auto* item = find(id);
    if (!item) return PayloadRead::Unavailable;
    Payload snapshot;
    const auto result = readPayload(id, snapshot);
    if (result != PayloadRead::Loaded) return result;
    if (item->pinned && isTextNote(*item)) {
        const auto path = favoriteFile(id);
        std::wstring body;
        if (path.empty() || !readNote(path, body)) return PayloadRead::Unavailable;
        // The file may have been replaced in place, or be in the middle of
        // a rename. Only the already reviewed database version can leave here.
        if (body != plainText(snapshot)) return PayloadRead::Changed;
    }
    payload = std::move(snapshot);
    return PayloadRead::Loaded;
}

PayloadRead Store::readPayload(uint64_t id, Payload& payload) const {
    payload.clear();
    if (!db_) return PayloadRead::Unavailable;
    Statement row(db_, "SELECT payload FROM clips WHERE id=?");
    const int result = row && row.bind(1, static_cast<int64_t>(id)) ? row.step() : sqlite3_errcode(db_);
    if (result == SQLITE_BUSY || result == SQLITE_LOCKED) return PayloadRead::Busy;
    if (result != SQLITE_ROW || !decodePayload(row.blob(0), row.bytes(0), &payload))
        return PayloadRead::Unavailable;
    return PayloadRead::Loaded;
}

bool Store::exportLibrary(const std::filesystem::path& file) const {
    if (!db_ || file.empty()) return false;
    std::error_code error;
    // A save dialog can return an arbitrary extension. Never replace a
    // managed Markdown file or attachment with a binary backup.
    const auto leaf = file.filename().wstring();
    // Win32 silently removes a trailing space or dot from a normal path.
    // Reject ambiguous names (including NTFS alternate streams) before I/O.
    if (leaf.empty() || leaf.back() == L'.' || leaf.back() == L' ' ||
        leaf.find(L':') != leaf.npos || leaf.find(L'\0') != leaf.npos) return false;
    const auto parent = std::filesystem::canonical(file.has_parent_path() ?
        file.parent_path() : std::filesystem::path(L"."), error);
    if (error) return false;
    const auto ext = file.extension().wstring();
    if (!_wcsicmp(ext.c_str(), L".md") || !_wcsicmp(ext.c_str(), L".png")) {
        for (auto dir = parent; !dir.empty(); dir = dir.parent_path()) {
            if (std::filesystem::equivalent(dir, favorites_, error)) return false;
            if (dir == dir.root_path()) break;
        }
    }
    const auto database = folder_ / L"clipnest.sqlite3";
    const bool ownDirectory = std::filesystem::equivalent(parent, folder_, error);
    for (const auto suffix : {L"", L"-journal", L"-wal", L"-shm"}) {
        const auto protectedFile = database.wstring() + suffix;
        if ((ownDirectory && _wcsicmp(leaf.c_str(), (database.filename().wstring() + suffix).c_str()) == 0) ||
            std::filesystem::equivalent(file, protectedFile, error)) return false;
    }
    GUID guid{};
    wchar_t unique[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, unique, 40)) return false;
    const auto temporary = file.parent_path() / (std::wstring(L".copipop-") + unique + L".tmp");
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    const auto count = static_cast<uint32_t>(std::count_if(items_.begin(), items_.end(), [](const Clip& clip) {
        return clip.pinned || !clip.group.empty() || !clip.keyword.empty();
    }));

    const auto query = std::string("SELECT ") + Columns + ",payload FROM clips WHERE " + Library +
        " AND id NOT IN (SELECT clip_id FROM favorite_trash WHERE hidden=1) ORDER BY id";
    Statement row(db_, query.c_str());
    bool valid = row && out.write(LibraryMagic.data(), LibraryMagic.size()) && writeNumber(out, count);
    uint32_t saved = 0;
    int result = SQLITE_DONE;
    while (valid && (result = row.step()) == SQLITE_ROW) {
        const auto* payload = row.blob(10);
        valid = writeClip(out, readClip(row), payload, row.bytes(10));
        ++saved;
    }
    out.close();
    if (valid && result == SQLITE_DONE && count == saved && out &&
        MoveFileExW(temporary.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::filesystem::remove(temporary, error);
    return false;
}

bool Store::importLibrary(const std::filesystem::path& file) {
    if (!db_) return false;
    std::error_code error;
    const auto length = std::filesystem::file_size(file, error);
    if (error || length > MaxStoredPayload + 64 * MiB) return false;

    std::ifstream in(file, std::ios::binary);
    std::array<char, LibraryMagic.size()> magic{};
    uint32_t count = 0;
    if (!in.read(magic.data(), magic.size()) || magic != LibraryMagic || !readNumber(in, count) || count > MaxClips) {
        return false;
    }
    Transaction edit(db_);
    if (!edit) return false;
    std::vector<uint8_t> payload;
    for (uint32_t entry = 0; entry < count; ++entry) {
        Clip clip;
        if (!readLibraryClip(in, clip, payload) || !importClip(db_, clip, payload)) return false;
    }
    NoteChanges files(favorites_, db_);
    if (in.peek() != std::char_traits<char>::eof() || !in.eof() || in.bad() || !prune(db_, 0) ||
        !materializeNotes(files, false) || !edit.commit()) return false;
    files.commit();
    return refresh();
}

bool Store::saveShortcut(unsigned slot, uint64_t id) {
    if (!db_ || slot < 1 || slot > SlotCount || (id && !find(id))) return false;
    Transaction edit(db_);
    if (!edit) return false;
    const auto previous = shortcut(slot);
    if (!id) {
        Statement row(db_, "DELETE FROM shortcuts WHERE slot=?");
        if (!row || !row.bind(1, slot) || row.step() != SQLITE_DONE) return false;
    } else {
        if (!cancelExpiry(db_,id)) return false;
        Statement row(db_, "INSERT OR REPLACE INTO shortcuts(slot,clip_id) VALUES(?,?)");
        if (!row || !row.bind(1, slot) || !row.bind(2, static_cast<int64_t>(id)) ||
            row.step() != SQLITE_DONE) return false;
    }
    const bool released = previous && previous != id;
    return (!released || prune(db_, 0)) && edit.commit() && (!released || refresh());
}

uint64_t Store::shortcut(unsigned slot) const {
    if (!db_ || slot < 1 || slot > SlotCount) return 0;
    Statement row(db_, "SELECT clip_id FROM shortcuts WHERE slot=?");
    if (!row || !row.bind(1, slot) || row.step() != SQLITE_ROW) return 0;
    return static_cast<uint64_t>(row.number(0));
}

} // namespace clipnest

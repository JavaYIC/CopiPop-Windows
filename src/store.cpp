#include "store.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winsqlite/winsqlite3.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <fstream>
#include <utility>

namespace clipnest {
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
constexpr const char* Columns = "id,copied,kind,pinned,title,preview,source,group_name,tags,keyword";

bool execute(sqlite3* db, const char* sql) {
    return sqlite3_exec(db, sql, nullptr, nullptr, nullptr) == SQLITE_OK;
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) {
        sqlite3_prepare_v2(db, sql, -1, &statement_, nullptr);
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    explicit operator bool() const { return statement_ != nullptr; }
    int step() { return sqlite3_step(statement_); }
    int64_t number(int column) const { return sqlite3_column_int64(statement_, column); }

    std::wstring text(int column) const {
        const auto* content = static_cast<const wchar_t*>(sqlite3_column_text16(statement_, column));
        return content ? std::wstring(content, sqlite3_column_bytes16(statement_, column) / sizeof(wchar_t))
                       : std::wstring{};
    }

    const uint8_t* blob(int column) const {
        return static_cast<const uint8_t*>(sqlite3_column_blob(statement_, column));
    }
    size_t bytes(int column) const { return static_cast<size_t>(sqlite3_column_bytes(statement_, column)); }

    bool bind(int position, int64_t value) {
        return sqlite3_bind_int64(statement_, position, value) == SQLITE_OK;
    }
    bool bind(int position, const std::wstring& value) {
        const auto bytes = static_cast<int>(value.size() * sizeof(wchar_t));
        return sqlite3_bind_text16(statement_, position, value.c_str(), bytes, SQLITE_TRANSIENT) == SQLITE_OK;
    }
    bool bind(int position, const std::vector<uint8_t>& value) {
        return sqlite3_bind_blob(statement_, position, value.data(), static_cast<int>(value.size()),
                                 SQLITE_STATIC) == SQLITE_OK;
    }

private:
    sqlite3_stmt* statement_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* db) : db_(db), active_(execute(db, "BEGIN IMMEDIATE")) {}
    ~Transaction() { if (active_) execute(db_, "ROLLBACK"); }
    explicit operator bool() const { return active_; }
    bool commit() {
        if (!active_ || !execute(db_, "COMMIT")) return false;
        active_ = false;
        return true;
    }

private:
    sqlite3* db_;
    bool active_;
};

bool validKind(int64_t kind) { return kind >= 0 && kind <= static_cast<int64_t>(Kind::Color); }

void truncate(std::wstring& value, size_t limit) {
    if (value.size() <= limit) return;
    value.resize(limit);
    if (value.back() >= 0xD800 && value.back() <= 0xDBFF) value.pop_back();
}

bool normalize(Clip& clip) {
    truncate(clip.title, TitleLimit);
    truncate(clip.text, TextLimit);
    truncate(clip.source, SourceLimit);
    truncate(clip.group, GroupLimit);
    truncate(clip.tags, TagsLimit);
    truncate(clip.keyword, KeywordLimit);
    if (clip.copied <= 0) {
        using namespace std::chrono;
        clip.copied = duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    }
    return validKind(static_cast<int64_t>(clip.kind));
}

Clip readClip(const Statement& row) {
    Clip clip;
    clip.id = static_cast<uint64_t>(row.number(0));
    clip.copied = row.number(1);
    clip.kind = static_cast<Kind>(row.number(2));
    clip.pinned = row.number(3) != 0;
    clip.title = row.text(4);
    clip.text = row.text(5);
    clip.source = row.text(6);
    clip.group = row.text(7);
    clip.tags = row.text(8);
    clip.keyword = row.text(9);
    return clip;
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

constexpr size_t FormatCount = static_cast<size_t>(Format::Files) + 1;

bool validPart(size_t format, size_t length, std::array<bool, FormatCount>& used) {
    if (format >= FormatCount || used[format] || length == 0 || length > MaxPayload) return false;
    used[format] = true;
    return true;
}

std::vector<uint8_t> encodePayload(const Payload& payload) {
    if (payload.empty() || payload.size() > FormatCount) return {};
    size_t total = sizeof(uint8_t) + payload.size() * (sizeof(uint8_t) + sizeof(uint32_t));
    std::array<bool, FormatCount> used{};
    for (const auto& part : payload) {
        if (!validPart(static_cast<size_t>(part.format), part.bytes.size(), used)) return {};
        total += part.bytes.size();
    }
    if (total > MaxPayload) return {};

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
    if (count == 0 || count > FormatCount) return false;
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
        if (length > size || !validPart(format, length, used)) return false;
        if (output) decoded.push_back({static_cast<Format>(format), {data, data + length}});
        data += length;
        size -= length;
    }
    if (size != 0) return false;
    if (output) *output = std::move(decoded);
    return true;
}

bool insert(sqlite3* db, const Clip& clip, const std::vector<uint8_t>& payload) {
    Statement row(db, "INSERT INTO clips(copied,kind,pinned,title,preview,source,group_name,tags,keyword,payload)"
                      " VALUES(?,?,?,?,?,?,?,?,?,?)");
    return row && bindClip(row, clip) && row.bind(10, payload) && row.step() == SQLITE_DONE;
}

bool prune(sqlite3* db, int64_t keep) {
    auto oldest = std::string("SELECT id FROM clips WHERE NOT ") + Library +
                  " AND id<>? ORDER BY copied ASC,id ASC";
    // A freshly saved ordinary item takes one of the 300 slots even if its timestamp was edited.
    const auto excess = std::string("DELETE FROM clips WHERE id IN (SELECT id FROM clips WHERE NOT ") +
        Library + " AND id<>? ORDER BY copied DESC,id DESC LIMIT -1 OFFSET "
        "(300-(SELECT COUNT(*) FROM clips WHERE id=? AND NOT " + Library + ")))";
    Statement trim(db, excess.c_str());
    if (!trim || !trim.bind(1, keep) || !trim.bind(2, keep) || trim.step() != SQLITE_DONE) return false;

    int64_t amount = 0;
    int64_t bytes = 0;
    {
        Statement totals(db, "SELECT COUNT(*),COALESCE(SUM(length(payload)),0) FROM clips");
        if (!totals || totals.step() != SQLITE_ROW) return false;
        amount = totals.number(0);
        bytes = totals.number(1);
    }
    while (amount > MaxClips || bytes > MaxStoredPayload) {
        int64_t id = 0;
        int64_t length = 0;
        {
            const auto query = "SELECT id,length(payload) FROM clips WHERE id=(" + oldest + " LIMIT 1)";
            Statement item(db, query.c_str());
            if (!item || !item.bind(1, keep) || item.step() != SQLITE_ROW) return false;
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
    return static_cast<bool>(in.read(reinterpret_cast<char*>(value.data()), count * sizeof(wchar_t)));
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
    if (!clip.pinned && clip.group.empty() && clip.keyword.empty()) return false;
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
            "PRAGMA foreign_keys=ON;PRAGMA cache_size=-512;PRAGMA synchronous=FULL;"
            "CREATE TABLE IF NOT EXISTS clips("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,copied INTEGER NOT NULL,kind INTEGER NOT NULL,"
            "pinned INTEGER NOT NULL,title TEXT NOT NULL,preview TEXT NOT NULL,source TEXT NOT NULL,"
            "group_name TEXT NOT NULL,tags TEXT NOT NULL,keyword TEXT NOT NULL,payload BLOB NOT NULL);"
            "CREATE INDEX IF NOT EXISTS clips_copied ON clips(copied DESC,id DESC);"
            "CREATE TABLE IF NOT EXISTS shortcuts(slot INTEGER PRIMARY KEY CHECK(slot BETWEEN 1 AND 9),"
            "clip_id INTEGER NOT NULL REFERENCES clips(id) ON DELETE CASCADE);";
        if (execute(db_, schema) && refresh()) return true;
    }
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
    return false;
}

bool Store::refresh() {
    const auto select = std::string("SELECT ") + Columns + " FROM clips ORDER BY copied DESC,id DESC";
    Statement row(db_, select.c_str());
    if (!row) return false;
    std::vector<Clip> next;
    next.reserve(items_.size());
    int result = SQLITE_DONE;
    while ((result = row.step()) == SQLITE_ROW) next.push_back(readClip(row));
    if (result != SQLITE_DONE) return false;
    items_.swap(next);
    return true;
}

bool Store::capture(Clip clip, Payload payload) { return save(std::move(clip), payload, true); }
bool Store::add(Clip clip, Payload payload) { return save(std::move(clip), payload, false); }

bool Store::save(Clip clip, const Payload& payload, bool deduplicate) {
    if (!db_ || !normalize(clip)) return false;
    const auto encoded = encodePayload(payload);
    if (encoded.empty()) return false;

    Transaction edit(db_);
    if (!edit) return false;
    if (deduplicate && !items_.empty()) {
        Statement recent(db_, "UPDATE clips SET copied=?,source=? WHERE id=? AND payload=?");
        if (!recent || !recent.bind(1, clip.copied) || !recent.bind(2, clip.source) ||
            !recent.bind(3, static_cast<int64_t>(items_.front().id)) || !recent.bind(4, encoded) ||
            recent.step() != SQLITE_DONE) return false;
        if (sqlite3_changes(db_) != 0) return edit.commit() && refresh();
    }
    return insert(db_, clip, encoded) && prune(db_, sqlite3_last_insert_rowid(db_)) && edit.commit() && refresh();
}

bool Store::update(Clip clip) {
    if (!db_ || !normalize(clip)) return false;
    Transaction edit(db_);
    if (!edit) return false;
    Statement row(db_, "UPDATE clips SET copied=?,kind=?,pinned=?,title=?,preview=?,source=?,group_name=?,tags=?,"
                       "keyword=? WHERE id=?");
    const auto id = static_cast<int64_t>(clip.id);
    return row && bindClip(row, clip) && row.bind(10, id) && row.step() == SQLITE_DONE &&
           sqlite3_changes(db_) > 0 && prune(db_, id) && edit.commit() && refresh();
}

bool Store::replace(Clip clip, Payload payload) {
    if (!db_ || !normalize(clip)) return false;
    const auto encoded = encodePayload(payload);
    if (encoded.empty()) return false;

    Transaction edit(db_);
    if (!edit) return false;
    Statement row(db_, "UPDATE clips SET copied=?,kind=?,pinned=?,title=?,preview=?,source=?,group_name=?,tags=?,"
                       "keyword=?,payload=? WHERE id=?");
    const auto id = static_cast<int64_t>(clip.id);
    return row && bindClip(row, clip) && row.bind(10, encoded) && row.bind(11, id) && row.step() == SQLITE_DONE &&
           sqlite3_changes(db_) > 0 && prune(db_, id) && edit.commit() && refresh();
}

bool Store::erase(uint64_t id) {
    if (!db_) return false;
    Statement row(db_, "DELETE FROM clips WHERE id=?");
    return row && row.bind(1, static_cast<int64_t>(id)) && row.step() == SQLITE_DONE &&
           sqlite3_changes(db_) > 0 && refresh();
}

bool Store::load(uint64_t id, Payload& payload) const {
    payload.clear();
    if (!db_) return false;
    Statement row(db_, "SELECT payload FROM clips WHERE id=?");
    if (!row || !row.bind(1, static_cast<int64_t>(id)) || row.step() != SQLITE_ROW) return false;
    const auto* bytes = row.blob(0);
    return decodePayload(bytes, row.bytes(0), &payload);
}

bool Store::exportLibrary(const std::filesystem::path& file) const {
    if (!db_ || file.empty()) return false;
    std::error_code error;
    if (std::filesystem::equivalent(file, folder_ / L"clipnest.sqlite3", error)) return false;

    auto temporary = file;
    temporary += L".tmp-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    const auto count = static_cast<uint32_t>(std::count_if(items_.begin(), items_.end(), [](const Clip& clip) {
        return clip.pinned || !clip.group.empty() || !clip.keyword.empty();
    }));

    const auto query = std::string("SELECT ") + Columns + ",payload FROM clips WHERE " + Library + " ORDER BY id";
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
    return in.peek() == std::char_traits<char>::eof() && in.eof() && !in.bad() && prune(db_, 0) && edit.commit() &&
           refresh();
}

bool Store::saveShortcut(unsigned slot, uint64_t id) {
    if (!db_ || slot < 1 || slot > SlotCount) return false;
    if (id == 0) {
        Statement row(db_, "DELETE FROM shortcuts WHERE slot=?");
        return row && row.bind(1, slot) && row.step() == SQLITE_DONE;
    }
    Statement row(db_, "INSERT OR REPLACE INTO shortcuts(slot,clip_id) VALUES(?,?)");
    return row && row.bind(1, slot) && row.bind(2, static_cast<int64_t>(id)) && row.step() == SQLITE_DONE;
}

uint64_t Store::shortcut(unsigned slot) const {
    if (!db_ || slot < 1 || slot > SlotCount) return 0;
    Statement row(db_, "SELECT clip_id FROM shortcuts WHERE slot=?");
    if (!row || !row.bind(1, slot) || row.step() != SQLITE_ROW) return 0;
    return static_cast<uint64_t>(row.number(0));
}

} // namespace clipnest

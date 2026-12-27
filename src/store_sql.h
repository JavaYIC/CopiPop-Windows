#pragma once

#include "model.h"
#include <winsqlite/winsqlite3.h>

namespace clipnest::storage {

constexpr const char* Columns = "id,copied,kind,pinned,title,preview,source,group_name,tags,keyword";

inline bool execute(sqlite3* db, const char* sql) {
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

inline Clip readClip(const Statement& row) {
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

} // namespace clipnest::storage

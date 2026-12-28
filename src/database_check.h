#pragma once

#include "store_sql.h"
#include <filesystem>
#include <memory>
#include <windows.h>

namespace clipnest {

inline std::filesystem::path portableData(const std::filesystem::path& folder) {
    const auto current = folder / L"CopiPopData";
    const auto legacy = folder / L"ClipNestData";
    std::error_code error;
    if (std::filesystem::exists(current,error) || error) return current;
    return std::filesystem::is_directory(legacy,error) ? legacy : current;
}

inline bool supportedDatabase(sqlite3* db) {
    // Versions through 1.0.3 use schema generation 0. Do not open a future
    // generation for writing until its migration and downgrade path exist.
    storage::Statement version(db, "PRAGMA user_version");
    return version && version.step()==SQLITE_ROW && version.number(0)==0;
}

// Run inside the candidate before replacing the old executable. No Store::open,
// pruning, filesystem reconciliation or clipboard listener is allowed here.
inline bool checkUpgradeDatabase(const std::filesystem::path& root) {
    using namespace storage;
    const auto data = portableData(root);
    const auto file = data/L"clipnest.sqlite3";
    const DWORD attributes = GetFileAttributesW(file.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES) {
        const auto error = GetLastError();
        if (error != ERROR_PATH_NOT_FOUND && error != ERROR_FILE_NOT_FOUND) return false;
        std::error_code ec;
        return !std::filesystem::exists(data,ec) && !ec;
    }
    if (attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT) ||
        (GetFileAttributesW(data.c_str()) & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    sqlite3* raw = nullptr;
    const int status = sqlite3_open_v2(file.u8string().c_str(),&raw,SQLITE_OPEN_READONLY,nullptr);
    std::unique_ptr<sqlite3,decltype(&sqlite3_close)> db(raw,sqlite3_close);
    if (status!=SQLITE_OK || !execute(raw,"PRAGMA trusted_schema=OFF;PRAGMA temp_store=MEMORY;BEGIN;") ||
        !supportedDatabase(raw)) return false;
    Statement integrity(raw,"PRAGMA quick_check(1)");
    if (!integrity || integrity.step()!=SQLITE_ROW || integrity.text(0)!=L"ok" ||
        integrity.step()!=SQLITE_DONE) return false;
    Statement references(raw,"PRAGMA foreign_key_check");
    if (!references || references.step()!=SQLITE_DONE) return false;
    Statement clips(raw,"SELECT id,copied,kind,pinned,title,preview,source,group_name,tags,keyword,payload FROM clips LIMIT 0");
    if (!clips || clips.step()!=SQLITE_DONE) return false;
    // Older releases may lack optional tables. Existing tables must already
    // match the columns used by the candidate; CREATE IF NOT EXISTS won't fix them.
    struct Table { const wchar_t* name; const char* query; };
    const Table tables[] = {
        {L"favorite_names","SELECT clip_id,filename FROM favorite_names"},
        {L"favorite_notes","SELECT clip_id FROM favorite_notes"},
        {L"favorite_pins","SELECT clip_id FROM favorite_pins"},
        {L"favorite_file_ids","SELECT clip_id,identity FROM favorite_file_ids"},
        {L"favorite_config","SELECT id,folder FROM favorite_config"},
        {L"favorite_view","SELECT id,group_name,root_only,selected_id,top_id,row_offset,preview_offset FROM favorite_view"},
        {L"favorite_fs_commit","SELECT id,token FROM favorite_fs_commit"},
        {L"favorite_missing","SELECT clip_id,since FROM favorite_missing"},
        {L"favorite_versions","SELECT version,clip_id,saved,kind,preview,payload FROM favorite_versions"},
        {L"favorite_trash","SELECT clip_id,removed,filename,identity,featured,slots,hidden FROM favorite_trash"},
        {L"recovered_history","SELECT clip_id,restored FROM recovered_history"},
        {L"shortcuts","SELECT slot,clip_id FROM shortcuts"},
        {L"open_hotkeys","SELECT id,history,favorites FROM open_hotkeys"},
        {L"privacy_settings","SELECT id,recording,detect,hide,minutes,days,paused_until,excluded FROM privacy_settings"},
        {L"history_expiry","SELECT clip_id,expires FROM history_expiry"}
    };
    for (const auto& table : tables) {
        Statement exists(raw,"SELECT type FROM sqlite_master WHERE name=? COLLATE NOCASE");
        if (!exists || !exists.bind(1,table.name)) return false;
        const auto result = exists.step();
        if (result==SQLITE_DONE) continue;
        if (result!=SQLITE_ROW || exists.text(0)!=L"table" || !Statement(raw,table.query)) return false;
    }
    return true;
}

} // namespace clipnest

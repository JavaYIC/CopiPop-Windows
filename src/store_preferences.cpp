#include "store.h"
#include "favorites.h"
#include "store_sql.h"
#include <climits>
#include <ctime>
#include <utility>

namespace clipnest {
using namespace storage;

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

} // namespace clipnest

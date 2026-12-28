#pragma once

#include "model.h"
#include "open_hotkeys.h"
#include "privacy.h"

#include <filesystem>
#include <map>
#include <set>
#include <unordered_map>

struct sqlite3;

namespace clipnest {

class NoteChanges;
struct NoteSnapshot;
enum class PayloadRead { Loaded, Unavailable, Busy, Changed };

struct FavoriteView {
    std::wstring group;
    bool rootOnly = false;
    uint64_t selected = 0, top = 0;
    int offset = 0;  // Logical pixels into the top row at 96 DPI.
    int preview = 0; // First visible line of the text or Markdown preview.
};

enum class RecoveryKind { Missing, Removed, Version };

struct RecoveryItem {
    RecoveryKind kind;
    uint64_t clip;
    int64_t version, when;
    std::wstring label;
    bool hidden = false;
    std::wstring excerpt;
};

struct ChangeSet {
    std::set<uint64_t> ids;
    bool full = false;
};

class Store {
public:
    explicit Store(std::filesystem::path folder);
    ~Store();

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    bool open();
    bool openReadOnly();
    bool openHistoryWriter();
    ChangeSet takeChanges();
    const std::filesystem::path& folder() const noexcept { return folder_; }
    bool readPreview(uint64_t id, Clip& clip, bool* possibleTail = nullptr) const;
    FavoriteView favoriteView() const;
    bool saveFavoriteView(const FavoriteView& view);
    // Ordering within Favorites is independent of Clip::pinned (membership).
    std::set<uint64_t> favoritePins() const;
    bool setFavoritePin(uint64_t id, bool enabled);
    bool toggleFavorite(uint64_t id);
    PrivacyPolicy privacy() const;
    bool savePrivacy(const PrivacyPolicy& policy);
    bool expireHistory(int64_t now, int& removed);
    OpenHotkeys openHotkeys() const;
    bool saveOpenHotkeys(const OpenHotkeys& keys);
    const std::filesystem::path& favoritesFolder() const noexcept { return favorites_; }
    std::filesystem::path favoriteFile(uint64_t id) const;
    bool changeFavoritesFolder(const std::filesystem::path& path);
    bool syncFavorites(bool& changed, bool forceRead = false, NoteSnapshot* observed = nullptr);
    bool recoveryPending() const noexcept { return recoveryPending_; }
    bool recoveryConflict() const noexcept { return recoveryConflict_; }
    std::vector<RecoveryItem> recoveryItems() const;
    bool recoverFavorites(const std::vector<RecoveryItem>& items, bool confirmMissing = false);
    size_t heldCount() const;
    const std::wstring& syncProblem() const noexcept { return syncProblem_; }
    bool pendingRemovals() const noexcept { return !missingSince_.empty(); }
    const std::vector<std::wstring>& groups() const noexcept { return groups_; }
    bool createGroup(const std::wstring& group);
    bool renameGroup(const std::wstring& group, const std::wstring& next);
    bool moveGroup(const std::wstring& group, const std::wstring& parent);
    bool moveFavorites(const std::vector<uint64_t>& ids, const std::wstring& target);
    const std::vector<Clip>& items() const noexcept { return items_; }
    const Clip* find(uint64_t id) const;
    bool applyChanges(const ChangeSet& delta);
    size_t lastRowsRead() const noexcept { return lastRowsRead_; }
    uint64_t revision() const noexcept { return revision_; }
    bool capture(Clip clip, Payload payload, uint64_t* savedId = nullptr);
    bool add(Clip clip, Payload payload, uint64_t* savedId = nullptr);
    bool update(Clip clip);
    bool replace(Clip clip, Payload payload, bool preserveRich = false);
    bool erase(uint64_t id) { return eraseMany({id}); }
    bool eraseMany(const std::vector<uint64_t>& ids);
    bool load(uint64_t id, Payload& payload) const;
    // Never substitute unseen Markdown edits for the snapshot shown to the user.
    PayloadRead outputSnapshot(uint64_t id, Payload& payload) const;
    PayloadRead readPayload(uint64_t id, Payload& payload) const;
    bool exportLibrary(const std::filesystem::path& file) const;
    bool importLibrary(const std::filesystem::path& file);
    bool saveShortcut(unsigned slot, uint64_t id);
    uint64_t shortcut(unsigned slot) const;

private:
    std::wstring syncProblem_;
    bool setupRecovery();
    bool expireRecovery();
    bool archiveFavorite(uint64_t id, bool erase);
    bool detachFavorite(uint64_t id, bool erase);
    bool restoreFavorite(NoteChanges& files, uint64_t id, const std::filesystem::path& existing = {});
    bool reconnectFavorite(NoteChanges& files, const std::filesystem::path& path,
                           const std::wstring& key, bool& found);
    bool readRestoredText(uint64_t id, const std::filesystem::path& path);
    bool saveVersion(uint64_t id);
    bool restoreVersion(NoteChanges& files, uint64_t id, int64_t version);
    bool recoveryPending_ = false, recoveryConflict_ = false;
    bool checkFileRecovery();
    void watchChanges();
    bool refresh();
    std::set<uint64_t> dirty_;
    bool fullRefresh_ = true, historyWriter_ = false;
    size_t lastRowsRead_ = 0;
    bool materializeNotes(NoteChanges& files, bool all);
    using NoteStamps = std::map<int64_t, std::wstring>;
    bool reconcileNotes(NoteChanges& files, std::vector<std::wstring>& groups, bool& changed, bool& complete,
                        NoteStamps& nextRead, NoteSnapshot& snapshot);
    bool replaceRow(const Clip& clip, const std::vector<uint8_t>& encoded, bool preserveRich, bool trimHistory);
    bool adoptNote(const std::filesystem::path& path, const std::wstring& body,
                   const std::vector<uint8_t>& encoded);
    bool ensureFavoritesFolder();
    bool recordIdentity(uint64_t id, const std::filesystem::path& path);
    bool updateNote(NoteChanges& files, const Clip& clip, const Payload* replacement);
    std::filesystem::path assignNoteName(const NoteChanges& files, const Clip& clip,
                                         const std::filesystem::path& previous = {});
    bool save(Clip clip, const Payload& payload, bool deduplicate, uint64_t* savedId);

    std::filesystem::path folder_;
    std::filesystem::path favorites_;
    std::vector<std::wstring> groups_;
    std::map<int64_t, uint64_t> missingSince_;
    NoteStamps lastRead_;
    sqlite3* db_ = nullptr;
    std::vector<Clip> items_;
    std::unordered_map<uint64_t, size_t> positions_;
    uint64_t revision_ = 0;
};

} // namespace clipnest

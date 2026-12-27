#pragma once

#include "model.h"
#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

struct sqlite3;

namespace clipnest {

enum class FileRecovery { Ready, PreservedConflict, Unavailable };

std::wstring noteFileName(std::wstring_view title, size_t directoryLength, unsigned occurrence);
// Optional stamp is empty when the volume cannot provide reliable change metadata.
std::wstring noteIdentity(const std::filesystem::path& path, std::wstring* stamp = nullptr);
bool plainDirectory(const std::filesystem::path& path);
std::wstring noteBody(const Clip& clip, const Payload& payload);
bool readNote(const std::filesystem::path& file, std::wstring& body);
bool isTextNote(const Clip& clip);
bool validGroup(const std::wstring& group);
// Reject unsafe components and junctions even for paths read from the database.
std::filesystem::path groupPath(const std::filesystem::path& root, const std::wstring& group, bool create = false);

// Keep undo files until the matching SQLite transaction succeeds.
class NoteChanges {
public:
    explicit NoteChanges(std::filesystem::path directory, sqlite3* database = nullptr);
    static FileRecovery recover(sqlite3* database, const std::filesystem::path& directory);
    NoteChanges(const NoteChanges&) = delete;
    NoteChanges& operator=(const NoteChanges&) = delete;
    ~NoteChanges();
    const std::filesystem::path& directory() const noexcept { return directory_; }
    bool rename(const std::filesystem::path& from, const std::filesystem::path& to);
    bool create(const std::filesystem::path& path, const Clip& clip, const Payload& payload);
    bool matches(const std::filesystem::path& path, const Clip& clip, const Payload& payload) const;
    bool update(const std::filesystem::path& path, std::wstring_view previous, std::wstring_view body);
    bool remove(const std::filesystem::path& path, const Clip& clip, const Payload& payload);
    void commit();

private:
    enum class Action { Created, Replaced, Removed, Renamed };
    using Revision = std::array<uint32_t, 7>;
    static std::optional<Revision> revision(const std::filesystem::path& path) noexcept;
    struct Change {
        std::filesystem::path path, backup;
        Action action;
        std::optional<Revision> written;
    };
    bool write(const std::filesystem::path& path, std::string_view bytes, bool replace);
    bool retire(const std::filesystem::path& path);
    std::filesystem::path directory_;
    std::vector<Change> changes_;
    sqlite3* database_ = nullptr;
    sqlite3* journal_ = nullptr;
    bool prepare(Action action, const std::filesystem::path& path, const std::filesystem::path& backup,
                 const std::filesystem::path& staged = {});
    void finishJournal(bool resolved) noexcept;
};

} // namespace clipnest

#include "note_snapshot.h"
#include "favorites.h"

#include <windows.h>
#include <algorithm>

namespace clipnest {
namespace fs = std::filesystem;

bool NoteSnapshot::read(const fs::path& relative, std::wstring& body) const {
    if (!index) return false;
    const auto entry = index->files.find(relative);
    if (entry == index->files.end() || groupPath(index->root, relative.parent_path().native()).empty()) return false;
    const auto path = index->root / relative;
    const auto cached = bodies.find(relative);
    if (cached == bodies.end() && !readNote(path, body)) return false;
    // Never commit text from a file replaced between observation and use.
    std::wstring stamp;
    const auto key = noteIdentity(path, &stamp);
    if (key != entry->second.identity || stamp != entry->second.stamp) return false;
    if (cached != bodies.end()) body = cached->second;
    return true;
}

NoteSnapshot scanNotes(const fs::path& root, const std::shared_ptr<const NoteIndex>& previous,
                       const std::set<fs::path>& modified, const std::function<bool()>& cancelled) {
    if (!plainDirectory(root)) return {};
    const bool known = previous && previous->root == root;
    auto index = std::make_shared<NoteIndex>();
    index->root = root;
    NoteSnapshot scan;
    size_t budget = 4 * 1024 * 1024;
    const auto inspect = [&](const fs::path& relative) {
        ++scan.inspected;
        auto& file = index->files[relative];
        const auto path = root / relative;
        file.identity = noteIdentity(path, &file.stamp);
        if (!cancelled || file.stamp.empty() || !budget) return;
        if (known) {
            const auto prior = previous->files.find(relative);
            if (prior != previous->files.end() && prior->second.stamp == file.stamp) return;
        }
        // Limit speculative reads. The synchronous path reads only bodies
        // actually needed by the reconciler.
        std::error_code ec;
        const auto bytes = fs::file_size(path, ec);
        if (ec || bytes > budget / sizeof(wchar_t)) return;
        std::wstring text;
        if (readNote(path, text) && text.size() <= budget / sizeof(wchar_t)) {
            budget -= text.size() * sizeof(wchar_t);
            scan.bodies.emplace(relative, std::move(text));
        }
    };

    if (known && !modified.empty() && modified.size() <= 64) {
        // A notice is a hint. Never use its path until it is matched to a
        // previously enumerated file inside the trusted, non-junction root.
        bool safe = true;
        for (const auto& relative : modified) {
            if (!previous->files.count(relative) || groupPath(root, relative.parent_path().native()).empty()) {
                safe = false;
                break;
            }
            const auto attr = GetFileAttributesW((root / relative).c_str());
            if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) {
                safe = false;
                break;
            }
        }
        if (safe) {
            *index = *previous;
            for (const auto& relative : modified) {
                if (cancelled && cancelled()) return {};
                inspect(relative);
                const auto& file = index->files.at(relative);
                if (file.identity.empty() || file.identity != previous->files.at(relative).identity)
                    return scanNotes(root, previous, {}, cancelled);
            }
            scan.incremental = true;
            scan.index = std::move(index);
            return scan;
        }
    }

    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        if (cancelled && cancelled()) return {};
        const auto& path = it->path();
        const auto attrs = GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES) return {};
        if (attrs & FILE_ATTRIBUTE_REPARSE_POINT) { it.disable_recursion_pending(); continue; }
        const auto relative = path.lexically_relative(root);
        if (attrs & FILE_ATTRIBUTE_DIRECTORY) {
            if (!validGroup(relative.native())) it.disable_recursion_pending();
            else index->groups.push_back(relative.native());
        } else if (!_wcsicmp(path.extension().c_str(), L".md")) inspect(relative);
    }
    if (error || !plainDirectory(root)) return {};
    std::sort(index->groups.begin(), index->groups.end());
    scan.index = std::move(index);
    return scan;
}

} // namespace clipnest

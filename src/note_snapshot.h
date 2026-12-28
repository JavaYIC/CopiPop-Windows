#pragma once

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace clipnest {

struct NoteIndex {
    struct Entry { std::wstring identity, stamp; };
    std::filesystem::path root;
    std::map<std::filesystem::path, Entry> files;
    std::vector<std::wstring> groups;
};

// Only metadata is retained between scans. Bodies belong to a single
// reconciliation and are never cached beyond it.
struct NoteSnapshot {
    std::shared_ptr<const NoteIndex> index;
    std::map<std::filesystem::path, std::wstring> bodies;
    size_t inspected = 0;
    bool incremental = false;

    bool read(const std::filesystem::path& relative, std::wstring& body) const;
};

NoteSnapshot scanNotes(const std::filesystem::path& root,
                       const std::shared_ptr<const NoteIndex>& previous = {},
                       const std::set<std::filesystem::path>& modified = {},
                       const std::function<bool()>& cancelled = {});

} // namespace clipnest

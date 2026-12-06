#pragma once

#include "model.h"

#include <filesystem>

struct sqlite3;

namespace clipnest {

class Store {
public:
    explicit Store(std::filesystem::path folder);
    ~Store();

    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    bool open();
    const std::vector<Clip>& items() const noexcept { return items_; }
    bool capture(Clip clip, Payload payload);
    bool add(Clip clip, Payload payload);
    bool update(Clip clip);
    bool replace(Clip clip, Payload payload);
    bool erase(uint64_t id);
    bool load(uint64_t id, Payload& payload) const;
    bool exportLibrary(const std::filesystem::path& file) const;
    bool importLibrary(const std::filesystem::path& file);
    bool saveShortcut(unsigned slot, uint64_t id);
    uint64_t shortcut(unsigned slot) const;

private:
    bool refresh();
    bool save(Clip clip, const Payload& payload, bool deduplicate);

    std::filesystem::path folder_;
    sqlite3* db_ = nullptr;
    std::vector<Clip> items_;
};

} // namespace clipnest

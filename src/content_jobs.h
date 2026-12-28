#pragma once

#include "clipboard.h"
#include "latest_job.h"
#include "search.h"
#include "store.h"
#include <objbase.h>
#include <memory>
#include <type_traits>
#include <unordered_set>

namespace clipnest {

struct PreviewBitmap {
    struct Destroy {
        void operator()(HBITMAP value) const { DeleteObject(value); }
    };
    std::unique_ptr<std::remove_pointer_t<HBITMAP>, Destroy> bitmap;
    ImageInfo info;
};

inline PreviewBitmap decodeSelection(const std::filesystem::path& folder, uint64_t id,
                                     const LatestJob<PreviewBitmap>::Ticket& ticket) {
    struct Apartment {
        HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        ~Apartment() { if (SUCCEEDED(result)) CoUninitialize(); }
    } apartment;
    Store reader(folder);
    PreviewBitmap result;
    Payload payload;
    if (!reader.openReadOnly()) return result;
    for (int attempt = 0; attempt != 3 && !ticket.cancelled(); ++attempt) {
        const auto read = reader.readPayload(id, payload);
        if (read == PayloadRead::Busy) continue;
        if (read == PayloadRead::Loaded && !ticket.cancelled())
            result.bitmap.reset(makeImagePreview(payload, 2048, 2048, &result.info));
        break;
    }
    return result;
}

// Search the full preview (and exceptionally long original text) off the UI
// thread. Read one row at a time so a writer can commit between candidates.
class LongTextSearch {
    struct Matches {
        std::unordered_set<uint64_t> ids;
        bool complete = false;
    };
    LatestJob<Matches> job_;
    std::wstring query_;
    uint64_t revision_ = 0;
    Matches matches_;
    bool pending_ = false;

public:
    void begin(HWND window, UINT message, const Store& store, const std::wstring& query) {
        if (revision_ == store.revision() && query == query_) return;
        job_.cancel();
        revision_ = store.revision();
        query_ = query;
        matches_ = {};
        pending_ = false;
        if (query.empty()) return;
        std::vector<uint64_t> ids;
        for (const auto& item : store.items()) if (item.abbreviated) ids.push_back(item.id);
        if (ids.empty()) return;
        pending_ = job_.start(window, message, [folder = store.folder(), query, ids = std::move(ids)]
                              (const LatestJob<Matches>::Ticket& ticket) {
            Store reader(folder);
            Matches found;
            if (!reader.openReadOnly()) return found;
            ClipSearch search(false);
            search.begin(query, 1);
            bool ok = true;
            for (auto id : ids) {
                if (ticket.cancelled()) return Matches{};
                Clip item;
                if (!reader.readPreview(id, item)) { ok = false; continue; }
                if (search.matches(item)) {
                    found.ids.insert(id);
                    continue;
                }
                // Preview ends at 16K UTF-16 units, or one earlier at a surrogate.
                if (item.text.size() < 16383 || item.kind == Kind::Image) continue;
                Payload payload;
                if (reader.readPayload(id, payload) != PayloadRead::Loaded) { ok = false; continue; }
                auto text = plainText(payload);
                if (text.size() <= item.text.size()) continue;
                item.text = std::move(text);
                if (search.matches(item)) found.ids.insert(id);
            }
            found.complete = ok;
            return found;
        });
    }

    bool collect() {
        auto result = job_.take();
        if (!result) return false;
        matches_ = std::move(*result);
        pending_ = false;
        return true;
    }

    bool pending() const { return pending_; }
    bool complete() const { return matches_.complete; }
    bool matches(uint64_t id) const { return matches_.ids.count(id) != 0; }
    void stop() { job_.stop(); }
};

} // namespace clipnest

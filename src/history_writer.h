#pragma once

#include "store.h"
#include <windows.h>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <utility>

namespace clipnest {

// Unlike preview requests, captures must never supersede one another.
// Only the writer thread touches its SQLite connection. The UI receives
// committed IDs, not copies of potentially large clipboard payloads.
class HistoryWriter {
public:
    struct Batch {
        ChangeSet changes;
        size_t saved = 0, failed = 0;
    };

    ~HistoryWriter() { stop(); }

    bool submit(HWND window, UINT message, const std::filesystem::path& folder, Clip& clip, Payload& payload,
                bool waitForSpace = false) {
        size_t bytes = 0;
        for (const auto& part : payload) bytes += part.bytes.size();
        constexpr size_t budget = 64 * 1024 * 1024;
        if (clip.pinned || bytes > budget) return false;
        std::unique_lock<std::mutex> lock(mutex_);
        const auto space = [&] { return pending_.size() < 32 && bytes_ <= budget - bytes; };
        // The monitor may wait for the preceding write after releasing the
        // clipboard lock. The fallback on the window thread never waits here.
        if (waitForSpace) space_.wait(lock, [&] { return stopping_ || space(); });
        if (stopping_ || !space()) return false;
        if (!worker_.joinable()) {
            try { worker_ = std::thread(&HistoryWriter::run, this, window, message, folder); }
            catch (...) { return false; }
        }
        // Allocate first so a full queue or allocation failure leaves the
        // caller's data intact for the ordered synchronous fallback.
        try { pending_.emplace_back(); } catch (...) { return false; }
        pending_.back() = {std::move(clip), std::move(payload), bytes};
        bytes_ += bytes;
        wake_.notify_one();
        return true;
    }

    bool pending() {
        std::lock_guard<std::mutex> lock(mutex_);
        return active_ || !pending_.empty() || ready_.saved || ready_.failed;
    }

    Batch collect(bool drain = false) {
        std::unique_lock<std::mutex> lock(mutex_);
        if (drain) idle_.wait(lock, [this] { return !active_ && pending_.empty(); });
        return std::exchange(ready_, Batch{});
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        space_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

private:
    struct Item {
        Clip clip;
        Payload payload;
        size_t bytes = 0;
    };
    void run(HWND window, UINT message, std::filesystem::path folder) {
        Store db(std::move(folder));
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (pending_.empty()) return;
            active_ = true;
            auto item = std::move(pending_.front());
            pending_.pop_front();
            lock.unlock();

            bool ok = false;
            ChangeSet delta;
            try {
                ok = db.openHistoryWriter() && db.capture(std::move(item.clip), std::move(item.payload));
                delta = db.takeChanges();
            } catch (...) { delta.full = true; }

            lock.lock();
            const bool notify = !ready_.saved && !ready_.failed;
            if (ok) ++ready_.saved;
            else ++ready_.failed;
            ready_.changes.full |= delta.full;
            if (!ready_.changes.full) ready_.changes.ids.merge(delta.ids);
            if (ready_.changes.ids.size() > 256) {
                ready_.changes.full = true;
                ready_.changes.ids.clear();
            }
            bytes_ -= item.bytes;
            space_.notify_one();
            active_ = false;
            if (pending_.empty()) idle_.notify_all();
            if (notify && !stopping_) PostMessageW(window, message, 0, 0);
        }
    }

    std::mutex mutex_;
    std::condition_variable wake_, idle_, space_;
    std::deque<Item> pending_;
    bool active_ = false, stopping_ = false;
    size_t bytes_ = 0;
    Batch ready_;
    std::thread worker_;
};

} // namespace clipnest

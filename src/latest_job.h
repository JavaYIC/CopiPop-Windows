#pragma once

#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace clipnest {

// For replaceable reads only. A slow request cannot publish after a new
// selection, and window messages never own heap objects or native handles.
template<class Result>
class LatestJob {
public:
    struct Ticket {
        const std::atomic<uint64_t>& version;
        uint64_t requested;
        bool cancelled() const noexcept { return version.load() != requested; }
    };
    using Read = std::function<Result(const Ticket&)>;

    ~LatestJob() { stop(); }

    bool start(HWND window, UINT message, Read read) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) return false;
        ++version_;
        ready_.reset();
        if (!worker_.joinable()) {
            try { worker_ = std::thread(&LatestJob::run, this, window, message); }
            catch (...) { return false; }
        }
        pending_ = std::move(read);
        wake_.notify_one();
        return true;
    }

    std::optional<Result> take() {
        std::lock_guard<std::mutex> lock(mutex_);
        return std::exchange(ready_, std::nullopt);
    }

    void cancel() {
        std::lock_guard<std::mutex> lock(mutex_);
        ++version_;
        ready_.reset();
        pending_ = {};
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            ++version_;
            pending_ = {};
            ready_.reset();
        }
        wake_.notify_one();
        if (worker_.joinable()) worker_.join();
    }

private:
    void run(HWND window, UINT message) {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        for (;;) {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || pending_; });
            if (stopping_) return;
            const Ticket ticket{version_, version_.load()};
            auto read = std::exchange(pending_, Read{});
            lock.unlock();
            Result result{};
            try { result = read(ticket); }
            catch (...) { /* The default result signals a failed read. */ }
            lock.lock();
            if (ticket.cancelled()) continue;
            ready_.emplace(std::move(result));
            PostMessageW(window, message, 0, 0);
        }
    }

    std::atomic<uint64_t> version_{0};
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Result> ready_;
    Read pending_;
    bool stopping_ = false;
    std::thread worker_;
};

} // namespace clipnest

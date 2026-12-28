#pragma once

#include "update_network.h"
#include <windows.h>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

namespace clipnest {

// Workers own their results independently of the window lifetime. An unclaimed
// download is removed even if the user exits while the network call is pending.
struct UpdateWork {
    std::mutex mutex;
    std::optional<UpdateRelease> release;
    std::filesystem::path file;

    template<class Job>
    static bool start(HWND window, UINT ready, std::shared_ptr<UpdateWork> work, Job job) {
        try {
            std::thread([window, ready, work = std::move(work), job = std::move(job)] {
                try {
                    job(*work);
                } catch (...) {
                    // The UI treats an empty result as unavailable or failed.
                }
                PostMessageW(window, ready, 0, 0);
            }).detach();
            return true;
        } catch (const std::system_error&) {
            return false;
        }
    }

    void check(const wchar_t* version) {
        auto result = checkForUpdate(version);
        const std::lock_guard<std::mutex> lock(mutex);
        release = std::move(result);
    }

    void download(const UpdateRelease& update) {
        auto result = downloadUpdate(update);
        const std::lock_guard<std::mutex> lock(mutex);
        file = std::move(result);
    }

    auto takeRelease() {
        const std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(release,{});
    }

    auto takeFile() {
        const std::lock_guard<std::mutex> lock(mutex);
        return std::exchange(file,{});
    }

    ~UpdateWork() {
        if (!file.empty()) {
            std::error_code ignored;
            std::filesystem::remove(file, ignored);
        }
    }
};

enum class UpdateTask { Idle, Check, Download };

} // namespace clipnest

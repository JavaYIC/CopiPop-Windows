#include "thumbnails.h"

#include "clipboard.h"
#include "store.h"

#include <objbase.h>

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

namespace clipnest {

ImageThumbnails::ImageThumbnails(std::filesystem::path folder) : folder_(std::move(folder)) {}

ImageThumbnails::~ImageThumbnails() { stop(); }

void ImageThumbnails::request(HWND window, UINT message, int size, const std::vector<uint64_t>& visible) {
    if (size <= 0) return;
    if (size != size_) {
        cache_.clear();
        insertionOrder_.clear();
        size_ = size;
    }
    constexpr size_t cacheBytes = 2 * 1024 * 1024;
    const size_t pixels = static_cast<size_t>(size) * size;
    capacity_ = (std::max)(visible.size(), (std::min)(size_t{160}, cacheBytes / (4 * pixels)));

    std::lock_guard<std::mutex> lock(mutex_);
    if (stopping_ || unavailable_) return;
    // Replace off-screen work so fast scrolling never queues a long list of old images.
    pending_.clear();
    for (const auto id : visible) {
        if (cache_.find(id) != cache_.end() || (active_ && active_->id == id && active_->size == size)) continue;
        const auto ready = std::find_if(results_.begin(), results_.end(), [=](const Result& result) {
            return result.job.id == id && result.job.size == size;
        });
        if (ready == results_.end()) pending_.push_back({id, size});
    }
    if (pending_.empty()) return;
    if (!worker_.joinable()) {
        try {
            worker_ = std::thread(&ImageThumbnails::run, this, window, message);
        } catch (const std::system_error&) {
            unavailable_ = true;
            pending_.clear();
            return;
        }
    }
    wake_.notify_one();
}

bool ImageThumbnails::collect() {
    std::vector<Result> ready;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ready.swap(results_);
    }
    bool repaint = false;
    for (auto& result : ready) {
        if (result.job.size != size_) continue;
        repaint = true;
        if (!result.retry && cache_.try_emplace(result.job.id, std::move(result.bitmap)).second)
            insertionOrder_.push_back(result.job.id);
    }
    while (cache_.size() > capacity_) {
        cache_.erase(insertionOrder_.front());
        insertionOrder_.pop_front();
    }
    return repaint;
}

bool ImageThumbnails::draw(HDC target, const RECT& tile, uint64_t id) {
    if (tile.right - tile.left != size_) return false;
    const auto found = cache_.find(id);
    if (found == cache_.end() || !found->second) return false;
    const auto bitmap = found->second.get();
    BITMAP info{};
    if (GetObjectW(bitmap, sizeof(info), &info) != sizeof(info)) return false;
    if (!source_) source_ = CreateCompatibleDC(nullptr);
    if (!source_) return false;
    const HGDIOBJ old = SelectObject(source_, bitmap);
    if (!old) return false;
    // Only the sidebar uses a centered square crop. The full preview always fits the image.
    const int side = (std::min)(info.bmWidth, info.bmHeight);
    const int x = (info.bmWidth - side) / 2, y = (info.bmHeight - side) / 2;
    const bool drawn = GdiAlphaBlend(target, tile.left, tile.top, size_, size_,
        source_, x, y, side, side, BLENDFUNCTION{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA}) != FALSE;
    SelectObject(source_, old);
    return drawn;
}

void ImageThumbnails::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
        pending_.clear();
    }
    wake_.notify_one();
    if (worker_.joinable()) worker_.join();
    if (source_) DeleteDC(std::exchange(source_, nullptr));
}

void ImageThumbnails::run(HWND window, UINT notification) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    Store reader(folder_);
    for (;;) {
        Job job{};
        {
            std::unique_lock<std::mutex> lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (stopping_) break;
            job = pending_.front();
            pending_.pop_front();
            active_ = job;
        }

        Result result{job, Bitmap{}};
        try {
            Payload payload;
            if (reader.openReadOnly()) {
                const auto read = reader.readPayload(job.id, payload);
                result.retry = read == PayloadRead::Busy;
                if (read == PayloadRead::Loaded) result.bitmap.reset(makeImagePreview(payload, job.size, job.size));
            } else {
                result.retry = true;
            }
        } catch (...) {
            // Leave the type badge visible if a thumbnail cannot be built.
        }

        bool notify = false;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (result.retry) wake_.wait_for(lock, std::chrono::milliseconds(60), [this] { return stopping_; });
            if (stopping_) break;
            active_.reset();
            notify = results_.empty();
            results_.push_back(std::move(result));
        }
        if (notify) PostMessageW(window, notification, 0, 0);
    }
    if (SUCCEEDED(com)) CoUninitialize();
}

} // namespace clipnest

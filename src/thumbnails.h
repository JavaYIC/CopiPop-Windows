#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <vector>

namespace clipnest {

class ImageThumbnails {
public:
    explicit ImageThumbnails(std::filesystem::path folder);
    ~ImageThumbnails();

    void request(HWND window, UINT message, int size, const std::vector<uint64_t>& visible);
    bool collect();
    bool draw(HDC target, const RECT& tile, uint64_t id);
    void stop();

private:
    struct DeleteBitmap {
        void operator()(HBITMAP bitmap) const { DeleteObject(bitmap); }
    };
    using Bitmap = std::unique_ptr<std::remove_pointer_t<HBITMAP>, DeleteBitmap>;

    struct Job {
        uint64_t id;
        int size;
    };
    struct Result {
        Job job;
        Bitmap bitmap;
        bool retry = false;
    };

    void run(HWND window, UINT notification);

    std::filesystem::path folder_;
    std::unordered_map<uint64_t, Bitmap> cache_;
    std::deque<uint64_t> insertionOrder_;
    HDC source_ = nullptr;
    int size_ = 0;
    size_t capacity_ = 0;

    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Job> pending_;
    std::optional<Job> active_;
    std::vector<Result> results_;
    bool stopping_ = false, unavailable_ = false;
    std::thread worker_;
};

} // namespace clipnest

#pragma once

#include "clipboard.h"
#include "history_writer.h"
#include "privacy_session.h"
#include <atomic>
#include <future>
#include <thread>

namespace clipnest {

// Only the current system clipboard can be read. Never turn a delayed retry
// into another copy of an already captured sequence.
class CaptureStream {
public:
    enum class Result { Captured, Ignored, Waiting, TimedOut, Temporary };

    Result read(HWND owner, UINT_PTR timer, bool notification, Clip& clip, Payload& data, PrivacySession* privacy = nullptr) {
        if (!notification && !waiting_) return Result::Ignored;
        KillTimer(owner, timer);
        const auto sequence = GetClipboardSequenceNumber();
        if (!waiting_ || (notification && sequence && sequence != waitingFor_)) {
            attempts_ = 0;
            waitingFor_ = sequence;
        }
        waiting_ = false;
        if (sequence && sequence == received_) return Result::Ignored;

        DWORD observed = 0;
        const auto policy = privacy ? privacy->policy() : PrivacyPolicy{};
        if (!policy.active()) {
            received_ = sequence;
            return Result::Ignored;
        }
        const auto result = readClipboard(owner, clip, data, false, &observed, &policy);
        if (result == CaptureResult::Busy) {
            // Retry quickly during a short producer lock, then back off. Do
            // not let repeated notifications extend the same retry forever.
            const UINT delay = attempts_ < 3 ? 10 : attempts_ < 8 ? 25 : 75;
            if (++attempts_ < 22 && SetTimer(owner, timer, delay, nullptr)) {
                waiting_ = true;
                return Result::Waiting;
            }
            return Result::TimedOut;
        }
        if (observed && received_ == observed) return Result::Ignored;
        received_ = observed;
        if (result != CaptureResult::Captured) return Result::Ignored;
        if (privacy) {
            const auto choice = privacy->route(clip, data);
            if (choice == PrivacySession::Decision::Skip) return Result::Ignored;
            if (choice == PrivacySession::Decision::Temporary) return Result::Temporary;
        }
        return Result::Captured;
    }

private:
    DWORD received_ = 0, waitingFor_ = 0;
    unsigned attempts_ = 0;
    bool waiting_ = false;
};

// A message-only window is independent of preview rendering, menus and UI
// modal loops. It never handles keystrokes or puts data on the clipboard.
class ClipboardMonitor {
public:
    enum class Failure : WPARAM { Busy, Storage };
    ~ClipboardMonitor() { stop(); }

    bool start(HWND receiver, UINT saved, UINT error, HistoryWriter& writer, const std::filesystem::path& folder,
               PrivacySession* privacy = nullptr) {
        if (worker_.joinable()) return false;
        receiver_ = receiver;
        saved_ = saved;
        error_ = error;
        writer_ = &writer;
        privacy_ = privacy;
        folder_ = folder;
        std::promise<HWND> ready;
        auto started = ready.get_future();
        try {
            worker_ = std::thread(&ClipboardMonitor::run, this, std::move(ready));
        } catch (...) { return false; }
        host_ = started.get();
        if (!host_) worker_.join();
        return host_ != nullptr;
    }

    HWND window() const { return host_; }
    bool reading() const { return reading_.load(); }

    void stop() {
        if (!worker_.joinable()) return;
        if (!PostMessageW(host_, WM_CLOSE, 0, 0))
            PostThreadMessageW(GetThreadId(worker_.native_handle()), WM_QUIT, 0, 0);
        worker_.join();
        host_ = nullptr;
        reading_ = false;
    }

private:
    static constexpr UINT_PTR timer = 1;
    void capture(HWND window, bool notification) {
        reading_ = true;
        try {
            Clip clip;
            Payload data;
            const auto result = stream_.read(window, timer, notification, clip, data, privacy_);
            if (result == CaptureStream::Result::Temporary) PostMessageW(receiver_, saved_, 1, 0);
            if (result == CaptureStream::Result::Waiting) return;
            if (result == CaptureStream::Result::TimedOut)
                PostMessageW(receiver_, error_, static_cast<WPARAM>(Failure::Busy), 0);
            if (result == CaptureStream::Result::Captured &&
                !writer_->submit(receiver_, saved_, folder_, clip, data, true))
                PostMessageW(receiver_, error_, static_cast<WPARAM>(Failure::Storage), 0);
        } catch (...) {
            PostMessageW(receiver_, error_, static_cast<WPARAM>(Failure::Storage), 0);
        }
        reading_ = false;
    }

    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM wp, LPARAM lp) {
        if (message == WM_NCCREATE)
            SetWindowLongPtrW(window, GWLP_USERDATA,
                reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        auto* self = reinterpret_cast<ClipboardMonitor*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (self && (message == WM_CLIPBOARDUPDATE || (message == WM_TIMER && wp == timer))) {
            self->capture(window, message == WM_CLIPBOARDUPDATE);
            return 0;
        }
        if (message == WM_CLOSE) { PostQuitMessage(0); return 0; }
        return DefWindowProcW(window, message, wp, lp);
    }

    void run(std::promise<HWND> ready) {
        WNDCLASSW cls{};
        cls.lpfnWndProc = dispatch;
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpszClassName = L"CopiPop.Clipboard.Listener";
        if (!RegisterClassW(&cls)) { ready.set_value(nullptr); return; }
        const HWND window = CreateWindowExW(0, cls.lpszClassName, nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE,
                                             nullptr, cls.hInstance, this);
        const bool listening = window && AddClipboardFormatListener(window);
        ready.set_value(listening ? window : nullptr);
        if (listening) {
            MSG message{};
            while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
            KillTimer(window, timer);
            RemoveClipboardFormatListener(window);
        }
        if (window) DestroyWindow(window);
        UnregisterClassW(cls.lpszClassName, cls.hInstance);
    }

    HWND host_ = nullptr, receiver_ = nullptr;
    UINT saved_ = 0, error_ = 0;
    HistoryWriter* writer_ = nullptr;
    PrivacySession* privacy_ = nullptr;
    std::filesystem::path folder_;
    std::atomic<bool> reading_{false};
    CaptureStream stream_;
    std::thread worker_;
};

} // namespace clipnest

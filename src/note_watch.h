#pragma once

#include <windows.h>
#include <array>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <set>

namespace clipnest {

// An empty change set requests a full snapshot. Only in-place changes to
// known files may use the incremental path. An overflow, rename, or broken
// watch always invalidates that shortcut.
class NoteWatch {
public:
    using Paths = std::set<std::filesystem::path>;
    NoteWatch() = default;
    NoteWatch(const NoteWatch&) = delete;
    NoteWatch& operator=(const NoteWatch&) = delete;
    ~NoteWatch() { close(); }

    void close() {
        if (directory_ != INVALID_HANDLE_VALUE) {
            if (active_) {
                CancelIoEx(directory_, &read_);
                DWORD unused = 0;
                GetOverlappedResult(directory_, &read_, &unused, TRUE);
            }
            CloseHandle(directory_);
        }
        if (read_.hEvent) CloseHandle(read_.hEvent);
        read_ = {};
        directory_ = INVALID_HANDLE_VALUE;
        active_ = false;
    }

    void open(const std::filesystem::path& root) {
        close();
        directory_ = CreateFileW(root.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (directory_ == INVALID_HANDLE_VALUE) return;
        read_.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!read_.hEvent || !arm()) close();
    }

    bool active() const { return active_; }
    bool signalled() const { return active_ && WaitForSingleObject(read_.hEvent, 0) != WAIT_TIMEOUT; }

    std::optional<Paths> poll() {
        if (!signalled()) return {};
        DWORD bytes = 0;
        bool full = !GetOverlappedResult(directory_, &read_, &bytes, FALSE) || !bytes || bytes > buffer_.size();
        active_ = false;
        Paths changed;
        constexpr DWORD header = offsetof(FILE_NOTIFY_INFORMATION, FileName);
        for (DWORD offset = 0; !full; ) {
            if (bytes - offset < header) { full = true; break; }
            const auto* entry = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(buffer_.data() + offset);
            if (entry->Action != FILE_ACTION_MODIFIED || !entry->FileNameLength ||
                (entry->FileNameLength & 1) || entry->FileNameLength > bytes - offset - header) {
                full = true;
                break;
            }
            const std::filesystem::path name(std::wstring(entry->FileName, entry->FileNameLength / sizeof(wchar_t)));
            if (!_wcsicmp(name.extension().c_str(), L".md")) changed.insert(name);
            const auto next = entry->NextEntryOffset;
            if (!next) break;
            if (next < header + entry->FileNameLength || next >= bytes - offset || (next & 3)) { full = true; break; }
            offset += next;
        }
        if (!arm()) { close(); full = true; }
        if (full) return Paths{};
        if (changed.empty()) return {};
        return changed;
    }

private:
    bool arm() {
        const auto event = read_.hEvent;
        read_ = {};
        read_.hEvent = event;
        ResetEvent(event);
        const DWORD flags = FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_FILE_NAME |
                            FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
        active_ = ReadDirectoryChangesW(directory_, buffer_.data(), static_cast<DWORD>(buffer_.size()),
            TRUE, flags, nullptr, &read_, nullptr) != FALSE;
        return active_;
    }

    HANDLE directory_ = INVALID_HANDLE_VALUE;
    OVERLAPPED read_{};
    alignas(DWORD) std::array<unsigned char, 16384> buffer_{};
    bool active_ = false;
};

} // namespace clipnest

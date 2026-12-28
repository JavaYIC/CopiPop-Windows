#pragma once

#include <windows.h>
#include <filesystem>
#include <optional>

#pragma comment(lib, "advapi32.lib")

namespace clipnest {

// EFS works on the closed main database only. Never change the directory,
// exports or any other file beside it. Keep an opt-in request in memory.
struct DatabaseEncryption {
    DWORD volume, high, low;
    bool encrypted;

    static std::optional<DatabaseEncryption> inspect(const std::filesystem::path& path) {
        const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (file == INVALID_HANDLE_VALUE) return {};
        BY_HANDLE_FILE_INFORMATION info{};
        const bool regular = GetFileInformationByHandle(file,&info) && info.nNumberOfLinks == 1 &&
            !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
        CloseHandle(file);
        DWORD state = 0;
        if (!regular || !FileEncryptionStatusW(path.c_str(), &state) ||
            (state != FILE_ENCRYPTABLE && state != FILE_IS_ENCRYPTED)) return {};
        return DatabaseEncryption{info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                                  state == FILE_IS_ENCRYPTED};
    }

    bool matches(const DatabaseEncryption& other) const {
        return volume == other.volume && high == other.high && low == other.low;
    }

    bool apply(const std::filesystem::path& path) const {
        const auto before = inspect(path);
        if (!before || !matches(*before)) return false;
        if (before->encrypted == encrypted) return true;
        if (!(encrypted ? EncryptFileW(path.c_str()) : DecryptFileW(path.c_str(), 0))) return false;
        const auto after = inspect(path);
        return after && matches(*after) && after->encrypted == encrypted;
    }
};

} // namespace clipnest

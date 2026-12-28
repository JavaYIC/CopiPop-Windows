#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace clipnest {

struct UpdateRelease {
    std::wstring version;
    std::wstring downloadUrl;
    std::wstring sha256;
    uint64_t size = 0;
    std::wstring signature{}; // Detached P-256 signature of the executable SHA-256, hex encoded.
};

std::optional<UpdateRelease> checkForUpdate(std::wstring_view installedVersion);
// Returns a verified executable in the system temp directory. The caller owns it.
std::filesystem::path downloadUpdate(const UpdateRelease& release);
bool verifyUpdateSignature(const UpdateRelease& release);
bool verifyUpdateFile(const std::filesystem::path& file, const UpdateRelease& release);

}  // namespace clipnest

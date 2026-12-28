#pragma once

#include "update_network.h"

#include <filesystem>
#include <optional>

namespace clipnest {

// The caller retains ownership of downloadedFile if the handoff fails.
bool launchUpdateInstaller(const std::filesystem::path& downloadedFile, const UpdateRelease& release);

// Call before the normal application obtains its single-instance mutex.
std::optional<int> handleUpdateCommand();
bool awaitingUpdateStartup();
void confirmUpdateStartup();

}

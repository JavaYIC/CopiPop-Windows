#pragma once

#include <windows.h>
#include <filesystem>
#include <functional>
#include <string>
#include "model.h"
#include "store.h"
#include "open_hotkeys.h"

namespace clipnest {

bool setMultilineText(HWND field, const std::wstring& text);
bool editGroup(HWND owner, std::wstring& name, const std::wstring& parent = {});
using ApplyOpenKeys = std::function<std::wstring(const OpenHotkeys&)>;
bool editOpenKeys(HWND owner, const OpenHotkeys& keys, const ApplyOpenKeys& apply,
                  const std::function<void(HWND)>& privacy);
using ApplyPrivacy = std::function<bool(const PrivacyPolicy&, bool)>;
bool editPrivacy(HWND owner, const PrivacyPolicy& initial, bool encryptionAvailable, bool encrypted,
                 const ApplyPrivacy& apply);
bool chooseRecovery(HWND owner, const std::vector<RecoveryItem>& items,
                    std::vector<RecoveryItem>& selected, bool& confirmMissing);
bool recycleGroup(HWND owner, const std::filesystem::path& path);
using SaveClip = std::function<bool(Clip, const std::wstring&)>;
bool editClip(HWND owner, const Clip& clip, const std::wstring& body, bool editable, bool create,
              const SaveClip& persist);
std::filesystem::path chooseLibraryFile(HWND owner, bool save, bool folder = false);

}

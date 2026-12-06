#pragma once

#include <windows.h>
#include <filesystem>
#include <string>
#include "model.h"

namespace clipnest {

bool editClip(HWND owner, Clip& clip, std::wstring& body, bool editable, bool create);
std::filesystem::path chooseLibraryFile(HWND owner, bool save);

}

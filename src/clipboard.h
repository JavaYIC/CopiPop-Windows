#pragma once

#include "model.h"

#include <windows.h>
#include <string_view>

namespace clipnest {

enum class CaptureResult { Busy, Ignored, Captured };

CaptureResult readClipboard(HWND owner, Clip& clip, Payload& payload, bool includeOwned = false);
bool writeClipboard(HWND owner, const Payload& payload);
Payload makeTextPayload(std::wstring_view text);
std::wstring plainText(const Payload& payload);

// Delete the returned bitmap with DeleteObject when the preview changes.
HBITMAP makeImagePreview(const Payload& payload, int maxWidth, int maxHeight);
bool dragClipboard(const Payload& payload);
bool activatePasteTarget(HWND target);
bool sendPaste();

}

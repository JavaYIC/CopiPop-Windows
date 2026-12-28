#pragma once

#include "model.h"
#include "privacy.h"

#include <windows.h>
#include <cstddef>
#include <string_view>

namespace clipnest {

enum class CaptureResult { Busy, Ignored, Captured, Excluded };

// Validate external binary formats before importing or handing them to another app.
bool validClipboardPart(Format format, const uint8_t* bytes, size_t count);

CaptureResult readClipboard(HWND owner, Clip& clip, Payload& payload, bool includeOwned = false,
                            DWORD* sequence = nullptr, const PrivacyPolicy* privacy = nullptr);
void preservePrivacy(const Payload& from, Payload& to);
void restrictClipboard(Payload& data);
enum class ClipboardWrite { Written, Busy, Changed, Invalid, Failed };
enum class OutputIssue { None, Empty, Unsupported, MissingFile, InaccessibleFile };
OutputIssue checkOutput(const Payload& payload);
ClipboardWrite writeClipboardChecked(HWND owner, const Payload& payload, DWORD expectedSequence, DWORD& written);
bool writeClipboard(HWND owner, const Payload& payload, DWORD expectedSequence = 0);
Payload makeTextPayload(std::wstring_view text);
std::wstring plainText(const Payload& payload);

struct ImageInfo {
    int width = 0, height = 0;
    std::size_t bytes = 0;
};

// info describes the unscaled clipboard part used to render the preview.
// Delete the returned bitmap with DeleteObject when the preview changes.
HBITMAP makeImagePreview(const Payload& payload, int maxWidth, int maxHeight, ImageInfo* info = nullptr);
// Used only for exporting clipboard DIBs as image attachments.
HBITMAP makeDibAttachment(const Payload& payload);
bool dragClipboard(const Payload& payload);
bool activatePasteTarget(HWND target);
bool sendPaste(HWND target, DWORD sequence);

}

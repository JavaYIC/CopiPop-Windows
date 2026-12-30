#pragma once

#include "brand.h"

namespace clipnest::ui {

// Original 24-unit paths. Callers pass a physical pixel size at their current DPI.
enum class Icon {
    History, Favorite, Settings, All, Text, Link, Image, Files, RichText, Mail, Color, Markdown,
    Unfiled, Folder, FolderAdd, Keyboard, Branch, Chevron, Restore, Privacy, Cancel, Save, Close,
    PocketCat, Paw, PawRaised, Copy, Queue, FavoriteOutline, Pin, Search, Plus, Filter, Edit,
    Expand, Collapse, More, Inbox
};

void drawIcon(HDC dc, Icon icon, const RECT& bounds, int size,
              COLORREF ink = brand::iconInk, COLORREF detail = brand::iconDetail);

// Same bounds and diameter as the native button, with subpixel corner coverage.
void drawFace(HDC dc, const RECT& bounds, int diameter, COLORREF fill, COLORREF border);

} // namespace clipnest::ui

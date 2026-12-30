#pragma once

#include "brand.h"

namespace clipnest::ui {

// Original 24-unit paths. Callers pass a physical pixel size at their current DPI.
enum class Icon {
    History, Favorite, Settings, All, Text, Link, Image, Files, RichText, Mail, Color, Markdown,
    Unfiled, Folder, FolderAdd, Keyboard, Branch, Chevron, Restore, Privacy, Cancel, Save, Close,
    PocketCat, Ears, Paw, PawRaised, Copy, Queue, FavoriteOutline, Pin, Search, Plus, Filter, Edit,
    Expand, Collapse, More, Inbox
};

void drawIcon(HDC dc, Icon icon, const RECT& bounds, int size,
              COLORREF ink = brand::iconInk, COLORREF detail = brand::iconDetail);

enum class FaceStyle { Round, Pocket, Page };

// Page and Pocket keep the smaller corner on the side facing the other pane.
void drawFace(HDC dc, const RECT& bounds, int diameter, COLORREF fill, COLORREF border,
              FaceStyle style = FaceStyle::Round);

} // namespace clipnest::ui

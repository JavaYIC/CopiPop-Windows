#include "dusk_icons.h"
#include "controls.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <objidl.h>
// Older Windows SDK versions use unqualified min/max in gdiplus headers.
using std::min;
using std::max;
#include <gdiplus.h>

namespace clipnest::ui {
namespace {
using namespace Gdiplus;

// The UI needs paths only. No file decoding, external codecs or per-icon fonts.
struct DrawingRuntime {
    ULONG_PTR token = 0;
    DrawingRuntime() {
        GdiplusStartupInput input;
        input.SuppressExternalCodecs = TRUE;
        if (GdiplusStartup(&token, &input, nullptr) != Ok) token = 0;
    }
    ~DrawingRuntime() { if (token) GdiplusShutdown(token); }
};

bool drawingAvailable() {
    static DrawingRuntime runtime;
    return runtime.token != 0;
}

Color rgb(COLORREF c) { return Color(GetRValue(c), GetGValue(c), GetBValue(c)); }

// Keep paths in the same 24 x 24 coordinates as the artwork. All strokes
// scale with the path, including the line caps and the small secondary stars.
class Drawing {
    Graphics& canvas;
    GraphicsPath path;
    PointF point;
    const Color main, detail;

    void move(float x, float y) {
        path.StartFigure();
        point = {x, y};
    }
    void to(float x, float y) {
        path.AddLine(point, PointF(x, y));
        point = {x, y};
    }
    void curve(float a, float b, float c, float d, float x, float y) {
        path.AddBezier(point.X, point.Y, a, b, c, d, x, y);
        point = {x, y};
    }
    void quad(float a, float b, float x, float y) {
        curve((point.X + 2*a)/3, (point.Y + 2*b)/3, (x + 2*a)/3, (y + 2*b)/3, x, y);
    }
    void arc(float x, float y, float r, float start, float sweep) {
        path.AddArc(x-r, y-r, 2*r, 2*r, start, sweep);
        path.GetLastPoint(&point);
    }
    void box(float x, float y, float w, float h, float r) {
        move(x+r, y);
        arc(x+w-r, y+r, r, -90, 90);
        arc(x+w-r, y+h-r, r, 0, 90);
        arc(x+r, y+h-r, r, 90, 90);
        arc(x+r, y+r, r, 180, 90);
        path.CloseFigure();
    }
    void stroke(float width = 1.8f, bool secondary = false) {
        Pen pen(secondary ? detail : main, width);
        pen.SetLineJoin(LineJoinRound);
        pen.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        canvas.DrawPath(&pen, &path);
        path.Reset();
    }
    void fill(Color color) {
        SolidBrush brush(color);
        path.CloseFigure();
        canvas.FillPath(&brush, &path);
        path.Reset();
    }
    void spark(float x, float y, float r, bool secondary = true) {
        const auto k = r/10;
        move(x, y-r);
        quad(x+k, y-k, x+r, y);
        quad(x+k, y+k, x, y+r);
        quad(x-k, y+k, x-r, y);
        quad(x-k, y-k, x, y-r);
        fill(secondary ? detail : main);
    }
    void dot(float x, float y, float r) {
        SolidBrush brush(detail);
        canvas.FillEllipse(&brush, x-r, y-r, 2*r, 2*r);
    }

    void outlined(COLORREF surface, COLORREF edge, float width) {
        path.CloseFigure();
        SolidBrush brush(rgb(surface));
        canvas.FillPath(&brush, &path);
        Pen pen(rgb(edge), width);
        pen.SetLineJoin(LineJoinRound);
        canvas.DrawPath(&pen, &path);
        path.Reset();
    }
    void oval(float x, float y, float rx, float ry, COLORREF color) {
        SolidBrush brush(rgb(color));
        canvas.FillEllipse(&brush, x-rx, y-ry, 2*rx, 2*ry);
    }

    // Keep the 44-unit Pocket Cat artwork separate from the 24-unit toolbar set.
    void pocketCat() {
        const auto state = canvas.Save();
        canvas.ScaleTransform(24.f/44, 24.f/44);
        move(6,23.7f); quad(4,21,6,7.3f); quad(6.7f,4,10,5.9f);
        to(18.2f,11.7f); quad(22.2f,10.6f,25.8f,11.7f);
        to(34,5.9f); quad(37.3f,4,38,7.3f); quad(40,21,38,23.7f);
        curve(38,34.2f,6,34.2f,6,23.7f); outlined(brand::panel,brand::iconInk,1.75f);
        move(9,10.3f); to(13.8f,13.7f); to(8.9f,15.5f); fill(rgb(brand::apricot));
        move(35,10.3f); to(30.2f,13.7f); to(35.1f,15.5f); fill(rgb(brand::apricot));
        move(19.3f,12.2f); to(19.3f,14.2f); move(22.3f,11.8f); to(22.3f,15.2f);
        move(25.3f,12.2f); to(25.3f,14.2f); stroke(1.75f, true);
        for (float x : {15.9f,28.1f}) oval(x,20.3f,1.35f,1.35f,brand::ink);
        move(19.3f,22.5f); quad(20.3f,24.5f,22,22.3f); quad(23.7f,24.5f,24.7f,22.5f);
        stroke(1.4f);
        for (float x : {13.f,31.f}) oval(x,23,2.6f,1.25f,brand::apricot);
        move(4,20.1f); to(1.8f,19); move(5.1f,23.4f); to(2.5f,24);
        move(39.8f,20.1f); to(42.2f,19); move(38.9f,23.4f); to(41.5f,24);
        stroke(1.4f);
        move(6.5f,27); quad(22,30,37.5f,27); to(34.9f,36);
        quad(34.4f,39,30.9f,39); to(13,39); quad(9.6f,39,9.1f,36);
        outlined(brand::blueKey,brand::blueKeyInk,1.6f);
        for (float x : {12.5f,31.5f}) {
            path.AddEllipse(x-3.3f,25.1f,6.6f,6.f);
            outlined(brand::panel,brand::iconInk,1.6f);
        }
        // The pocket carries the same four-point star as the Favorites command.
        move(22,29); quad(22.4f,32.6f,26,33); quad(22.4f,33.4f,22,37);
        quad(21.6f,33.4f,18,33); quad(21.6f,32.6f,22,29); fill(rgb(brand::blueKeyInk));
        canvas.Restore(state);
    }

    void paw(bool raised) {
        const auto state = canvas.Save();
        canvas.TranslateTransform(12.f,12.f);
        canvas.RotateTransform(raised ? 10.f : -17.f);
        canvas.TranslateTransform(-12.f,-12.f);
        move(6.1f,14); quad(8.9f,10,12,10); quad(15.1f,10,17.9f,14);
        curve(20.2f,16.5f,20.5f,18.8f,18.4f,20.2f);
        curve(16.2f,21.6f,14.7f,19.8f,12,19.8f);
        curve(9.3f,19.8f,7.8f,21.6f,5.6f,20.2f);
        curve(3.5f,18.8f,3.8f,16.5f,6.1f,14); fill(main);
        SolidBrush brush(main);
        const auto toe = [&](float x, float y, float rx, float ry, float angle) {
            const auto before = canvas.Save();
            canvas.TranslateTransform(x,y);
            canvas.RotateTransform(angle);
            canvas.FillEllipse(&brush,-rx,-ry,2*rx,2*ry);
            canvas.Restore(before);
        };
        for (float side : {-1.f,1.f}) {
            toe(12+side*3.4f,5.9f,2.2f,3.1f,side*13);
            toe(12+side*8.6f,10.8f,2,2.8f,side*26);
        }
        canvas.Restore(state);
    }

public:
    Drawing(Graphics& target, COLORREF ink, COLORREF accent)
        : canvas(target), main(rgb(ink)), detail(rgb(accent)) {}

    void paint(Icon icon) {
        switch (icon) {
        case Icon::History:
            arc(12.005f,11.712f,9,-48.229f,-309.939f);
            move(12,7.5f); to(12,12); to(8.8f,14.8f); stroke();
            spark(19,5.5f,4.7f);
            break;
        case Icon::Favorite:
            move(10,2.9f); quad(11.4f,11.2f,19.1f,13); quad(11.4f,14.6f,10,22);
            quad(8,14.4f,1.3f,13); quad(8.7f,11,10,2.9f); fill(main);
            spark(18.6f,5.2f,4.5f); spark(19,19.5f,3.2f);
            break;
        case Icon::Settings:
            path.AddEllipse(5.9f,5.9f,12.2f,12.2f); stroke();
            for (int i = 0; i < 8; ++i) {
                const auto a = i * 0.785398163f, x = std::cos(a), y = std::sin(a);
                move(12+10*x,12+10*y); to(12+8.65f*x,12+8.65f*y);
            }
            stroke(2.2f); spark(12,12,3.8f);
            break;
        case Icon::All:
            spark(7.2f,7.4f,5.45f,false); dot(17.3f,7.4f,3);
            dot(7.2f,17.4f,3); spark(17.3f,17.4f,5.4f,false);
            break;
        case Icon::Text:
            move(3.8f,7.1f); to(3.8f,5); to(18,5);
            move(11.5f,5.2f); to(11.5f,19); move(7.7f,19.2f); to(15.3f,19.2f);
            stroke(); spark(19,11,4.2f);
            break;
        case Icon::Link:
            move(10,14); to(14,10);
            move(10.4f,6.5f); to(12.5f,4.4f); arc(15.5f,8.4f,5,-126.87f,163.74f); to(18,13);
            move(13.6f,17.5f); to(11.5f,19.6f); arc(8.5f,15.6f,5,53.13f,163.74f); to(6,11);
            stroke(); spark(5,5.7f,3.6f); spark(19,18.3f,3.6f);
            break;
        case Icon::Image:
            box(3,4,18,16,4); move(3.8f,16.3f); quad(9.1f,9.3f,14.3f,17.5f);
            to(16.9f,14.8f); to(20.3f,17.1f); stroke(); spark(15.4f,9.4f,3.9f);
            break;
        case Icon::Files:
            move(11,3); to(8.5f,3); arc(8.5f,6.5f,3.5f,-90,-90);
            arc(8.5f,17.5f,3.5f,180,-90); arc(15.5f,17.5f,3.5f,90,-90); to(19,11);
            move(9,12); to(13,12); move(9,16); to(15,16);
            stroke(); spark(17.3f,5.7f,5.5f);
            break;
        case Icon::RichText:
            move(4,5); to(12,5); move(4,10); to(15,10);
            move(4,15); to(20,15); move(4,20); to(14,20);
            stroke(); spark(18.6f,6.2f,4.35f);
            break;
        case Icon::Mail:
            move(11.5f,5); to(6,5); arc(6,8.5f,3.5f,-90,-90);
            arc(6,16.5f,3.5f,180,-90); arc(18,16.5f,3.5f,90,-90); to(21.5f,11.5f);
            move(3,7.8f); to(10.2f,13.3f); quad(12,14.7f,13.8f,13.3f); to(17,11);
            stroke(); spark(18.3f,5.7f,5.1f);
            break;
        case Icon::Color:
            move(14,5); to(12,2); curve(9,6,5,10,5,14.5f); arc(12,14.5f,7,180,-180); to(19,13.3f);
            move(8.6f,14.7f); quad(8.6f,17.6f,12,17.8f); stroke(); spark(18.3f,7.9f,4.9f);
            break;
        case Icon::Markdown:
            box(1.4f,5,21.2f,14,3.7f); stroke();
            move(5.3f,15); to(5.3f,9); to(8.4f,12.9f); to(11.5f,9); to(11.5f,15);
            move(16.7f,9); to(16.7f,15); move(14.5f,12.9f); to(16.7f,15.2f); to(18.9f,12.9f);
            stroke(1.7f);
            break;
        case Icon::Unfiled:
            move(2.6f,14); to(6,5); to(18,5); to(21.4f,14); to(21.4f,17);
            quad(21.4f,20,18.4f,20); to(5.6f,20); quad(2.6f,20,2.6f,17); path.CloseFigure();
            move(3,14); to(8,14); quad(12,19.4f,16,14); to(21,14); stroke(); spark(12,10,3.7f);
            break;
        case Icon::Folder:
        case Icon::FolderAdd:
            move(2.6f,18.14f); to(2.6f,6.1f); arc(4.7f,6.1f,2.1f,180,90);
            to(8.8f,4); curve(10.34f,4,10.73f,6.6f,12.35f,6.6f);
            arc(19.3f,8.7f,2.1f,-90,90); arc(19.3f,18.14f,2.1f,0,90);
            arc(4.7f,18.14f,2.1f,90,90); path.CloseFigure(); stroke();
            if (icon == Icon::Folder) spark(15.8f,13.6f,4.4f);
            else {
                move(8.8f,13.5f); to(15.2f,13.5f); move(12,10.3f); to(12,16.7f); stroke(2.2f,true);
            }
            break;
        case Icon::Keyboard:
            box(2,5,20,14,4); stroke();
            for (const float x : {6.1f,10.f,14.f,17.9f}) dot(x,9.4f,1);
            move(7.5f,14.4f); to(16.5f,14.4f); stroke(1.9f,true);
            break;
        case Icon::Branch:
            move(9,6.5f); to(13.8f,10.7f); quad(15.15f,12,13.8f,13.3f); to(9,17.5f); stroke();
            break;
        case Icon::Chevron:
            move(5.7f,9); to(10.6f,13.8f); quad(12,15.2f,13.4f,13.8f); to(18.3f,9); stroke(2);
            break;
        case Icon::Restore:
            arc(12.032f,11.903f,8.4f,-165.498f,286.547f);
            move(3.6f,4.5f); to(3.6f,10.1f); to(9.2f,10.1f); stroke(); spark(12.4f,12.6f,4.3f);
            break;
        case Icon::Privacy:
            move(12,2.4f); curve(14.2f,4.1f,17.05f,5.3f,20,5.95f); to(20,11);
            curve(20,16.1f,16.88f,19.64f,12,21.65f); curve(7.12f,19.64f,4,16.1f,4,11);
            to(4,5.95f); curve(6.95f,5.3f,9.8f,4.1f,12,2.4f); path.CloseFigure();
            stroke(); spark(12,11.6f,5.4f);
            break;
        case Icon::Cancel:
            move(6.2f,6.2f); to(17.8f,17.8f); move(17.8f,6.2f); to(6.2f,17.8f); stroke(2.2f);
            break;
        case Icon::Save:
            move(3.5f,12.4f); to(8.6f,18); to(20.2f,6); stroke(2.45f); spark(6.7f,5.9f,3.8f);
            break;
        case Icon::PocketCat:
            pocketCat();
            break;
        case Icon::Ears:
            // The type badge covers the lower edge of each ear.
            for (float sign : {-1.f, 1.f}) {
                const auto x = [sign](float v) { return 12.f + sign * v; };
                move(x(11), 12);
                curve(x(11.6f), 6, x(11.8f), .4f, x(9.7f), .4f);
                quad(x(8), .4f, x(1.1f), 6.1f);
                to(x(2), 13); fill(main);
                move(x(8.8f), 3.4f); quad(x(9.4f), 3.2f, x(9.3f), 7.4f);
                to(x(5.3f), 5.7f); fill(detail);
            }
            break;
        case Icon::Paw:
        case Icon::PawRaised:
            paw(icon == Icon::PawRaised);
            break;
        case Icon::Copy:
            move(8.3f,15.8f); to(6,15.8f); arc(6,12.8f,3,90,90);
            arc(6,5.9f,3,180,90); arc(12.9f,5.9f,3,270,90); to(15.9f,8);
            box(8.2f,8.2f,12.7f,12.7f,3); stroke();
            break;
        case Icon::Queue:
            for (float y : {5.f,12.f,19.f}) {
                move(9,y); to(20,y); move(4,y); to(5,y);
            }
            stroke(2.f);
            break;
        case Icon::FavoriteOutline:
            move(10,3); quad(11.6f,11,19,13); quad(11.6f,14.8f,10,22);
            quad(8.5f,14.8f,1.5f,13); quad(8.5f,11,10,3); stroke(1.6f);
            spark(19,5.4f,4);
            break;
        case Icon::Pin:
            move(13.5f,3.2f); to(20.8f,10.5f); to(19.1f,11.9f); to(17.3f,11.5f);
            to(13.1f,15.8f); to(13.3f,19.1f); to(12.2f,20.1f); to(3.9f,12);
            to(5,10.8f); to(8.2f,11.1f); to(12.5f,6.8f); to(12.1f,5);
            path.CloseFigure(); move(4,20); to(7.7f,16.2f); stroke();
            break;
        case Icon::Search:
            path.AddEllipse(3.65f,3.65f,13.3f,13.3f);
            move(15.5f,15.5f); to(20.3f,20.3f); stroke();
            break;
        case Icon::Plus:
            move(12,4); to(12,20); move(4,12); to(20,12); stroke(2.15f);
            break;
        case Icon::Filter:
            move(3,7.2f); to(6.5f,7.2f); move(11.5f,7.2f); to(21,7.2f);
            move(3,16.8f); to(12.5f,16.8f); move(17.5f,16.8f); to(21,16.8f);
            path.AddEllipse(6.5f,4.7f,5.f,5.f); stroke(); dot(15,16.8f,3.4f);
            break;
        case Icon::Edit:
            move(3.8f,20.2f); to(4.8f,15.1f); to(16,3.9f);
            quad(17.9f,2,19.8f,3.9f); quad(21.7f,5.8f,19.8f,7.7f);
            to(8.6f,18.9f); path.CloseFigure();
            move(13.6f,6.5f); to(17.5f,10.4f); move(13,20); to(20.2f,20); stroke();
            break;
        case Icon::Expand:
        case Icon::Collapse:
            for (float x : {-1.f,1.f}) for (float y : {-1.f,1.f}) {
                move(12+3.5f*x,12+8*y);
                const float d = icon == Icon::Expand ? 8.f : 3.5f;
                to(12+d*x,12+d*y); to(12+8*x,12+3.5f*y);
            }
            stroke();
            break;
        case Icon::More: {
            SolidBrush brush(main);
            for (float x : {5.f,12.f,19.f}) canvas.FillEllipse(&brush,x-1.5f,10.5f,3.f,3.f);
            break;
        }
        case Icon::Inbox:
            move(3,13); to(6.1f,5.7f); quad(7,4,8.7f,4); to(15.3f,4);
            quad(17.1f,4,17.9f,5.7f); to(21,13); to(21,18);
            quad(21,20,19,20); to(5,20); quad(3,20,3,18); path.CloseFigure();
            move(3,13); to(7,13); quad(8.2f,17.6f,12,17.6f); quad(15.8f,17.6f,17,13);
            to(21,13); stroke(); spark(12,9,4);
            break;
        case Icon::Close:
            move(5,5); to(19,19); move(19,5); to(5,19); stroke();
            break;
        }
    }
};
// Most wheel frames draw exactly the same few badges. Store premultiplied
// glyphs in one bounded DIB, independent of row count or the number of clips.
// A 24 px cell costs 108 KiB for the entire sheet. Only the UI thread paints.
template<int columns, int rows, int maxSide>
class IconSheet {
    struct Cell { Icon icon; int size; COLORREF ink, detail; };
    std::array<Cell, columns*rows> cells{};
    int side = 0, next = 0;
    HDC source = CreateCompatibleDC(nullptr);
    HBITMAP sheet = nullptr;
    BYTE* pixels = nullptr;

    bool resize(int size) {
        if (!source || size > maxSide) return false;
        if (side >= size) return true;
        const int pitch = (std::max(24, size) + 7) & ~7;
        BITMAPINFO info{};
        auto& header = info.bmiHeader;
        header.biSize = sizeof(header);
        header.biWidth = columns * pitch;
        header.biHeight = -rows * pitch;
        header.biPlanes = 1;
        header.biBitCount = 32;
        void* data = nullptr;
        auto bitmap = CreateDIBSection(source, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (!bitmap) return false;
        if (!SelectObject(source, bitmap)) { DeleteObject(bitmap); return false; }
        if (sheet) DeleteObject(sheet);
        sheet = bitmap;
        pixels = static_cast<BYTE*>(data);
        side = pitch;
        cells.fill({});
        next = 0;
        return true;
    }

public:
    ~IconSheet() {
        if (source) DeleteDC(source);
        if (sheet) DeleteObject(sheet);
    }
    bool draw(HDC dc, Icon icon, int left, int top, int size, COLORREF ink, COLORREF detail) {
        if (!resize(size)) return false;
        int i = 0;
        while (i < columns*rows) {
            const auto& cell = cells[i];
            if (cell.icon == icon && cell.size == size && cell.ink == ink && cell.detail == detail) break;
            ++i;
        }
        const bool missing = i == columns*rows;
        if (missing) {
            i = next;
            next = (next+1) % (columns*rows);
        }
        const int x = (i % columns) * side, y = (i / columns) * side;
        if (missing) {
            // Finish any outstanding reads from this tile before changing its bits.
            if (cells[i].size) GdiFlush();
            const int stride = columns * side * 4;
            Bitmap tile(size, size, stride, PixelFormat32bppPARGB, pixels + stride*y + x*4);
            Graphics g(&tile);
            if (g.Clear(Color(0,0,0,0)) != Ok) return false;
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(PixelOffsetModeHalf);
            g.ScaleTransform(size/24.f, size/24.f);
            Drawing(g,ink,detail).paint(icon);
            cells[i] = {icon,size,ink,detail};
        }
        return GdiAlphaBlend(dc, left, top, size, size, source, x, y, size, size,
                             {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA}) != FALSE;
    }
};
} // namespace

void drawIcon(HDC dc, Icon icon, const RECT& bounds, int size, COLORREF ink, COLORREF detail) {
    if (size <= 0 || !dc) return;
    if (!drawingAvailable()) return;
    // A single large selection marker must not resize every toolbar tile.
    static IconSheet<8, 6, 64> cache;
    static IconSheet<2, 2, 192> markers;
    const int left = (bounds.left+bounds.right-size)/2, top = (bounds.top+bounds.bottom-size)/2;
    const bool marker = icon == Icon::PocketCat || icon == Icon::Ears;
    if (marker ? markers.draw(dc, icon, left, top, size, ink, detail)
               : cache.draw(dc, icon, left, top, size, ink, detail)) return;
    Graphics g(dc);
    g.SetPageUnit(UnitPixel);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    const float x = (bounds.left + bounds.right - size) * .5f;
    const float y = (bounds.top + bounds.bottom - size) * .5f;
    g.TranslateTransform(x, y);
    g.ScaleTransform(size/24.f, size/24.f);
    Drawing(g, ink, detail).paint(icon);
}

void drawFace(HDC dc, const RECT& bounds, int diameter, COLORREF surface, COLORREF border, FaceStyle style) {
    const int w = bounds.right - bounds.left, h = bounds.bottom - bounds.top;
    if (w < 2 || h < 2 || !drawingAvailable()) {
        rounded(dc, bounds, diameter, surface, border);
        return;
    }
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHalf);
    const bool edged = surface != border;
    const float inset = edged ? .5f : 0.f;
    const float d = static_cast<float>(std::clamp(diameter, 2, std::min(w,h))) - 2 * inset;
    const float l = bounds.left + inset, t = bounds.top + inset;
    const float r = bounds.right - inset, b = bounds.bottom - inset;
    const float tl = style == FaceStyle::Page ? d * 12/27 : d;
    const float br = style == FaceStyle::Pocket ? d * 8/21 : d;
    GraphicsPath shape;
    shape.AddArc(l, t, tl, tl, 180.f, 90.f);
    shape.AddArc(r - d, t, d, d, 270.f, 90.f);
    shape.AddArc(r - br, b - br, br, br, 0.f, 90.f);
    shape.AddArc(l, b - d, d, d, 90.f, 90.f);
    if (style == FaceStyle::Page) {
        // Small, rounded speech-bubble tail. Its outermost edge is in the gutter.
        const float unit = d / 54.f;
        shape.AddBezier(l, t + 45 * unit, l - 5 * unit, t + 41 * unit, l - 7 * unit, t + 34 * unit, l - 8 * unit, t + 25 * unit);
        shape.AddBezier(l - 8 * unit, t + 25 * unit, l - 8 * unit, t + 21 * unit, l - 3 * unit, t + 23 * unit, l, t + 21 * unit);
    }
    shape.CloseFigure();
    SolidBrush brush(rgb(surface));
    g.FillPath(&brush, &shape);
    if (edged) {
        Pen pen(rgb(border));
        g.DrawPath(&pen, &shape);
    }
    if (style == FaceStyle::Pocket && surface == brand::selected) {
        const float unit = d / 42.f;
        const float x = r - 6 * unit, y = b - 3 * unit;
        GraphicsPath fold;
        fold.AddLine(x - 10 * unit, y, x, y - 10 * unit);
        fold.AddArc(x - 8 * unit, y - 8 * unit, 8 * unit, 8 * unit, 0.f, 90.f);
        fold.CloseFigure();
        const auto ink = rgb(brand::iconInk);
        SolidBrush shade(Color(43, ink.GetR(), ink.GetG(), ink.GetB()));
        g.FillPath(&shade, &fold);
    }
}

} // namespace clipnest::ui

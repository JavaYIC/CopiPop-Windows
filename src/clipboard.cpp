#include "clipboard.h"

#include <ole2.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cwctype>
#include <iterator>
#include <memory>
#include <utility>

namespace clipnest {
namespace {

constexpr size_t maxPayloadBytes = 32 * 1024 * 1024;
constexpr size_t maxPreviewCharacters = 16384;

class OpenClipboardScope {
public:
    explicit OpenClipboardScope(HWND window) : open_(OpenClipboard(window) != FALSE) {}
    ~OpenClipboardScope() { if (open_) CloseClipboard(); }
    explicit operator bool() const { return open_; }
    OpenClipboardScope(const OpenClipboardScope&) = delete;
    OpenClipboardScope& operator=(const OpenClipboardScope&) = delete;

private:
    bool open_;
};

struct ClipboardFormats {
    UINT html = RegisterClipboardFormatW(L"HTML Format");
    UINT rtf = RegisterClipboardFormatW(L"Rich Text Format");
    UINT png = RegisterClipboardFormatW(L"PNG");
    UINT own = RegisterClipboardFormatW(L"ClipNest.PersistentClipboard.1");
    UINT excluded = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    UINT dropEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
};

const ClipboardFormats& formats()
{
    static const ClipboardFormats registered;
    return registered;
}

// Windows clipboard privacy markers apply before reading any of the content,
// including an explicit request to store the current clipboard in a slot.
bool denies(DWORD format) {
    if (!format) return true;
    if (!IsClipboardFormatAvailable(format)) return false;
    const auto handle = static_cast<HGLOBAL>(GetClipboardData(format));
    if (!handle || GlobalSize(handle) < sizeof(DWORD)) return true;
    const auto value = GlobalLock(handle);
    if (!value) return true;
    DWORD include = 0;
    std::memcpy(&include, value, sizeof include);
    GlobalUnlock(handle);
    return include != 1;
}

bool excludedFromHistory() {
    return !formats().excluded || IsClipboardFormatAvailable(formats().excluded) || denies(formats().history);
}

UINT windowsFormat(Format format)
{
    switch (format) {
    case Format::Unicode: return CF_UNICODETEXT;
    case Format::Html:    return formats().html;
    case Format::Rtf:     return formats().rtf;
    case Format::Dib:     return CF_DIB;
    case Format::DibV5:   return CF_DIBV5;
    case Format::Png:     return formats().png;
    case Format::Files:   return CF_HDROP;
    case Format::NoCloud: return formats().cloud;
    case Format::NoHistory: return formats().history;
    }
    return 0;
}

const Part* findPart(const Payload& payload, Format format)
{
    const auto item = std::find_if(payload.begin(), payload.end(), [format](const Part& part) {
        return part.format == format;
    });
    return item == payload.end() ? nullptr : &*item;
}

std::wstring readWide(const uint8_t* bytes, size_t count)
{
    std::wstring text(count / sizeof(wchar_t), L'\0');
    if (!text.empty()) std::memcpy(text.data(), bytes, text.size() * sizeof(wchar_t));
    text.resize(std::char_traits<wchar_t>::length(text.c_str()));
    return text;
}

std::wstring fileList(const uint8_t* bytes, size_t count)
{
    DROPFILES header{};
    if (count < sizeof(header)) return {};
    std::memcpy(&header, bytes, sizeof(header));
    const size_t offset = header.pFiles;
    if (offset < sizeof(header) || offset >= count) return {};

    std::wstring result;
    if (header.fWide) {
        if (offset % sizeof(wchar_t)) return {};
        std::wstring names((count - offset) / sizeof(wchar_t), L'\0');
        if (names.empty()) return {};
        std::memcpy(names.data(), bytes + offset, names.size() * sizeof(wchar_t));
        auto cursor = names.cbegin();
        while (cursor != names.cend() && *cursor) {
            auto end = std::find(cursor, names.cend(), L'\0');
            if (end == names.cend()) return {};
            if (!result.empty()) result.append(L"\r\n");
            result.append(cursor, end);
            cursor = end + 1;
        }
        if (cursor == names.cend()) return {};
    } else {
        const auto* cursor = reinterpret_cast<const char*>(bytes + offset);
        const auto* limit = reinterpret_cast<const char*>(bytes + count);
        while (cursor != limit && *cursor) {
            const auto* end = std::find(cursor, limit, '\0');
            if (end == limit) return {};
            const int size = static_cast<int>(end - cursor);
            const int length = MultiByteToWideChar(CP_ACP, 0, cursor, size, nullptr, 0);
            if (!length) return {};
            if (!result.empty()) result.append(L"\r\n");
            const size_t start = result.size();
            result.resize(start + static_cast<size_t>(length));
            MultiByteToWideChar(CP_ACP, 0, cursor, size, result.data() + start, length);
            cursor = end + 1;
        }
        if (cursor == limit) return {};
    }
    return result;
}

bool copyFormat(Payload& payload, Format format, size_t& available)
{
    const UINT number = windowsFormat(format);
    if (!number || !IsClipboardFormatAvailable(number)) return false;
    const auto handle = static_cast<HGLOBAL>(GetClipboardData(number));
    if (!handle) return false;
    size_t size = GlobalSize(handle);
    if (!size || size > available) return false;
    Part part{format, std::vector<uint8_t>(size)};
    const auto* data = static_cast<const uint8_t*>(GlobalLock(handle));
    if (!data) return false;
    std::memcpy(part.bytes.data(), data, size);
    GlobalUnlock(handle);

    if (format == Format::Unicode) {
        size = 0;
        while (size + sizeof(wchar_t) <= part.bytes.size()) {
            wchar_t character = 0;
            std::memcpy(&character, part.bytes.data() + size, sizeof(character));
            size += sizeof(character);
            if (!character) break;
        }
        if (size < sizeof(wchar_t) || part.bytes[size - 2] || part.bytes[size - 1]) return false;
        part.bytes.resize(size);
        if (size == sizeof(wchar_t)) return false;
    } else if (format == Format::Html || format == Format::Rtf) {
        const auto end = std::find(part.bytes.begin(), part.bytes.end(), uint8_t{0});
        if (end == part.bytes.begin() || end == part.bytes.end()) return false;
        part.bytes.erase(end + 1, part.bytes.end());
        size = part.bytes.size();
    }
    if (!validClipboardPart(format, part.bytes.data(), part.bytes.size())) return false;
    payload.push_back(std::move(part));
    available -= size;
    return true;
}

std::wstring_view trim(std::wstring_view text)
{
    while (!text.empty() && std::iswspace(text.front())) text.remove_prefix(1);
    while (!text.empty() && std::iswspace(text.back())) text.remove_suffix(1);
    return text;
}

bool startsWith(std::wstring_view text, std::wstring_view prefix)
{
    return text.size() >= prefix.size() &&
        CompareStringOrdinal(text.data(), static_cast<int>(prefix.size()),
            prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
}

Kind classify(std::wstring_view text, bool rich, bool image, bool files)
{
    if (files) return Kind::Files;
    text = trim(text);
    if (text.empty() && image) return Kind::Image;
    if (!text.empty() && text.size() <= 4096 &&
        std::none_of(text.begin(), text.end(), [](wchar_t c) { return std::iswspace(c) != 0; })) {
        if (startsWith(text, L"https://") || startsWith(text, L"http://") ||
            startsWith(text, L"ftp://") || startsWith(text, L"www.")) return Kind::Link;
        if (text.front() == L'#' &&
            (text.size() == 4 || text.size() == 5 || text.size() == 7 || text.size() == 9) &&
            std::all_of(text.begin() + 1, text.end(), [](wchar_t c) { return std::iswxdigit(c) != 0; }))
            return Kind::Color;
        const auto at = text.find(L'@');
        if (at != std::wstring_view::npos && at > 0 && at + 1 < text.size() &&
            text.find(L'@', at + 1) == std::wstring_view::npos &&
            text.find_first_of(L"/\\<>:,;()[]\"") == std::wstring_view::npos) {
            const auto dot = text.find(L'.', at + 1);
            if (dot > at + 1 && dot != std::wstring_view::npos && dot + 1 < text.size())
                return Kind::Email;
        }
    }
    return rich ? Kind::RichText : Kind::Text;
}

std::wstring applicationName(HWND window)
{
    DWORD processId = 0;
    GetWindowThreadProcessId(window, &processId);
    if (!processId) return {};
    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processId);
    if (!process) return {};
    wchar_t path[1024]{};
    DWORD size = static_cast<DWORD>(std::size(path));
    const BOOL ok = QueryFullProcessImageNameW(process, 0, path, &size);
    CloseHandle(process);
    if (!ok) return {};
    const std::wstring_view name(path, size);
    const auto divider = name.find_last_of(L"\\/");
    return std::wstring(divider == std::wstring_view::npos ? name : name.substr(divider + 1));
}

std::wstring displayTitle(const Clip& clip)
{
    const auto text = trim(clip.text);
    auto line = text.substr(0, text.find_first_of(L"\r\n"));
    if (clip.kind == Kind::Files) {
        const auto divider = line.find_last_of(L"\\/");
        if (divider != std::wstring_view::npos && divider + 1 < line.size()) line.remove_prefix(divider + 1);
    }
    if (!line.empty()) {
        if (line.size() <= 90) return std::wstring(line);
        size_t end = 89;
        if (line[end - 1] >= 0xD800 && line[end - 1] <= 0xDBFF) --end;
        return std::wstring(line.substr(0, end)) + L"…";
    }
    if (clip.kind == Kind::Image) return L"图片";
    if (clip.kind == Kind::Files) return L"文件";
    if (clip.kind == Kind::RichText) return L"富文本";
    return L"文本";
}

HGLOBAL makeGlobal(const void* bytes, size_t size)
{
    if (!size) return nullptr;
    const HGLOBAL result = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, size);
    if (!result) return nullptr;
    void* target = GlobalLock(result);
    if (!target) {
        GlobalFree(result);
        return nullptr;
    }
    std::memcpy(target, bytes, size);
    GlobalUnlock(result);
    return result;
}

struct GlobalPart {
    UINT format = 0;
    HGLOBAL handle = nullptr;

    ~GlobalPart() { if (handle) GlobalFree(handle); }
    bool prepare(UINT number, const void* bytes, size_t size)
    {
        if (!number) return false;
        format = number;
        handle = makeGlobal(bytes, size);
        return handle != nullptr;
    }
    bool transfer()
    {
        if (!handle || !SetClipboardData(format, handle)) return false;
        handle = nullptr;
        return true;
    }
};

struct PreviewSize {
    int width;
    int height;
};

PreviewSize fitImage(uint64_t width, uint64_t height, int maxWidth, int maxHeight)
{
    const auto limitWidth = static_cast<uint64_t>(std::clamp(maxWidth, 1, 2048));
    const auto limitHeight = static_cast<uint64_t>(std::clamp(maxHeight, 1, 2048));
    if (width <= limitWidth && height <= limitHeight)
        return {static_cast<int>(width), static_cast<int>(height)};
    if (width * limitHeight > height * limitWidth)
        return {static_cast<int>(limitWidth), static_cast<int>(std::max<uint64_t>(1, height * limitWidth / width))};
    return {static_cast<int>(std::max<uint64_t>(1, width * limitHeight / height)), static_cast<int>(limitHeight)};
}

HBITMAP previewBitmap(PreviewSize size, void** pixels)
{
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size.width;
    info.bmiHeader.biHeight = -size.height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    return CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, pixels, nullptr, 0);
}

HBITMAP dibPreview(const Part& part, int maxWidth, int maxHeight, ImageInfo* info, bool attachment = false)
{
    BITMAPINFOHEADER header{};
    if (part.bytes.size() < sizeof(header)) return nullptr;
    std::memcpy(&header, part.bytes.data(), sizeof(header));
    if (header.biSize < sizeof(header) || header.biSize > part.bytes.size() ||
        header.biWidth <= 0 || header.biHeight == 0 || header.biPlanes != 1 ||
        (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS)) return nullptr;
    switch (header.biBitCount) {
    case 1: case 4: case 8: case 16: case 24: case 32: break;
    default: return nullptr;
    }
    const auto width = static_cast<uint64_t>(header.biWidth);
    const auto height = static_cast<uint64_t>(header.biHeight < 0 ?
        -static_cast<int64_t>(header.biHeight) : header.biHeight);
    if (width > 32768 || height > 32768) return nullptr;
    const uint64_t colors = header.biClrUsed ? header.biClrUsed :
        (header.biBitCount <= 8 ? (1u << header.biBitCount) : 0u);
    if (colors > 256 || (header.biCompression == BI_BITFIELDS &&
        (header.biBitCount != 16 && header.biBitCount != 32))) return nullptr;
    const uint64_t masks = header.biSize == sizeof(header) && header.biCompression == BI_BITFIELDS ? 12 : 0;
    const uint64_t imageStart = header.biSize + masks + colors * sizeof(RGBQUAD);
    const uint64_t stride = (width * header.biBitCount + 31) / 32 * 4;
    if (imageStart + stride * height > part.bytes.size()) return nullptr;

    const auto* source = reinterpret_cast<const BITMAPINFO*>(part.bytes.data());
    // Avoid the preview's 2048-pixel cap for common high-DPI screenshots.
    // Limit the decoded bitmap to 64 MiB even for low-bit-depth source images.
    const auto size = attachment && width * height <= 16u * 1024 * 1024 ?
        PreviewSize{static_cast<int>(width), static_cast<int>(height)} : fitImage(width, height, maxWidth, maxHeight);
    const HDC target = CreateCompatibleDC(nullptr);
    if (!target) return nullptr;
    void* pixels = nullptr;
    HBITMAP bitmap = previewBitmap(size, &pixels);
    if (bitmap) {
        const HGDIOBJ previous = SelectObject(target, bitmap);
        SetICMMode(target, ICM_OFF);
        SetStretchBltMode(target, HALFTONE);
        SetBrushOrgEx(target, 0, 0, nullptr);
        const int rows = StretchDIBits(target, 0, 0, size.width, size.height, 0, 0, header.biWidth,
            static_cast<int>(height), part.bytes.data() + static_cast<size_t>(imageStart),
            source, DIB_RGB_COLORS, SRCCOPY);
        SelectObject(target, previous);
        if (rows == GDI_ERROR || rows == 0) {
            DeleteObject(bitmap);
            bitmap = nullptr;
        } else {
            GdiFlush();
            auto* pixel = static_cast<uint32_t*>(pixels);
            for (int n = 0; n < size.width * size.height; ++n) pixel[n] |= 0xFF000000u;
        }
    }
    DeleteDC(target);
    if (bitmap && info) *info = {static_cast<int>(width), static_cast<int>(height), part.bytes.size()};
    return bitmap;
}

struct ReleaseInterface {
    void operator()(IUnknown* value) const { if (value) value->Release(); }
};

template <typename T>
using InterfacePtr = std::unique_ptr<T, ReleaseInterface>;

HBITMAP pngPreview(const Part& part, int maxWidth, int maxHeight, ImageInfo* info)
{
    IWICImagingFactory* factoryRaw = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&factoryRaw)))) return nullptr;
    InterfacePtr<IWICImagingFactory> factory(factoryRaw);
    IWICStream* streamRaw = nullptr;
    if (FAILED(factory->CreateStream(&streamRaw))) return nullptr;
    InterfacePtr<IWICStream> stream(streamRaw);
    if (part.bytes.empty() || part.bytes.size() > maxPayloadBytes ||
        FAILED(stream->InitializeFromMemory(const_cast<uint8_t*>(part.bytes.data()),
            static_cast<DWORD>(part.bytes.size())))) return nullptr;
    IWICBitmapDecoder* decoderRaw = nullptr;
    if (FAILED(factory->CreateDecoderFromStream(stream.get(), nullptr, WICDecodeMetadataCacheOnDemand,
        &decoderRaw))) return nullptr;
    InterfacePtr<IWICBitmapDecoder> decoder(decoderRaw);
    IWICBitmapFrameDecode* frameRaw = nullptr;
    if (FAILED(decoder->GetFrame(0, &frameRaw))) return nullptr;
    InterfacePtr<IWICBitmapFrameDecode> frame(frameRaw);
    UINT width = 0;
    UINT height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || !width || !height ||
        width > 16384 || height > 16384 || static_cast<uint64_t>(width) * height > 32'000'000)
        return nullptr;
    const auto size = fitImage(width, height, maxWidth, maxHeight);
    IWICBitmapScaler* scalerRaw = nullptr;
    if (FAILED(factory->CreateBitmapScaler(&scalerRaw))) return nullptr;
    InterfacePtr<IWICBitmapScaler> scaler(scalerRaw);
    if (FAILED(scaler->Initialize(frame.get(), static_cast<UINT>(size.width), static_cast<UINT>(size.height),
        WICBitmapInterpolationModeFant))) return nullptr;
    IWICFormatConverter* converterRaw = nullptr;
    if (FAILED(factory->CreateFormatConverter(&converterRaw))) return nullptr;
    InterfacePtr<IWICFormatConverter> converter(converterRaw);
    if (FAILED(converter->Initialize(scaler.get(), GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) return nullptr;
    void* pixels = nullptr;
    const HBITMAP bitmap = previewBitmap(size, &pixels);
    if (!bitmap) return nullptr;
    const auto stride = static_cast<UINT>(size.width) * 4;
    if (FAILED(converter->CopyPixels(nullptr, stride, stride * static_cast<UINT>(size.height),
        static_cast<BYTE*>(pixels)))) {
        DeleteObject(bitmap);
        return nullptr;
    }

    auto* pixel = static_cast<BYTE*>(pixels);
    for (int n = 0; n < size.width * size.height; ++n, pixel += 4) {
        const auto background = static_cast<unsigned>(255 - pixel[3]);
        for (size_t channel = 0; channel < 3; ++channel) {
            pixel[channel] = static_cast<BYTE>(std::min(255u, pixel[channel] + background));
        }
        pixel[3] = 255;
    }
    if (info) *info = {static_cast<int>(width), static_cast<int>(height), part.bytes.size()};
    return bitmap;
}

class DragData final : public IDataObject {
public:
    explicit DragData(const Payload& payload) : payload_(payload) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (id != IID_IUnknown && id != IID_IDataObject) return E_NOINTERFACE;
        *result = static_cast<IDataObject*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto count = static_cast<ULONG>(InterlockedDecrement(&references_));
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* result) override
    {
        if (!result) return E_POINTER;
        *result = {};
        const HRESULT status = QueryGetData(format);
        if (FAILED(status)) return status;
        HGLOBAL handle = nullptr;
        if (format->cfFormat == formats().dropEffect) {
            const DWORD effect = DROPEFFECT_COPY;
            handle = makeGlobal(&effect, sizeof(effect));
        } else {
            const Part* part = getPart(format->cfFormat);
            handle = makeGlobal(part->bytes.data(), part->bytes.size());
        }
        if (!handle) return E_OUTOFMEMORY;
        result->tymed = TYMED_HGLOBAL;
        result->hGlobal = handle;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override
    {
        if (!format) return E_POINTER;
        if (format->dwAspect != DVASPECT_CONTENT) return DV_E_DVASPECT;
        if (format->lindex != -1) return DV_E_LINDEX;
        if (!(format->tymed & TYMED_HGLOBAL)) return DV_E_TYMED;
        if (hasFileEffect() && format->cfFormat == formats().dropEffect) return S_OK;
        return getPart(format->cfFormat) ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* output) override
    {
        if (!output) return E_POINTER;
        output->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD direction, IEnumFORMATETC** result) override
    {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (direction != DATADIR_GET) return E_NOTIMPL;
        std::array<FORMATETC, 8> supported{};
        UINT count = 0;
        for (const auto& part : payload_) {
            const UINT number = windowsFormat(part.format);
            if (!number || part.bytes.empty()) continue;
            if (count == supported.size()) break;
            supported[count++] = {static_cast<CLIPFORMAT>(number), nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        }
        if (count < supported.size() && hasFileEffect()) {
            supported[count++] = {static_cast<CLIPFORMAT>(formats().dropEffect), nullptr,
                DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        }
        return SHCreateStdEnumFmtEtc(count, supported.data(), result);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override
    {
        return OLE_E_ADVISENOTSUPPORTED;
    }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    const Part* getPart(UINT format) const
    {
        const auto part = std::find_if(payload_.cbegin(), payload_.cend(), [format](const Part& item) {
            return !item.bytes.empty() && windowsFormat(item.format) == format;
        });
        return part == payload_.cend() ? nullptr : &*part;
    }
    bool hasFileEffect() const
    {
        return formats().dropEffect && getPart(CF_HDROP);
    }

    LONG references_ = 1;
    Payload payload_;
};

class DragSource final : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** result) override
    {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (id != IID_IUnknown && id != IID_IDropSource) return E_NOINTERFACE;
        *result = static_cast<IDropSource*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }
    ULONG STDMETHODCALLTYPE Release() override
    {
        const auto count = static_cast<ULONG>(InterlockedDecrement(&references_));
        if (!count) delete this;
        return count;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override
    {
        if (escape || (keys & MK_RBUTTON)) return DRAGDROP_S_CANCEL;
        return keys & MK_LBUTTON ? S_OK : DRAGDROP_S_DROP;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }

private:
    LONG references_ = 1;
};

bool isKeyDown(int key)
{
    return (GetAsyncKeyState(key) & 0x8000) != 0;
}

bool conflictingPasteKeys()
{
    return isKeyDown(VK_MENU) || isKeyDown(VK_SHIFT) || isKeyDown(VK_LWIN) ||
        isKeyDown(VK_RWIN) || isKeyDown('V');
}

}

bool validClipboardPart(Format format, const uint8_t* bytes, size_t count) {
    if (!bytes || !count || count > maxPayloadBytes) return false;
    switch (format) {
    case Format::NoCloud:
    case Format::NoHistory:
        return count == sizeof(DWORD) && !bytes[0] && !bytes[1] && !bytes[2] && !bytes[3];
    case Format::Unicode: {
        // Serialized payloads are not necessarily wchar_t-aligned.
        if (count % sizeof(wchar_t)) return false;
        bool low = false;
        for (size_t offset = 0; offset < count; offset += sizeof(wchar_t)) {
            wchar_t ch = 0;
            std::memcpy(&ch, bytes + offset, sizeof ch);
            if (!ch) return !low && offset + sizeof(ch) == count;
            if (low != (IS_LOW_SURROGATE(ch) != 0)) return false;
            low = IS_HIGH_SURROGATE(ch) != 0;
        }
        return false;
    }
    case Format::Html:
    case Format::Rtf:
        return count > 1 && bytes[count - 1] == 0 && !std::memchr(bytes, 0, count - 1);
    case Format::Files:
        return !fileList(bytes, count).empty();
    case Format::Png: {
        constexpr uint8_t png[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
        return count >= 33 && !std::memcmp(bytes, png, sizeof png);
    }
    case Format::Dib:
    case Format::DibV5: {
        BITMAPINFOHEADER header{};
        if (count < sizeof header) return false;
        std::memcpy(&header, bytes, sizeof header);
        if (header.biSize < sizeof header || header.biSize >= count || header.biWidth <= 0 ||
            header.biHeight == 0 || header.biPlanes != 1) return false;
        const auto bpp = header.biBitCount;
        if (header.biCompression != BI_RGB && header.biCompression != BI_BITFIELDS)
            return header.biSizeImage > 0 && header.biSizeImage <= count - header.biSize;
        if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return false;
        const uint64_t palette = header.biClrUsed ? header.biClrUsed : bpp <= 8 ? (1u << bpp) : 0u;
        const uint64_t masks = header.biSize == sizeof header && header.biCompression == BI_BITFIELDS ? 12 : 0;
        const uint64_t start = header.biSize + masks + palette * sizeof(RGBQUAD);
        const auto rows = static_cast<uint64_t>(std::abs(static_cast<int64_t>(header.biHeight)));
        const auto stride = (static_cast<uint64_t>(header.biWidth) * bpp + 31) / 32 * 4;
        return start < count && rows <= (count - start) / stride;
    }
    }
    return false;
}

CaptureResult readClipboard(HWND owner, Clip& clip, Payload& payload, bool includeOwned, DWORD* sequence, const PrivacyPolicy* privacy)
{
    if (privacy && !privacy->active()) return CaptureResult::Excluded;
    Payload result;
    size_t available = maxPayloadBytes;
    std::wstring source;
    bool localOnly = false;
    bool files = false;
    bool rich = false;
    bool image = false;
    {
        OpenClipboardScope lock(owner);
        if (!lock) return CaptureResult::Busy;
        if (sequence) *sequence = GetClipboardSequenceNumber();
        if (excludedFromHistory()) return CaptureResult::Excluded;
        if (!includeOwned && formats().own && IsClipboardFormatAvailable(formats().own))
            return CaptureResult::Ignored;
        const auto ownerWindow = GetClipboardOwner();
        source = applicationName(ownerWindow ? ownerWindow : GetForegroundWindow());
        if (privacy && privacy->blocks(ownerWindow ? source : std::wstring{})) return CaptureResult::Excluded;
        localOnly = denies(formats().cloud);
        copyFormat(result, Format::Unicode, available);
        files = copyFormat(result, Format::Files, available);
        const bool html = copyFormat(result, Format::Html, available);
        const bool rtf = copyFormat(result, Format::Rtf, available);
        rich = html || rtf;
        if (!files) {
            const bool dib = copyFormat(result, Format::DibV5, available) ||
                copyFormat(result, Format::Dib, available);
            const bool png = copyFormat(result, Format::Png, available);
            image = dib || png;
        }
        // Delayed rendering can change the sequence during a read. Observe it before unlocking.
        if (sequence) *sequence = GetClipboardSequenceNumber();
    }
    if (result.empty()) return CaptureResult::Ignored;

    Clip metadata;
    metadata.text = plainText(result);
    metadata.kind = classify(metadata.text, rich, image, files);
    if (metadata.text.size() > maxPreviewCharacters) {
        size_t end = maxPreviewCharacters;
        if (metadata.text[end - 1] >= 0xD800 && metadata.text[end - 1] <= 0xDBFF) --end;
        metadata.text.resize(end);
    }
    if (localOnly) {
        if (available < sizeof(DWORD)) return CaptureResult::Excluded;
        result.push_back({Format::NoCloud, std::vector<uint8_t>(sizeof(DWORD))});
    }
    metadata.source = std::move(source);
    metadata.title = displayTitle(metadata);
    metadata.copied = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    clip = std::move(metadata);
    payload = std::move(result);
    return CaptureResult::Captured;
}

void preservePrivacy(const Payload& from, Payload& to) {
    for (auto type : {Format::NoCloud, Format::NoHistory})
        if (findPart(from, type) && !findPart(to, type)) to.push_back({type, std::vector<uint8_t>(sizeof(DWORD))});
}

void restrictClipboard(Payload& data) {
    for (auto type : {Format::NoCloud, Format::NoHistory})
        if (!findPart(data, type)) data.push_back({type, std::vector<uint8_t>(sizeof(DWORD))});
}

OutputIssue checkOutput(const Payload& payload)
{
    if (payload.empty()) return OutputIssue::Empty;
    if (const auto* files = findPart(payload, Format::Files)) {
        const auto paths = fileList(files->bytes.data(), files->bytes.size());
        if (paths.empty()) return OutputIssue::Unsupported;
        for (size_t start = 0; start < paths.size();) {
            const auto end = paths.find(L"\r\n", start);
            const auto name = paths.substr(start, end - start);
            // Do not initiate a connection to a UNC server or mapped share
            // just to check an untrusted file list on the UI thread.
            if (name.size() > 2 && name[1] == L':' && (name[2] == L'\\' || name[2] == L'/')) {
                const auto drive = name.substr(0, 2) + L"\\";
                const auto type = GetDriveTypeW(drive.c_str());
                if (type == DRIVE_NO_ROOT_DIR) return OutputIssue::MissingFile;
                if (type != DRIVE_REMOTE && GetFileAttributesW(name.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    const auto error = GetLastError();
                    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ?
                        OutputIssue::MissingFile : OutputIssue::InaccessibleFile;
                }
            }
            if (end == std::wstring::npos) break;
            start = end + 2;
        }
    }
    if (std::all_of(payload.begin(), payload.end(), [](const Part& part) {
            return part.format == Format::Unicode || part.format == Format::NoCloud || part.format == Format::NoHistory;
        }) && plainText(payload).empty())
        return OutputIssue::Empty;
    return OutputIssue::None;
}

ClipboardWrite writeClipboardChecked(HWND owner, const Payload& payload, DWORD expectedSequence, DWORD& written)
{
    written = 0;
    constexpr size_t formatsCount = static_cast<size_t>(Format::NoHistory) + 1;
    if (!owner || payload.empty() || payload.size() > formatsCount) return ClipboardWrite::Invalid;
    std::array<GlobalPart, formatsCount> prepared{};
    std::array<bool, formatsCount> seen{};
    size_t total = 0;
    size_t count = 0;
    for (const auto& part : payload) {
        const auto format = static_cast<size_t>(part.format);
        if (format >= seen.size() || seen[format] || part.bytes.size() > maxPayloadBytes - total ||
            !validClipboardPart(part.format, part.bytes.data(), part.bytes.size())) return ClipboardWrite::Invalid;
        if (!prepared[count].prepare(windowsFormat(part.format), part.bytes.data(), part.bytes.size()))
            return ClipboardWrite::Failed;
        seen[format] = true;
        total += part.bytes.size();
        ++count;
    }

    if (count == size_t(seen[static_cast<size_t>(Format::NoCloud)]) + seen[static_cast<size_t>(Format::NoHistory)])
        return ClipboardWrite::Invalid;
    GlobalPart marker;
    GlobalPart dropEffect;
    const BYTE markerValue = 1;
    const DWORD copyEffect = DROPEFFECT_COPY;
    const bool files = findPart(payload, Format::Files) != nullptr;
    if (!marker.prepare(formats().own, &markerValue, sizeof(markerValue)) ||
        (files && !dropEffect.prepare(formats().dropEffect, &copyEffect, sizeof(copyEffect)))) return ClipboardWrite::Failed;

    {
        OpenClipboardScope lock(owner);
        if (!lock) return ClipboardWrite::Busy;
        if (expectedSequence && GetClipboardSequenceNumber() != expectedSequence) return ClipboardWrite::Changed;
        if (!EmptyClipboard()) return ClipboardWrite::Failed;
        // Install denials first. If Windows rejects a marker, never transfer
        // the content without the producer's restriction.
        const auto denial = [&](size_t i) {
            return payload[i].format == Format::NoCloud || payload[i].format == Format::NoHistory;
        };
        for (size_t i = 0; i < count; ++i)
            if (denial(i) && !prepared[i].transfer()) return ClipboardWrite::Failed;
        bool all = true;
        for (size_t i = 0; i < count; ++i)
            if (!denial(i) && !prepared[i].transfer()) all = false;
        if (files && !dropEffect.transfer()) all = false;
        if (!marker.transfer() || !all) return ClipboardWrite::Failed;
    }
    // On Windows the final sequence can be assigned at CloseClipboard.
    // A competing writer can win the interval immediately after it.
    written = GetClipboardSequenceNumber();
    if (GetClipboardOwner() != owner) return ClipboardWrite::Changed;
    return ClipboardWrite::Written;
}

bool writeClipboard(HWND owner, const Payload& payload, DWORD expectedSequence)
{
    DWORD written = 0;
    return writeClipboardChecked(owner, payload, expectedSequence, written) == ClipboardWrite::Written;
}

Payload makeTextPayload(std::wstring_view text)
{
    if (text.size() >= maxPayloadBytes / sizeof(wchar_t)) return {};
    Part part{Format::Unicode, std::vector<uint8_t>((text.size() + 1) * sizeof(wchar_t))};
    if (!text.empty()) std::memcpy(part.bytes.data(), text.data(), text.size() * sizeof(wchar_t));
    Payload payload;
    payload.push_back(std::move(part));
    return payload;
}

std::wstring plainText(const Payload& payload)
{
    if (const Part* text = findPart(payload, Format::Unicode)) return readWide(text->bytes.data(), text->bytes.size());
    if (const Part* files = findPart(payload, Format::Files)) return fileList(files->bytes.data(), files->bytes.size());
    return {};
}

HBITMAP makeDibAttachment(const Payload& payload)
{
    auto* part = findPart(payload, Format::DibV5);
    if (!part) part = findPart(payload, Format::Dib);
    return part ? dibPreview(*part, 2048, 2048, nullptr, true) : nullptr;
}

HBITMAP makeImagePreview(const Payload& payload, int maxWidth, int maxHeight, ImageInfo* info)
{
    if (info) *info = {};
    if (maxWidth < 1 || maxHeight < 1) return nullptr;
    if (const Part* png = findPart(payload, Format::Png)) {
        if (HBITMAP preview = pngPreview(*png, maxWidth, maxHeight, info)) return preview;
    }
    if (const Part* dib = findPart(payload, Format::DibV5)) {
        if (HBITMAP preview = dibPreview(*dib, maxWidth, maxHeight, info)) return preview;
    }
    if (const Part* dib = findPart(payload, Format::Dib)) return dibPreview(*dib, maxWidth, maxHeight, info);
    return nullptr;
}

bool dragClipboard(const Payload& payload)
{
    if (payload.empty() || !isKeyDown(VK_LBUTTON)) return false;
    InterfacePtr<IDataObject> data(new DragData(payload));
    InterfacePtr<IDropSource> source(new DragSource);
    DWORD performed = DROPEFFECT_NONE;
    return DoDragDrop(data.get(), source.get(), DROPEFFECT_COPY, &performed) == DRAGDROP_S_DROP &&
        performed != DROPEFFECT_NONE;
}

bool activatePasteTarget(HWND target)
{
    if (!target || !IsWindow(target)) return false;
    if (IsIconic(target)) ShowWindowAsync(target, SW_RESTORE);
    const HWND root = GetAncestor(target, GA_ROOT);
    if (!root) return false;
    if (GetAncestor(GetForegroundWindow(), GA_ROOT) == root) return true;
    SetForegroundWindow(root);
    for (int retry = 0; retry < 4; ++retry) {
        if (GetAncestor(GetForegroundWindow(), GA_ROOT) == root) return true;
        Sleep(12);
    }
    return false;
}

bool sendPaste(HWND target, DWORD sequence)
{
    // Never redirect a deferred paste after the user changed focus or copied something else.
    if (!target || target != GetForegroundWindow() || conflictingPasteKeys() ||
        !sequence || GetClipboardSequenceNumber() != sequence) return false;

    std::array<INPUT, 4> events{};
    UINT count = 0;
    const auto add = [&events, &count](WORD key, DWORD flags = 0) {
        INPUT& input = events[count++];
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        input.ki.dwFlags = flags;
    };
    const bool controlHeld = isKeyDown(VK_CONTROL);
    if (!controlHeld) add(VK_CONTROL);
    add('V');
    add('V', KEYEVENTF_KEYUP);
    if (!controlHeld) add(VK_CONTROL, KEYEVENTF_KEYUP);
    const auto sent = SendInput(count, events.data(), sizeof(INPUT));
    if (sent == count) return true;
    // A short write may have injected key-down but not its matching key-up.
    // Only release keys we pressed, never a Ctrl the user was already holding.
    if (sent) {
        const bool vDown = sent == (controlHeld ? 1u : 2u);
        count = 0;
        if (vDown) add('V', KEYEVENTF_KEYUP);
        if (!controlHeld) add(VK_CONTROL, KEYEVENTF_KEYUP);
        if (count) SendInput(count, events.data(), sizeof(INPUT));
    }
    return false;
}

}

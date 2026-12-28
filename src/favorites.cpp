#include "favorites.h"
#include "privacy.h"
#include "clipboard.h"
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <memory>
#include <utility>

namespace clipnest {
namespace {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
constexpr size_t maxBytes = 64 * 1024 * 1024;

bool utf8(std::wstring_view text, std::string& out) {
    if (text.empty()) { out.clear(); return true; }
    const int length = static_cast<int>(text.size());
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    out.resize(n);
    return WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), length, out.data(), n, nullptr, nullptr) == n;
}

bool readBytes(const fs::path& path, std::string& bytes) {
    // Inspect and read the same handle. Do not follow links or import an editor's partial write.
    const auto closeFile = [](HANDLE handle) { CloseHandle(handle); };
    HANDLE raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE) return false;
    std::unique_ptr<void, decltype(closeFile)> file(raw, closeFile);
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(raw) != FILE_TYPE_DISK || !GetFileInformationByHandle(raw, &info) ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) ||
        info.nFileSizeHigh || info.nFileSizeLow > maxBytes) return false;
    bytes.resize(info.nFileSizeLow);
    DWORD read = 0;
    return bytes.empty() || (ReadFile(raw, bytes.data(), info.nFileSizeLow, &read, nullptr) &&
                             read == info.nFileSizeLow);
}

fs::path temporary(const fs::path& file) {
    GUID guid{};
    wchar_t value[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, value, 40)) return {};
    return file.parent_path() / (std::wstring(L".copipop-") + value + L".tmp");
}

// Reuse the original PNG when available. DIB clipboard images are encoded
// through Windows Imaging Component, without changing the clipboard payload.
bool imageBytes(const Payload& payload, std::string& bytes) {
    for (const auto& part : payload) {
        if (part.format == Format::Png) {
            bytes.assign(reinterpret_cast<const char*>(part.bytes.data()), part.bytes.size());
            return !bytes.empty();
        }
    }
    ComPtr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(factory.GetAddressOf())))) return false;
    HBITMAP bitmap = makeDibAttachment(payload);
    if (!bitmap) return false;
    ComPtr<IWICBitmap> image;
    const auto hr = factory->CreateBitmapFromHBITMAP(bitmap, nullptr, WICBitmapIgnoreAlpha, &image);
    DeleteObject(bitmap);
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    UINT width = 0, height = 0;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    if (FAILED(hr) || FAILED(image->GetSize(&width, &height)) ||
        FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) ||
        FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(encoder->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)) ||
        FAILED(frame->SetSize(width, height)) || FAILED(frame->SetPixelFormat(&format)) ||
        FAILED(frame->WriteSource(image.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit())) return false;
    STATSTG info{};
    if (FAILED(stream->Stat(&info, STATFLAG_NONAME)) || !info.cbSize.QuadPart || info.cbSize.QuadPart > maxBytes ||
        FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr))) return false;
    bytes.resize(info.cbSize.LowPart);
    ULONG read = 0;
    return SUCCEEDED(stream->Read(bytes.data(), info.cbSize.LowPart, &read)) && read == bytes.size();
}

} // namespace

bool validGroup(const std::wstring& group) {
    if (group.empty()) return true;
    if (group.size() > 256 || group.find_first_of(L"<>:\"/|?*") != group.npos ||
        group.front() == L'\\' || group.back() == L'\\' || group.find(L"\\\\") != group.npos) return false;
    for (const auto& part : fs::path(group)) {
        auto name = part.wstring();
        if (name.empty() || name.front() == L'.' || name.back() == L'.' || name.back() == L' ' ||
            std::any_of(name.begin(), name.end(), [](wchar_t ch) { return ch < 32; })) return false;
        if (!_wcsicmp(name.c_str(), L"assets")) return false;
        name = name.substr(0, name.find(L'.'));
        name.erase(name.find_last_not_of(L' ') + 1);
        CharUpperBuffW(name.data(), static_cast<DWORD>(name.size()));
        if (name == L"NUL" || name == L"CON" || name == L"AUX" || name == L"PRN" ||
            name == L"CONIN$" || name == L"CONOUT$" || (name.size() == 4 &&
            (name.compare(0, 3, L"COM") == 0 || name.compare(0, 3, L"LPT") == 0) &&
            std::wstring_view(L"0123456789¹²³").find(name[3]) != name.npos)) return false;
    }
    return true;
}

bool plainDirectory(const fs::path& path) {
    const auto attr = GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) &&
           !(attr & FILE_ATTRIBUTE_REPARSE_POINT);
}

fs::path groupPath(const fs::path& root, const std::wstring& group, bool create) {
    if (!validGroup(group) || !plainDirectory(root)) return {};
    fs::path path = root;
    for (const auto& part : fs::path(group)) {
        path /= part;
        auto attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) {
            const auto error = GetLastError();
            if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) return {};
            if (!create) continue; // Missing parents are valid when detecting deletions.
            if (!CreateDirectoryW(path.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
            attr = GetFileAttributesW(path.c_str());
        }
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    }
    return path;
}

std::wstring noteIdentity(const fs::path& path, std::wstring* stamp) {
    if (stamp) stamp->clear();
    // A same-volume rename keeps the NTFS file ID even when the contents change.
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(file, &info) != FALSE;
    FILE_BASIC_INFO basic{};
    const bool stamped = stamp && GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof basic) &&
                         basic.ChangeTime.QuadPart != 0 && basic.LastWriteTime.QuadPart != 0;
    CloseHandle(file);
    if (!ok || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (!info.nFileIndexHigh && !info.nFileIndexLow)) return {};
    wchar_t value[25]{};
    swprintf_s(value, L"%08lX%08lX%08lX", info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow);
    if (stamped) {
        *stamp = std::wstring(value) + L":" + std::to_wstring(basic.ChangeTime.QuadPart) + L":" +
                 std::to_wstring(basic.LastWriteTime.QuadPart) + L":" + std::to_wstring(info.nFileSizeLow);
    }
    return value;
}

std::wstring noteBody(const Clip& clip, const Payload& payload) {
    if (clip.kind == Kind::Image) {
        std::wstring prefix;
        for (const auto& part : fs::path(clip.group)) if (!part.empty()) prefix += L"../";
        return L"![图片](" + prefix + L"assets/CopiPop-" + std::to_wstring(clip.id) + L".png)\n";
    }
    auto text = plainText(payload);
    if (clip.kind == Kind::Files) return L"```text\n" + text + L"\n```\n";
    if (clip.kind == Kind::RichText && text.empty()) return L"原富文本没有纯文本版本，请在 CopiPop 中粘贴。\n";
    return text;
}
std::wstring noteFileName(std::wstring_view title, size_t directoryLength, unsigned occurrence) {
    std::wstring stem = sensitiveText(title) ? L"隐私内容" : std::wstring(title);
    std::wstring lower(stem);
    if (!lower.empty()) CharLowerBuffW(lower.data(), static_cast<DWORD>(lower.size()));
    // Titles can be generated directly from a copied credential. Never use
    // recognizable key material in shell paths or the recent-file list.
    for (const auto prefix : {L"sk-", L"ghp_", L"gho_", L"ghu_", L"ghs_", L"ghr_",
                              L"github_pat_", L"akia", L"bearer ", L"eyj"}) {
        if (lower.size() >= 20 && lower.find(prefix) != lower.npos) {
            stem = L"API 密钥";
            break;
        }
    }
    constexpr std::wstring_view forbidden = L"<>:\"/\\|?*";
    constexpr std::wstring_view substitutes = L"＜＞：＂／＼｜？＊";
    for (auto& c : stem) {
        const auto pos = forbidden.find(c);
        if (pos != forbidden.npos) c = substitutes[pos];
        else if (c < 32) c = L' ';
    }
    const auto trim = [&] {
        stem.erase(0, stem.find_first_not_of(L" ."));
        stem.erase(stem.find_last_not_of(L" .") + 1);
    };
    trim();
    if (stem.size() >= 3 && !_wcsicmp(stem.c_str() + stem.size() - 3, L".md")) stem.resize(stem.size() - 3);
    trim();
    if (stem.empty()) stem = L"未命名收藏";
    const std::wstring suffix = occurrence > 1 ? L" (" + std::to_wstring(occurrence) + L").md" : L".md";
    if (directoryLength + suffix.size() + 8 >= MAX_PATH) return {};
    const auto limit = MAX_PATH - directoryLength - suffix.size() - 3;
    if (stem.size() > limit) {
        stem.resize(limit);
        if (IS_HIGH_SURROGATE(stem.back())) stem.pop_back();
        trim();
    }
    auto device = stem.substr(0, stem.find(L'.'));
    device.erase(device.find_last_not_of(L' ') + 1);
    CharUpperBuffW(device.data(), static_cast<DWORD>(device.size()));
    if (device == L"CON" || device == L"PRN" || device == L"AUX" || device == L"NUL" ||
        device == L"CONIN$" || device == L"CONOUT$" ||
        (device.size() == 4 && (device.compare(0, 3, L"COM") == 0 || device.compare(0, 3, L"LPT") == 0) &&
         std::wstring_view(L"0123456789¹²³").find(device[3]) != std::wstring_view::npos))
        stem.insert(0, 1, L'_');
    return stem + suffix;
}

bool isTextNote(const Clip& clip) {
    return clip.kind != Kind::Files && clip.kind != Kind::Image &&
        (clip.kind != Kind::RichText || !clip.text.empty());
}

bool readNote(const fs::path& path, std::wstring& body) {
    std::string bytes;
    if (!readBytes(path, bytes) || bytes.find('\0') != std::string::npos) return false;
    std::string_view text(bytes);
    if (text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
    if (text.empty()) { body.clear(); return true; }
    const int size = static_cast<int>(text.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (n <= 0 || n >= 16 * 1024 * 1024) return false;
    body.resize(n);
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, body.data(), n) == n;
}

NoteChanges::NoteChanges(fs::path directory, sqlite3* database)
    : directory_(std::move(directory)), database_(database) {}

// Unlike a scan stamp, the write time and file ID survive our own renames.
// If another editor modified a newly written file, rollback must keep both
// that file and the displaced .copipop-*.tmp copy for manual recovery.
std::optional<NoteChanges::Revision> NoteChanges::revision(const fs::path& path) noexcept {
    const auto file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool ok = GetFileInformationByHandle(file, &info) != FALSE;
    CloseHandle(file);
    if (!ok || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return {};
    return Revision{info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
                    info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime,
                    info.nFileSizeHigh, info.nFileSizeLow};
}

NoteChanges::~NoteChanges() {
    bool resolved = true;
    for (auto it = changes_.rbegin(); it != changes_.rend(); ++it) {
        if (it->action != Action::Removed && (!it->written || revision(it->path) != it->written)) {
            resolved = false;
            continue;
        }
        if (it->action == Action::Created) resolved &= DeleteFileW(it->path.c_str()) != FALSE;
        else if (it->action == Action::Renamed) resolved &= MoveFileExW(it->path.c_str(), it->backup.c_str(), 0) != FALSE;
        else resolved &= MoveFileExW(it->backup.c_str(), it->path.c_str(),
            it->action == Action::Removed ? 0 : MOVEFILE_REPLACE_EXISTING) != FALSE;
    }
    finishJournal(resolved);
}

void NoteChanges::commit() {
    bool resolved = true;
    for (const auto& change : changes_)
        if (change.action == Action::Removed || change.action == Action::Replaced)
            resolved &= DeleteFileW(change.backup.c_str()) != FALSE;
    changes_.clear();
    finishJournal(resolved);
}

bool NoteChanges::rename(const fs::path& from, const fs::path& to) {
    if (from == to) return true;
    const auto attrs = GetFileAttributesW(from.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    if (!prepare(Action::Renamed, to, from) || !MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    changes_.push_back({to, from, Action::Renamed, revision(to)});
    return true;
}

bool NoteChanges::write(const fs::path& path, std::string_view bytes, bool replace) {
    if (bytes.size() > maxBytes || !plainDirectory(directory_) || !plainDirectory(path.parent_path())) return false;
    const auto temp = temporary(path);
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
        written == bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);
    const auto backup = replace ? temporary(path) : fs::path{};
    if (ok) ok = prepare(replace ? Action::Replaced : Action::Created, path, backup, temp);
    if (ok) ok = replace ? !backup.empty() && ReplaceFileW(path.c_str(), temp.c_str(), backup.c_str(), 0, nullptr, nullptr)
                         : MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) { DeleteFileW(temp.c_str()); return false; }
    changes_.push_back({path, backup, replace ? Action::Replaced : Action::Created, revision(path)});
    return true;
}

bool NoteChanges::retire(const fs::path& path) {
    if (!plainDirectory(directory_) || !plainDirectory(path.parent_path())) return false;
    auto backup = temporary(path);
    if (backup.empty() || !prepare(Action::Removed, path, backup) ||
        !MoveFileExW(path.c_str(), backup.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    changes_.push_back({path, backup, Action::Removed, {}});
    return true;
}

bool NoteChanges::create(const fs::path& path, const Clip& clip, const Payload& payload) {
    if (clip.kind == Kind::Image) {
        const auto assets = directory_ / L"assets";
        if (!plainDirectory(directory_) || (!CreateDirectoryW(assets.c_str(), nullptr) &&
            GetLastError() != ERROR_ALREADY_EXISTS) || !plainDirectory(assets)) return false;
        std::string png;
        if (!imageBytes(payload, png)) return false;
        const auto asset = directory_ / L"assets" / (L"CopiPop-" + std::to_wstring(clip.id) + L".png");
        std::string existing;
        if (!write(asset, png, false) && (!readBytes(asset, existing) || existing != png)) return false;
    }
    std::string bytes;
    return utf8(noteBody(clip, payload), bytes) && write(path, bytes, false);
}

bool NoteChanges::matches(const fs::path& path, const Clip& clip, const Payload& payload) const {
    std::wstring body;
    if (!readNote(path, body) || body != noteBody(clip, payload)) return false;
    if (clip.kind != Kind::Image) return true;
    const auto assets = directory_ / L"assets";
    std::string png, existing;
    return plainDirectory(assets) && imageBytes(payload, png) &&
           readBytes(assets / (L"CopiPop-" + std::to_wstring(clip.id) + L".png"), existing) && png == existing;
}

bool NoteChanges::update(const fs::path& path, std::wstring_view previous, std::wstring_view body) {
    std::wstring current;
    if (!readNote(path, current)) return false;
    if (current == body) return true;
    std::string bytes;
    if (current != previous || !utf8(body, bytes) || !write(path, bytes, true)) return false;
    // A save could have raced the first comparison. Compare the actual displaced file
    // before committing. The transaction will restore it if the comparison fails.
    return readNote(changes_.back().backup, current) && current == previous;
}

bool NoteChanges::remove(const fs::path& path, const Clip& clip, const Payload& payload) {
    std::wstring current;
    const auto expected = noteBody(clip, payload);
    if (!readNote(path, current) || current != expected || !retire(path) ||
        !readNote(changes_.back().backup, current) || current != expected) return false;
    if (clip.kind == Kind::Image) {
        const auto asset = directory_ / L"assets" / (L"CopiPop-" + std::to_wstring(clip.id) + L".png");
        std::string original, existing;
        if (!plainDirectory(asset.parent_path()) && GetFileAttributesW(asset.parent_path().c_str()) != INVALID_FILE_ATTRIBUTES)
            return false;
        if (imageBytes(payload, original) && readBytes(asset, existing) && existing == original &&
            (!retire(asset) || !readBytes(changes_.back().backup, existing) || existing != original)) return false;
    }
    return true;
}
} // namespace clipnest

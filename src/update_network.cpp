#include "update_network.h"
#include "update_version.h"
#include "release_key.h"

#include <windows.h>
#include <bcrypt.h>
#include <objbase.h>
#include <roapi.h>
#include <windows.data.json.h>
#include <winhttp.h>
#include <wrl/client.h>
#include <wrl/wrappers/corewrappers.h>

#include <algorithm>
#include <array>
#include <vector>
#include <cmath>

namespace clipnest {
namespace {

using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Wrappers::HString;
using Microsoft::WRL::Wrappers::HStringReference;
using namespace ABI::Windows::Data::Json;

constexpr wchar_t latestUrl[] = L"https://api.github.com/repos/JavaYIC/CopiPop-Windows/releases/latest";
constexpr wchar_t releasePrefix[] = L"https://github.com/JavaYIC/CopiPop-Windows/releases/download/";
constexpr wchar_t executableName[] = L"CopiPop.exe";
constexpr size_t maxMetadataBytes = 256 * 1024;
using updates::maxUpdateBytes;
constexpr ULONGLONG requestBudgetMs = 25'000;
constexpr ULONGLONG downloadBudgetMs = 60'000;

using updates::Version;
using updates::parseVersion;
using Digest = std::array<UCHAR, 32>;


std::wstring versionText(const Version& version)
{
    return std::to_wstring(version[0]) + L'.' + std::to_wstring(version[1]) + L'.' + std::to_wstring(version[2]);
}

int hexDigit(wchar_t ch)
{
    if (ch >= L'0' && ch <= L'9')
        return ch - L'0';
    if (ch >= L'a' && ch <= L'f')
        return ch - L'a' + 10;
    if (ch >= L'A' && ch <= L'F')
        return ch - L'A' + 10;
    return -1;
}

template<size_t Length>
std::optional<std::array<UCHAR,Length>> parseHex(std::wstring_view text)
{
    std::array<UCHAR,Length> result{};
    if (text.size() != result.size() * 2)
        return {};
    for (size_t i = 0; i < result.size(); ++i) {
        const int high = hexDigit(text[i * 2]);
        const int low = hexDigit(text[i * 2 + 1]);
        if (high < 0 || low < 0)
            return {};
        result[i] = static_cast<UCHAR>(high * 16 + low);
    }
    return result;
}

std::optional<Digest> parseDigest(std::wstring_view text) {
    return parseHex<32>(text);
}

std::wstring assetUrl(std::wstring_view version)
{
    return std::wstring(releasePrefix) + L'v' + std::wstring(version) + L'/' + executableName;
}

std::wstring jsonString(IJsonObject* object, const wchar_t* key)
{
    HString value;
    if (FAILED(object->GetNamedString(HStringReference(key).Get(), value.GetAddressOf())))
        return {};
    UINT32 length = 0;
    const wchar_t* data = value.GetRawBuffer(&length);
    return std::wstring(data, length);
}

bool jsonFalse(IJsonObject* object, const wchar_t* key)
{
    boolean value = true;
    return SUCCEEDED(object->GetNamedBoolean(HStringReference(key).Get(), &value)) && !value;
}

std::optional<UpdateRelease> parseLatestRelease(std::string_view metadata, std::wstring_view installed)
{
    const auto current = parseVersion(installed);
    if (!current || metadata.empty() || metadata.size() > maxMetadataBytes)
        return {};

    const int bytes = static_cast<int>(metadata.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, metadata.data(), bytes, nullptr, 0);
    if (count <= 0)
        return {};
    std::wstring wide(static_cast<size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, metadata.data(), bytes, wide.data(), count) != count)
        return {};

    struct Runtime {
        HRESULT result = RoInitialize(RO_INIT_MULTITHREADED);
        ~Runtime() { if (SUCCEEDED(result)) RoUninitialize(); }
    } runtime;
    if (FAILED(runtime.result) && runtime.result != RPC_E_CHANGED_MODE)
        return {};

    HString input;
    ComPtr<IJsonObjectStatics> parser;
    ComPtr<IJsonObject> root;
    boolean valid = false;
    if (FAILED(input.Set(wide.data(), static_cast<UINT32>(wide.size()))) ||
        FAILED(RoGetActivationFactory(HStringReference(RuntimeClass_Windows_Data_Json_JsonObject).Get(),
                                      IID_PPV_ARGS(parser.GetAddressOf()))) ||
        FAILED(parser->TryParse(input.Get(), root.GetAddressOf(), &valid)) || !valid || !root)
        return {};
    if (!jsonFalse(root.Get(), L"draft") || !jsonFalse(root.Get(), L"prerelease"))
        return {};

    const std::wstring tag = jsonString(root.Get(), L"tag_name");
    if (tag.empty() || tag.front() != L'v')
        return {};
    const auto tagVersion = std::wstring_view(tag).substr(1);
    const auto version = parseVersion(tagVersion);
    if (!version || *version <= *current)
        return {};

    ComPtr<IJsonArray> assets;
    ComPtr<ABI::Windows::Foundation::Collections::IVector<IJsonValue*>> entries;
    UINT32 countAssets = 0;
    if (FAILED(root->GetNamedArray(HStringReference(L"assets").Get(), assets.GetAddressOf())) || !assets ||
        FAILED(assets.As(&entries)) || FAILED(entries->get_Size(&countAssets)))
        return {};

    std::optional<UpdateRelease> update;
    const auto expectedUrl = assetUrl(tagVersion);
    for (UINT32 i = 0; i < countAssets; ++i) {
        ComPtr<IJsonObject> asset;
        if (FAILED(assets->GetObjectAt(i, asset.GetAddressOf())) || !asset ||
            jsonString(asset.Get(), L"name") != executableName)
            continue;
        if (update || jsonString(asset.Get(), L"state") != L"uploaded" ||
            jsonString(asset.Get(), L"browser_download_url") != expectedUrl)
            return {};
        const auto digest = jsonString(asset.Get(), L"digest");
        constexpr std::wstring_view prefix = L"sha256:";
        double bytesInAsset = 0;
        if (digest.compare(0, prefix.size(), prefix) != 0 ||
            !parseDigest(std::wstring_view(digest).substr(prefix.size())) ||
            FAILED(asset->GetNamedNumber(HStringReference(L"size").Get(), &bytesInAsset)) ||
            !(bytesInAsset >= 1 && bytesInAsset <= maxUpdateBytes && std::floor(bytesInAsset) == bytesInAsset))
            return {};
        update.emplace(UpdateRelease{
            versionText(*version), expectedUrl, digest.substr(prefix.size()), static_cast<uint64_t>(bytesInAsset)
        });
    }
    return update;
}

struct Url {
    std::wstring host;
    std::wstring path;
};

std::optional<Url> httpsUrl(std::wstring_view value)
{
    constexpr std::wstring_view scheme = L"https://";
    if (value.size() > 16384 || value.substr(0, scheme.size()) != scheme ||
        std::any_of(value.begin(), value.end(), [](wchar_t c) {
            return c <= L' ' || c >= 127 || c == L'\\' || c == L'#';
        }))
        return {};
    value.remove_prefix(scheme.size());
    const auto slash = value.find(L'/');
    if (slash == 0 || slash == std::wstring_view::npos)
        return {};
    return Url{std::wstring(value.substr(0, slash)), std::wstring(value.substr(slash))};
}

bool githubAssetHost(std::wstring_view host)
{
    return host == L"release-assets.githubusercontent.com" || host == L"objects.githubusercontent.com" ||
           host == L"github-releases.githubusercontent.com";
}

class HttpHandle {
public:
    ~HttpHandle() { reset(); }
    HttpHandle() = default;
    HttpHandle(const HttpHandle&) = delete;
    HttpHandle& operator=(const HttpHandle&) = delete;

    void reset(HINTERNET handle = nullptr)
    {
        if (handle_)
            WinHttpCloseHandle(handle_);
        handle_ = handle;
    }

    HINTERNET get() const { return handle_; }

private:
    HINTERNET handle_ = nullptr;
};

class HttpRequest {
public:
    bool open(std::wstring_view url, bool forDownload)
    {
        deadline_ = GetTickCount64() + (forDownload ? downloadBudgetMs : requestBudgetMs);
        session_.reset(WinHttpOpen(L"CopiPop Update", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
        if (!session_.get() || !WinHttpSetTimeouts(session_.get(), 5000, 5000, 5000, 7000))
            return false;

        auto target = httpsUrl(url);
        if (!target || target->host != (forDownload ? L"github.com" : L"api.github.com"))
            return false;
        for (int redirects = 0; redirects <= 3; ++redirects) {
            DWORD status = 0;
            if (!issue(*target, !forDownload, status))
                return false;
            if (status == 200)
                return true;
            if (!forDownload || (status != 301 && status != 302 && status != 303 && status != 307 && status != 308))
                return false;
            target = httpsUrl(redirectLocation());
            if (!target || !githubAssetHost(target->host))
                return false;
        }
        return false;
    }

    bool read(void* buffer, DWORD capacity, DWORD& count) const
    {
        return GetTickCount64() < deadline_ && WinHttpReadData(request_.get(), buffer, capacity, &count) &&
               GetTickCount64() < deadline_;
    }

private:
    bool issue(const Url& url, bool metadata, DWORD& status)
    {
        if (GetTickCount64() >= deadline_)
            return false;
        request_.reset();
        connection_.reset(WinHttpConnect(session_.get(), url.host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connection_.get())
            return false;
        request_.reset(WinHttpOpenRequest(connection_.get(), L"GET", url.path.c_str(), nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                          WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE));
        if (!request_.get())
            return false;
        DWORD noRedirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
        DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
        if (!WinHttpSetOption(request_.get(), WINHTTP_OPTION_REDIRECT_POLICY, &noRedirect, sizeof noRedirect) ||
            !WinHttpSetOption(request_.get(), WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof disabled))
            return false;
        const wchar_t* headers = metadata ? L"Accept: application/vnd.github+json\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
        DWORD statusSize = sizeof status;
        return WinHttpSendRequest(request_.get(), headers, metadata ? static_cast<DWORD>(-1) : 0,
                                  WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
               WinHttpReceiveResponse(request_.get(), nullptr) &&
               WinHttpQueryHeaders(request_.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                   WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX);
    }

    std::wstring redirectLocation() const
    {
        DWORD bytes = 0;
        WinHttpQueryHeaders(request_.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                            nullptr, &bytes, WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bytes == 0 || bytes > 16384 * sizeof(wchar_t))
            return {};
        std::wstring location(bytes / sizeof(wchar_t), L'\0');
        if (!WinHttpQueryHeaders(request_.get(), WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX,
                                 location.data(), &bytes, WINHTTP_NO_HEADER_INDEX))
            return {};
        location.resize(bytes / sizeof(wchar_t));
        return location;
    }

    HttpHandle session_;
    HttpHandle connection_;
    HttpHandle request_;
    ULONGLONG deadline_ = 0;
};

class Sha256 {
public:
    ~Sha256()
    {
        if (hash_) BCryptDestroyHash(hash_);
        if (algorithm_) BCryptCloseAlgorithmProvider(algorithm_, 0);
    }

    bool start()
    {
        return BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
               BCryptCreateHash(algorithm_, &hash_, nullptr, 0, nullptr, 0, 0) >= 0;
    }

    bool append(UCHAR* data, DWORD size) { return BCryptHashData(hash_, data, size, 0) >= 0; }

    bool matches(const Digest& expected)
    {
        Digest result{};
        return BCryptFinishHash(hash_, result.data(), static_cast<ULONG>(result.size()), 0) >= 0 &&
               result == expected;
    }

private:
    BCRYPT_ALG_HANDLE algorithm_ = nullptr;
    BCRYPT_HASH_HANDLE hash_ = nullptr;
};

class FileHandle {
public:
    explicit FileHandle(HANDLE handle) : handle_(handle) {}
    ~FileHandle() { if (valid()) CloseHandle(handle_); }
    FileHandle(const FileHandle&) = delete;
    FileHandle& operator=(const FileHandle&) = delete;

    bool valid() const { return handle_ != INVALID_HANDLE_VALUE; }
    HANDLE get() const { return handle_; }

private:
    HANDLE handle_;
};

std::filesystem::path tempExecutable()
{
    std::wstring folder(32768, L'\0');
    const DWORD length = GetTempPathW(static_cast<DWORD>(folder.size()), folder.data());
    GUID id{};
    wchar_t name[39]{};
    if (!length || length >= folder.size() || FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, name, 39))
        return {};
    return std::filesystem::path(folder.data()) / (std::wstring(L"CopiPop-update-") + name + L".exe");
}

bool readDownload(HttpRequest& request, HANDLE file, const UpdateRelease& update, const Digest& expected)
{
    Sha256 hash;
    if (!hash.start())
        return false;
    std::vector<UCHAR> buffer(16384);
    for (uint64_t written = 0;;) {
        DWORD received = 0;
        if (!request.read(buffer.data(), static_cast<DWORD>(buffer.size()), received))
            return false;
        if (!received)
            return written == update.size && hash.matches(expected) && FlushFileBuffers(file);
        DWORD stored = 0;
        if (received > update.size - written || !hash.append(buffer.data(), received) ||
            !WriteFile(file, buffer.data(), received, &stored, nullptr) || stored != received)
            return false;
        written += stored;
    }
}

bool safeDownloadUrl(const UpdateRelease& update)
{
    const auto version = parseVersion(update.version);
    if (!version)
        return false;
    if (update.downloadUrl == assetUrl(versionText(*version)))
        return true;
    return (*version)[2] == 0 && update.downloadUrl ==
           assetUrl(std::to_wstring((*version)[0]) + L'.' + std::to_wstring((*version)[1]));
}

}  // namespace

bool verifyUpdateSignature(const UpdateRelease& release)
{
    auto digest = parseDigest(release.sha256);
    auto signature = parseHex<64>(release.signature);
    auto blob = parseHex<72>(updates::signingKey);
    if (!digest || !signature || !blob) return false;
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_ECDSA_P256_ALGORITHM,nullptr,0)<0) return false;
    BCRYPT_KEY_HANDLE key = nullptr;
    const bool verified =
        BCryptImportKeyPair(algorithm,nullptr,BCRYPT_ECCPUBLIC_BLOB,&key,blob->data(),72,0)>=0 &&
        BCryptVerifySignature(key,nullptr,digest->data(),32,signature->data(),64,0)>=0;
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(algorithm,0);
    return verified;
}

// Derive the detached signature URL from the already validated GitHub asset.
// Never follow a second download URL supplied by arbitrary release metadata.
static bool fetchSignature(UpdateRelease& update)
{
    HttpRequest request;
    if (!safeDownloadUrl(update) || !request.open(update.downloadUrl+L".sig",true)) return false;
    std::array<char,129> data{};
    DWORD total = 0;
    while (total < data.size()) {
        DWORD count = 0;
        if (!request.read(data.data()+total,static_cast<DWORD>(data.size())-total,count)) return false;
        if (!count) break;
        total += count;
    }
    if (total!=128) return false;
    update.signature.assign(data.data(),data.data()+total);
    return verifyUpdateSignature(update);
}

std::optional<UpdateRelease> checkForUpdate(std::wstring_view installedVersion)
{
    HttpRequest request;
    if (!request.open(latestUrl, false))
        return {};
    std::string metadata;
    std::array<char, 4096> buffer{};
    for (;;) {
        DWORD received = 0;
        if (!request.read(buffer.data(), static_cast<DWORD>(buffer.size()), received) ||
            received > maxMetadataBytes - metadata.size())
            return {};
        if (!received) {
            auto update = parseLatestRelease(metadata, installedVersion);
            if (!update || !fetchSignature(*update)) return {};
            return update;
        }
        metadata.append(buffer.data(), received);
    }
}

std::filesystem::path downloadUpdate(const UpdateRelease& release)
{
    const auto digest = parseDigest(release.sha256);
    if (!digest || release.size == 0 || release.size > maxUpdateBytes || !safeDownloadUrl(release) || !verifyUpdateSignature(release))
        return {};
    HttpRequest request;
    if (!request.open(release.downloadUrl, true))
        return {};
    const auto path = tempExecutable();
    if (path.empty())
        return {};
    bool ok = false;
    {
        FileHandle file(CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
        if (!file.valid())
            return {};
        ok = readDownload(request, file.get(), release, *digest);
    }
    if (!ok) {
        DeleteFileW(path.c_str());
        return {};
    }
    return path;
}

bool verifyUpdateFile(const std::filesystem::path& file, const UpdateRelease& release)
{
    const auto digest = parseDigest(release.sha256);
    if (!digest || release.size == 0 || release.size > maxUpdateBytes)
        return false;
    FileHandle input(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    BY_HANDLE_FILE_INFORMATION fileInfo{};
    LARGE_INTEGER bytes{};
    if (!input.valid() || GetFileType(input.get()) != FILE_TYPE_DISK ||
        !GetFileInformationByHandle(input.get(), &fileInfo) ||
        (fileInfo.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        !GetFileSizeEx(input.get(), &bytes) || bytes.QuadPart != static_cast<LONGLONG>(release.size))
        return false;

    Sha256 hash;
    if (!hash.start())
        return false;
    std::vector<UCHAR> buffer(16384);
    for (uint64_t read = 0;;) {
        DWORD received = 0;
        if (!ReadFile(input.get(), buffer.data(), static_cast<DWORD>(buffer.size()), &received, nullptr))
            return false;
        if (!received)
            return read == release.size && hash.matches(*digest);
        if (received > release.size - read || !hash.append(buffer.data(), received))
            return false;
        read += received;
    }
}

}  // namespace clipnest

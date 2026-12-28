#include "update_install.h"
#include "update_version.h"
#include "database_check.h"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <winver.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <memory>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace clipnest {
namespace {

namespace fs = std::filesystem;

constexpr wchar_t probeArgument[] = L"--copipop-check-database";
constexpr wchar_t applyArgument[] = L"--copipop-apply-update";
constexpr wchar_t cleanupArgument[] = L"--copipop-clean-update";
constexpr wchar_t rollbackArgument[] = L"--copipop-update-rolled-back";
constexpr std::wstring_view stagePrefix = L".copipop-update-";
constexpr wchar_t helperName[] = L"apply.exe";
constexpr wchar_t candidateName[] = L"download.exe";
constexpr wchar_t backupName[] = L"previous.exe";
using updates::maxUpdateBytes;

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() { if (valid()) CloseHandle(value_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    HANDLE get() const { return value_; }
    bool valid() const { return value_ && value_ != INVALID_HANDLE_VALUE; }

private:
    HANDLE value_;
};

class ProcessAttributes {
public:
    ~ProcessAttributes() { if (list_) DeleteProcThreadAttributeList(list_); }
    ProcessAttributes(const ProcessAttributes&) = delete;
    ProcessAttributes& operator=(const ProcessAttributes&) = delete;
    ProcessAttributes() = default;

    bool setHandleList(const HANDLE* handles, size_t count) {
        SIZE_T bytes = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
        if (!bytes) return false;
        storage_.resize(bytes);
        auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage_.data());
        if (!InitializeProcThreadAttributeList(list, 1, 0, &bytes)) return false;
        list_ = list;
        return UpdateProcThreadAttribute(list_, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
            const_cast<HANDLE*>(handles), count * sizeof(HANDLE), nullptr, nullptr) != FALSE;
    }

    LPPROC_THREAD_ATTRIBUTE_LIST get() const { return list_; }

private:
    std::vector<unsigned char> storage_;
    LPPROC_THREAD_ATTRIBUTE_LIST list_ = nullptr;
};

using Version = std::array<unsigned, 4>;

bool plainPath(const fs::path& path, bool directory = false) {
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
        ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0) == directory;
}

bool samePath(const fs::path& left, const fs::path& right) {
    std::error_code error;
    return fs::equivalent(left, right, error) && !error;
}

fs::path processImage(HANDLE process) {
    std::wstring buffer(32768, L'\0');
    auto size = static_cast<DWORD>(buffer.size());
    if (!QueryFullProcessImageNameW(process, 0, buffer.data(), &size) || !size) return {};
    buffer.resize(size);
    return fs::path(buffer);
}

std::optional<uint64_t> parseUnsigned(std::wstring_view text, uint64_t maximum) {
    if (text.empty()) return std::nullopt;
    uint64_t value = 0;
    for (const auto character : text) {
        if (character < L'0' || character > L'9') return std::nullopt;
        const auto digit = static_cast<unsigned>(character - L'0');
        if (digit > maximum || value > (maximum - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}
std::optional<Version> parseVersion(std::wstring_view text) {
    const auto release = updates::parseVersion(text);
    if (!release) return std::nullopt;
    return Version{(*release)[0], (*release)[1], (*release)[2], 0};
}


bool validDigest(std::wstring_view digest) {
    return digest.size() == 64 && std::all_of(digest.begin(), digest.end(), [](wchar_t character) {
        return (character >= L'0' && character <= L'9') || (character >= L'a' && character <= L'f') ||
            (character >= L'A' && character <= L'F');
    });
}

bool isWindowsX64Application(const fs::path& file) {
    if (!plainPath(file)) return false;
    std::ifstream input(file, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 nt{};
    if (!input.read(reinterpret_cast<char*>(&dos), sizeof(dos)) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(dos)) || dos.e_lfanew > 1024 * 1024) return false;
    input.seekg(dos.e_lfanew);
    return input.read(reinterpret_cast<char*>(&nt), sizeof(nt)) && nt.Signature == IMAGE_NT_SIGNATURE &&
        nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
        nt.FileHeader.SizeOfOptionalHeader >= sizeof(IMAGE_OPTIONAL_HEADER64) &&
        (nt.FileHeader.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) != 0 &&
        (nt.FileHeader.Characteristics & IMAGE_FILE_DLL) == 0 &&
        nt.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
        nt.OptionalHeader.Subsystem == IMAGE_SUBSYSTEM_WINDOWS_GUI;
}

std::optional<Version> copipopVersion(const fs::path& file) {
    if (!isWindowsX64Application(file)) return std::nullopt;
    DWORD ignored = 0;
    const auto bytes = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    if (!bytes || bytes > 128 * 1024) return std::nullopt;
    std::vector<unsigned char> info(bytes);
    if (!GetFileVersionInfoW(file.c_str(), 0, bytes, info.data())) return std::nullopt;
    void* resource = nullptr;
    UINT count = 0;
    if (!VerQueryValueW(info.data(), L"\\", &resource, &count) || count < sizeof(VS_FIXEDFILEINFO))
        return std::nullopt;
    const auto version = *static_cast<const VS_FIXEDFILEINFO*>(resource);
    if (version.dwSignature != VS_FFI_SIGNATURE ||
        !VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", &resource, &count)) return std::nullopt;
    const auto* ids = static_cast<const WORD*>(resource);
    for (size_t index = 0; index + 1 < count / sizeof(WORD); index += 2) {
        wchar_t field[64]{};
        swprintf_s(field, L"\\StringFileInfo\\%04x%04x\\ProductName", ids[index], ids[index + 1]);
        void* product = nullptr;
        UINT length = 0;
        if (VerQueryValueW(info.data(), field, &product, &length) && length == 8 &&
            std::wstring_view(static_cast<const wchar_t*>(product), length - 1) == L"CopiPop") {
            return Version{HIWORD(version.dwFileVersionMS), LOWORD(version.dwFileVersionMS),
                HIWORD(version.dwFileVersionLS), LOWORD(version.dwFileVersionLS)};
        }
    }
    return std::nullopt;
}

bool newBuildIsValid(const fs::path& original, const fs::path& candidate, const UpdateRelease& release) {
    const auto expected = parseVersion(release.version);
    if (!expected || !validDigest(release.sha256) || !verifyUpdateSignature(release) || !release.size || release.size > maxUpdateBytes)
        return false;
    const auto installed = copipopVersion(original);
    return installed && *expected > *installed && plainPath(candidate) && verifyUpdateFile(candidate, release) &&
        copipopVersion(candidate) == expected;
}

bool sameContents(const fs::path& left, const fs::path& right) {
    if (!plainPath(left) || !plainPath(right)) return false;
    std::error_code error;
    const auto size = fs::file_size(left, error);
    if (error || !size || size > maxUpdateBytes || fs::file_size(right, error) != size || error)
        return false;
    std::ifstream first(left, std::ios::binary), second(right, std::ios::binary);
    std::vector<char> a(16384), b(16384);
    for (auto remaining = size; remaining > 0;) {
        const auto length = static_cast<std::streamsize>((std::min)(remaining, uintmax_t(a.size())));
        if (!first.read(a.data(), length) || !second.read(b.data(), length) ||
            !std::equal(a.data(), a.data() + length, b.data())) return false;
        remaining -= static_cast<uintmax_t>(length);
    }
    return true;
}

fs::path createStage(const fs::path& directory) {
    GUID id{};
    wchar_t suffix[40]{};
    if (FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id, suffix, static_cast<int>(std::size(suffix))))
        return {};
    auto stage = directory / (std::wstring(stagePrefix) + suffix);
    return CreateDirectoryW(stage.c_str(), nullptr) ? stage : fs::path{};
}

bool validStage(const fs::path& helper, const fs::path& target) {
    if (!target.is_absolute() || !plainPath(helper) || helper.filename() != helperName) return false;
    const auto stage = helper.parent_path();
    const auto name = stage.filename().wstring();
    GUID id{};
    return name.size() == stagePrefix.size() + 38 && name.compare(0, stagePrefix.size(), stagePrefix) == 0 &&
        SUCCEEDED(IIDFromString(name.c_str() + stagePrefix.size(), &id)) &&
        plainPath(stage, true) && samePath(stage.parent_path(), target.parent_path());
}

bool removeStage(const fs::path& stage, bool includeHelper) {
    DeleteFileW((stage / candidateName).c_str());
    DeleteFileW((stage / backupName).c_str());
    if (includeHelper) DeleteFileW((stage / helperName).c_str());
    return RemoveDirectoryW(stage.c_str()) || GetLastError() == ERROR_PATH_NOT_FOUND;
}

Handle inheritCurrentProcess() {
    HANDLE inherited = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &inherited,
        SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)) return Handle();
    return Handle(inherited);
}

std::wstring handleText(HANDLE handle) {
    return std::to_wstring(reinterpret_cast<uintptr_t>(handle));
}

HANDLE parseHandle(std::wstring_view text) {
    const auto value = parseUnsigned(text, (std::numeric_limits<uintptr_t>::max)());
    return value && *value ? reinterpret_cast<HANDLE>(static_cast<uintptr_t>(*value)) : nullptr;
}

Handle startProcess(const fs::path& executable, const std::wstring& arguments,
    const HANDLE* handles, size_t handleCount) {
    auto command = L"\"" + executable.wstring() + L"\" " + arguments;
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    ProcessAttributes attributes;
    if (!attributes.setHandleList(handles, handleCount)) return Handle();
    startup.lpAttributeList = attributes.get();
    const auto directory = executable.parent_path();
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT, nullptr, directory.c_str(), &startup.StartupInfo, &child))
        return Handle();
    CloseHandle(child.hThread);
    return Handle(child.hProcess);
}

bool probeDatabase(const fs::path& candidate) {
    auto parent = inheritCurrentProcess();
    if (!parent.valid()) return false;
    const HANDLE inherited = parent.get();
    const auto command = std::wstring(probeArgument) + L" " + handleText(inherited);
    auto probe = startProcess(candidate,command,&inherited,1);
    DWORD code = 1;
    return probe.valid() && WaitForSingleObject(probe.get(),60000)==WAIT_OBJECT_0 &&
           GetExitCodeProcess(probe.get(),&code) && code==0;
}

enum class Startup { Ready, Failed, Unconfirmed };
HANDLE startupEvent = nullptr;

Startup restart(const fs::path& executable, bool rolledBack = false) {
    auto process = inheritCurrentProcess();
    SECURITY_ATTRIBUTES inheritance{sizeof(inheritance),nullptr,TRUE};
    Handle ready(CreateEventW(&inheritance,TRUE,FALSE,nullptr));
    if (!process.valid() || !ready.valid()) return Startup::Failed;
    const HANDLE inherited[]{process.get(),ready.get()};
    auto arguments = std::wstring(cleanupArgument) + L" " + handleText(process.get()) + L" " + handleText(ready.get());
    if (rolledBack) arguments += std::wstring(L" ") + rollbackArgument;
    auto launched = startProcess(executable,arguments,inherited,2);
    if (!launched.valid()) return Startup::Failed;

    // A living process or exit code zero alone doesn't mean initialization worked.
    const HANDLE signals[]{ready.get(),launched.get()};
    const auto result = WaitForMultipleObjects(2,signals,FALSE,60000);
    if (result==WAIT_OBJECT_0+1) return Startup::Failed;
    if (result!=WAIT_OBJECT_0) return Startup::Unconfirmed;
    if (rolledBack) return Startup::Ready;
    const auto exit = WaitForSingleObject(launched.get(),15000);
    if (exit==WAIT_TIMEOUT) return Startup::Ready;
    DWORD code = 1;
    if (exit!=WAIT_OBJECT_0 || !GetExitCodeProcess(launched.get(),&code)) return Startup::Unconfirmed;
    return code==0 ? Startup::Ready : Startup::Failed;
}

bool restored(const fs::path& executable, const fs::path& backup, const fs::path& helper) {
    if (sameContents(executable, helper)) return true;
    if (sameContents(backup, helper) &&
        MoveFileExW(backup.c_str(), executable.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        return true;
    return GetFileAttributesW(executable.c_str()) == INVALID_FILE_ATTRIBUTES &&
        CopyFileW(helper.c_str(), executable.c_str(), TRUE) != FALSE;
}

bool replaceExecutable(const fs::path& target, const fs::path& update, const fs::path& backup) {
    for (unsigned attempt = 0; attempt < 12; ++attempt) {
        if (ReplaceFileW(target.c_str(), update.c_str(), backup.c_str(), 0, nullptr, nullptr)) return true;
        const auto error = GetLastError();
        if (error != ERROR_SHARING_VIOLATION && error != ERROR_LOCK_VIOLATION && error != ERROR_ACCESS_DENIED &&
            error != ERROR_USER_MAPPED_FILE) return false;
        Sleep(150);
    }
    return false;
}

int apply(const Handle& original, const Handle& ready, const UpdateRelease& release) {
    const auto helper = processImage(GetCurrentProcess());
    const auto target = processImage(original.get());
    if (!validStage(helper, target) || !sameContents(target, helper)) return 1;
    const auto stage = helper.parent_path();
    const auto candidate = stage / candidateName;
    const auto backup = stage / backupName;
    if (!newBuildIsValid(target, candidate, release) || !SetEvent(ready.get())) return 1;
    if (WaitForSingleObject(original.get(), 30000) != WAIT_OBJECT_0) {
        removeStage(stage, false);
        MessageBoxW(nullptr, L"原有 CopiPop 还在运行。请重新点击「升级并重启」。",
            L"CopiPop", MB_OK | MB_ICONINFORMATION);
        return 1;
    }

    if (sameContents(target, helper) && newBuildIsValid(target, candidate, release) &&
        probeDatabase(candidate) && sameContents(target, helper) && newBuildIsValid(target,candidate,release) &&
        replaceExecutable(target,candidate,backup)) {
        const auto status = verifyUpdateFile(target,release) ? restart(target) : Startup::Failed;
        if (status==Startup::Ready) {
            removeStage(stage,false);
            return 0;
        }
        if (status==Startup::Unconfirmed) {
            // Don't terminate an unresponsive process or overwrite a possibly open database.
            const auto text = L"新版尚未确认启动。已保留旧版程序，请先退出新版，再从此处恢复程序文件：\n" +
                              backup.wstring();
            MessageBoxW(nullptr,text.c_str(),L"CopiPop",MB_OK|MB_ICONWARNING);
            return 2;
        }
    }

    if (restored(target, backup, helper) && restart(target, true)==Startup::Ready) {
        removeStage(stage, false);
    } else {
        const auto error = L"无法重新启动 CopiPop。可恢复的程序文件位于：\n" + stage.wstring();
        MessageBoxW(nullptr, error.c_str(), L"CopiPop", MB_OK | MB_ICONERROR);
    }
    return 1;
}

bool cleanPreviousStage(Handle helper) {
    if (!helper.valid()) return false;
    const auto path = processImage(helper.get());
    const auto current = processImage(GetCurrentProcess());
    if (!validStage(path, current)) return false;
    std::thread([helper = std::move(helper), stage = path.parent_path()] {
        DWORD code = 2;
        if (WaitForSingleObject(helper.get(), 120000) != WAIT_OBJECT_0 ||
            !GetExitCodeProcess(helper.get(),&code) || code>1) return;
        for (unsigned attempt = 0; attempt < 12 && !removeStage(stage, true); ++attempt) Sleep(150);
    }).detach();
    return true;
}

} // namespace

bool launchUpdateInstaller(const fs::path& downloadedFile, const UpdateRelease& release) {
    const auto target = processImage(GetCurrentProcess());
    if (target.empty() || !newBuildIsValid(target, downloadedFile, release)) return false;
    const auto stage = createStage(target.parent_path());
    if (stage.empty()) return false;
    const auto helper = stage / helperName;
    const auto candidate = stage / candidateName;
    if (!CopyFileW(target.c_str(), helper.c_str(), TRUE) ||
        !CopyFileW(downloadedFile.c_str(), candidate.c_str(), TRUE)) {
        removeStage(stage, true);
        return false;
    }
    auto original = inheritCurrentProcess();
    SECURITY_ATTRIBUTES inheritance{sizeof(inheritance), nullptr, TRUE};
    Handle ready(CreateEventW(&inheritance, TRUE, FALSE, nullptr));
    if (!original.valid() || !ready.valid()) {
        removeStage(stage, true);
        return false;
    }
    const auto arguments = std::wstring(applyArgument) + L" " + handleText(original.get()) + L" " +
        handleText(ready.get()) + L" " + release.version + L" " + release.sha256 + L" " +
        std::to_wstring(release.size) + L" " + release.signature;
    const HANDLE inherited[]{original.get(), ready.get()};
    const auto launched = startProcess(helper, arguments, inherited, std::size(inherited));
    if (launched.valid()) {
        const HANDLE waiting[]{ready.get(), launched.get()};
        if (WaitForMultipleObjects(static_cast<DWORD>(std::size(waiting)), waiting, FALSE, 5000) == WAIT_OBJECT_0) {
            DeleteFileW(downloadedFile.c_str());
            return true;
        }
        // Before readiness the helper cannot replace the executable while this process is still alive.
        if (WaitForSingleObject(launched.get(), 0) == WAIT_TIMEOUT) {
            TerminateProcess(launched.get(), 1);
            WaitForSingleObject(launched.get(), 2000);
        }
    }
    removeStage(stage, true);
    return false;
}

bool awaitingUpdateStartup() { return startupEvent != nullptr; }

void confirmUpdateStartup() {
    Handle event(std::exchange(startupEvent,nullptr));
    if (event.valid()) SetEvent(event.get());
}

std::optional<int> handleUpdateCommand() {
    int count = 0;
    const std::unique_ptr<LPWSTR, decltype(&LocalFree)> arguments(
        CommandLineToArgvW(GetCommandLineW(), &count), LocalFree);
    if (!arguments || count < 2) return std::nullopt;
    const auto argv = arguments.get();
    const std::wstring_view mode(argv[1]);
    if (mode == probeArgument) {
        if (count!=3) return 1;
        Handle helper(parseHandle(argv[2]));
        const auto candidate = processImage(GetCurrentProcess());
        const auto path = processImage(helper.get());
        if (!helper.valid() || candidate.filename()!=candidateName || candidate.parent_path()!=path.parent_path() ||
            !validStage(path,path.parent_path().parent_path()/L"CopiPop.exe")) return 1;
        return checkUpgradeDatabase(path.parent_path().parent_path()) ? 0 : 1;
    }
    if (mode == cleanupArgument) {
        const bool legacyRollback = count==4 && std::wstring_view(argv[3])==rollbackArgument;
        const bool rolledBack = legacyRollback || (count==5 && std::wstring_view(argv[4])==rollbackArgument);
        if (count!=3 && count!=4 && !rolledBack) return 1;
        if (!cleanPreviousStage(Handle(parseHandle(argv[2])))) return 1;
        if (count>=4 && !legacyRollback) {
            startupEvent = parseHandle(argv[3]);
            if (!startupEvent) return 1;
        }
        if (rolledBack) {
            // Keep the helper alive until this process has taken over stage cleanup.
            confirmUpdateStartup();
            MessageBoxW(nullptr, L"新版未通过数据检查或启动确认，已保留原有版本。", L"CopiPop",
                MB_OK | MB_ICONINFORMATION);
        }
        return std::nullopt;
    }
    if (mode != applyArgument) return std::nullopt;
    if (count != 8) return 1;
    const Handle original(parseHandle(argv[2]));
    const Handle ready(parseHandle(argv[3]));
    const auto size = parseUnsigned(argv[6], maxUpdateBytes);
    if (!original.valid() || !ready.valid() || !size || *size == 0) return 1;
    return apply(original, ready, UpdateRelease{argv[4], {}, argv[5], *size, argv[7]});
}

} // namespace clipnest

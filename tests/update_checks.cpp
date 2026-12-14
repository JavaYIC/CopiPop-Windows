#include "test_support.h"
// Compile the production parser directly to test its internal, non-exported helpers.
#include "../src/update_network.cpp"

namespace qa {
using namespace clipnest;

static void installTest(const fs::path& data, std::wstring_view scenario) {
    const auto dir = data / (L"install-" + std::wstring(scenario));
    CHECK(fs::create_directory(dir));
    const auto before = fs::absolute(L"build/fixture-1.exe");
    const auto after = fs::absolute(L"build/fixture-2.exe");
    const auto target = dir / L"test-app.exe";
    const auto candidate = dir / L"new.exe";
    writeFile(dir / L"fixture-only.txt", "synthetic update fixture");
    CHECK(fs::copy_file(before, target) && fs::copy_file(after, candidate));

    auto bytes = readFile(candidate);
    BCRYPT_ALG_HANDLE sha{};
    CHECK(BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0);
    Digest hash{};
    const auto result = BCryptHash(sha, nullptr, 0, reinterpret_cast<PUCHAR>(bytes.data()),
        static_cast<ULONG>(bytes.size()), hash.data(), static_cast<ULONG>(hash.size()));
    BCryptCloseAlgorithmProvider(sha, 0);
    CHECK(result >= 0);
    if (scenario == L"digest") hash[0] ^= 1;
    std::wstring command = L"\"" + target.wstring() + L"\" ";
    for (auto byte : hash) {
        constexpr wchar_t alphabet[] = L"0123456789abcdef";
        command += alphabet[byte >> 4];
        command += alphabet[byte & 15];
    }
    STARTUPINFOW startup{sizeof startup};
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(target.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr,
                         dir.c_str(), &startup, &process));
    CloseHandle(process.hThread);
    DWORD code = STILL_ACTIVE;
    CHECK(WaitForSingleObject(process.hProcess, 12000) == WAIT_OBJECT_0);
    CHECK(GetExitCodeProcess(process.hProcess, &code));
    CloseHandle(process.hProcess);
    if (scenario == L"digest") {
        CHECK(code == 13 && fs::exists(candidate) && readFile(before) == readFile(target));
    } else {
        CHECK(code == 0 && !fs::exists(candidate));
        const auto done = dir / L"result.txt";
        for (int i = 0; i < 400 && !fs::exists(done); ++i) Sleep(25);
        CHECK(fs::exists(done));
        CHECK(readFile(done) == (scenario == L"rollback" ? "restored" : "updated"));
        CHECK(readFile(target) == (scenario == L"rollback" ? readFile(before) : bytes));
    }
    for (const auto& entry : fs::directory_iterator(dir))
        CHECK(entry.path().filename().native().find(L".copipop-update-") != 0);
    CHECK(readFile(dir / L"fixture-only.txt") == "synthetic update fixture");
}

void updateTests(const fs::path& root, bool live) {
    const std::string digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
    const std::string header = R"({"draft":false,"prerelease":false,"tag_name":"v1.2.3","assets":[)";
    const std::string asset = R"({"name":"CopiPop.exe","state":"uploaded","size":3,)"
        R"("browser_download_url":"https://github.com/JavaYIC/CopiPop-Windows/releases/download/v1.2.3/CopiPop.exe",)"
        R"("digest":"sha256:)" + digest + "\"}";
    const auto good = header + asset + "]}";
    const auto parsed = parseLatestRelease(good, L"1.2.2");
    CHECK(parsed && parsed->version == L"1.2.3" && parsed->size == 3 && safeDownloadUrl(*parsed));
    CHECK(!parseLatestRelease(good, L"1.2.3") && !parseLatestRelease(good, L"2.0"));
    CHECK(!parseLatestRelease(header + asset + "," + asset + "]}", L"1.2.2"));
    CHECK(!parseLatestRelease({}, L"1.0") && !parseLatestRelease("not JSON", L"1.0"));
    CHECK(!parseLatestRelease(std::string(maxMetadataBytes + 1, ' '), L"1.0"));
    CHECK(!parseLatestRelease(std::string(1, static_cast<char>(0xff)), L"1.0"));
    const auto reject = [&](const std::string& key, const std::string& replacement) {
        auto invalid = good;
        invalid.replace(invalid.find(key), key.size(), replacement);
        CHECK(!parseLatestRelease(invalid, L"1.0.1"));
    };
    reject("draft\":false", "draft\":true");
    reject("prerelease\":false", "prerelease\":true");
    reject("uploaded", "pending");
    reject("sha256:", "hash:");
    reject(digest, "ff");
    reject("github.com", "example.org");
    reject("https://", "http://");
    reject("v1.2.3", "v1.0.2");
    reject("size\":3", "size\":-1");
    reject("size\":3", "size\":3.5");
    reject("size\":3", "size\":17000000");
    CHECK(!parseVersion(L"1.0b") && !parseVersion(L"01.2") && !parseVersion(L"1.2.3.4"));
    CHECK(!parseVersion(L"1.65536") && !parseVersion(L"1") && parseVersion(L"1.0.0"));
    CHECK(!httpsUrl(L"http://example.org/") && !httpsUrl(L"https://github.com/with space"));
    CHECK(githubAssetHost(L"release-assets.githubusercontent.com"));
    CHECK(!githubAssetHost(L"example.org") && !githubAssetHost(L"objects.githubusercontent.com.example.org"));
    const auto file = root / L"example.bin";
    CHECK(!verifyUpdateFile(file, *parsed));
    writeFile(file, "abc");
    CHECK(verifyUpdateFile(file, *parsed));
    writeFile(file, "ABC");
    CHECK(!verifyUpdateFile(file, *parsed));
    writeFile(file, "abcd");
    CHECK(!verifyUpdateFile(file, *parsed));
    auto release = *parsed;
    release.downloadUrl = L"https://example.org/CopiPop.exe";
    CHECK(!safeDownloadUrl(release) && downloadUpdate(release).empty());
    installTest(root, L"digest");
    installTest(root, L"success");
    installTest(root, L"rollback");
    if (!live) return;
    // Read only the public release and validate its attachment. Never execute it.
    auto remote = checkForUpdate(L"0.0.0");
    CHECK(remote && safeDownloadUrl(*remote));
    const auto download = downloadUpdate(*remote);
    CHECK(!download.empty() && verifyUpdateFile(download, *remote));
    CHECK(fs::equivalent(download.parent_path(), fs::temp_directory_path()) && fs::remove(download));
    std::wprintf(L"PASS public release v%ls, %llu bytes\n", remote->version.c_str(), remote->size);
}
}

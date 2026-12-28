#include "test_support.h"
#include "../src/database_check.h"
#include "../src/store.h"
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

    const auto db = dir/L"CopiPopData"/L"clipnest.sqlite3";
    if (scenario==L"database") {
        CHECK(fs::create_directory(db.parent_path()));
        writeFile(db,"synthetic incompatible database");
    }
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
        for (int i = 0; i < 1000 && !fs::exists(done); ++i) Sleep(25);
        CHECK(fs::exists(done));
        const bool success = scenario==L"success";
        CHECK(readFile(done) == (success ? "updated" : "restored"));
        CHECK(readFile(target) == (success ? bytes : readFile(before)));
        if (scenario==L"database") CHECK(readFile(db)=="synthetic incompatible database");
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
    auto signedAsset = *parsed;
    CHECK(!verifyUpdateSignature(signedAsset));
    signedAsset.signature = L"E7472BDE96DE2BA42AE655167EEE288A67B45C6F8FC4E359CB880903DCE93184AFB86E5F31B3A357FE10577351B03873EF9372BBA40C27CAD5E0DFA9053056FE";
    CHECK(verifyUpdateSignature(signedAsset));
    signedAsset.sha256[0] = L'0';
    CHECK(!verifyUpdateSignature(signedAsset));
    signedAsset.sha256 = parsed->sha256;
    signedAsset.signature[7] = signedAsset.signature[7]==L'1' ? L'2' : L'1';
    CHECK(!verifyUpdateSignature(signedAsset));
    signedAsset.signature.pop_back();
    CHECK(!verifyUpdateSignature(signedAsset));
    auto release = *parsed;
    release.downloadUrl = L"https://example.org/CopiPop.exe";
    CHECK(!safeDownloadUrl(release) && downloadUpdate(release).empty());
    const auto dbRoot = root/L"probe";
    const auto data = dbRoot/L"ClipNestData";
    const auto dbPath = data/L"clipnest.sqlite3";
    CHECK(checkUpgradeDatabase(dbRoot));
    CHECK(fs::create_directories(data) && !checkUpgradeDatabase(dbRoot));
    { Store store(data); CHECK(store.open()); }
    const auto before = readFile(dbPath);
    CHECK(checkUpgradeDatabase(dbRoot) && readFile(dbPath)==before);
    const auto change = [&](const char* sql) {
        sqlite3* database = nullptr;
        CHECK(sqlite3_open_v2(dbPath.u8string().c_str(), &database, SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
        CHECK(storage::execute(database,sql));
        CHECK(sqlite3_close(database)==SQLITE_OK);
    };
    change("PRAGMA user_version=9999");
    CHECK(!checkUpgradeDatabase(dbRoot));
    { Store future(data); CHECK(!future.open()); }
    change("PRAGMA user_version=0;INSERT INTO favorite_notes(clip_id) VALUES(9999)");
    CHECK(!checkUpgradeDatabase(dbRoot));
    change("DELETE FROM favorite_notes;ALTER TABLE favorite_names RENAME COLUMN filename TO incompatible");
    CHECK(!checkUpgradeDatabase(dbRoot));
    installTest(root, L"database");
    installTest(root, L"no-confirm");
    installTest(root, L"delayed");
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

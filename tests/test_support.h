#pragma once

#include <windows.h>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace qa {
inline int checks = 0;

inline void verify(bool result, const char* expression, const char* file, int line) {
    if (!result) {
        std::fprintf(stderr, "FAIL %s(%d) %s\n", file, line, expression);
        throw std::runtime_error("regression test failed");
    }
    ++checks;
}

#define CHECK(expr) ::qa::verify(!!(expr), #expr, __FILE__, __LINE__)

namespace fs = std::filesystem;

inline void writeFile(const fs::path& path, const std::string& bytes) {
    std::ofstream out(path, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out.write(bytes.data(), bytes.size());
    out.close();
}

inline std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    CHECK(in.good());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

class TempDir {
public:
    const fs::path root = fs::temp_directory_path() / (L"CopiPop-test-" +
        std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64()));
    TempDir() { CHECK(fs::create_directory(root)); }
    ~TempDir() {
        // The newly created test directory contains only synthetic data. Keep failures for inspection.
        if (!std::uncaught_exceptions() && fs::equivalent(root.parent_path(), fs::temp_directory_path())) {
            std::error_code error;
            fs::remove_all(root, error);
            if (error) std::fprintf(stderr, "Could not clean up a temporary test directory.\n");
        }
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

void storageTests(const fs::path& root);
void clipboardTests();
extern bool clipboardBusy;
extern DWORD sequence;
void seedClipboard(std::wstring_view text);
std::wstring copiedText();
void resetClipboard();
void updateTests(const fs::path& root, bool live);
void uiTests(const fs::path& root, const fs::path& snapshots);
}

#pragma once

#include "model.h"
#include <windows.h>
#include <algorithm>
#include <ctime>
#include <string_view>

namespace clipnest {

struct PrivacyPolicy {
    bool recording = true, detect = true, hide = true;
    int minutes = 5, days = 0;
    int64_t pausedUntil = 0;
    std::wstring excluded; // Validated executable basenames, one per line.

    bool active(int64_t now = std::time(nullptr)) const { return recording && pausedUntil <= now; }

    bool blocks(std::wstring_view source) const {
        if (excluded.empty()) return false;
        if (source.empty()) return true; // With exclusions, don't guess an unidentified owner.
        for (size_t start = 0; start < excluded.size();) {
            const auto end = excluded.find(L'\n', start);
            const auto name = std::wstring_view(excluded).substr(start, end - start);
            if (name.size() == source.size() && !_wcsnicmp(name.data(), source.data(), name.size())) return true;
            if (end == excluded.npos) break;
            start = end + 1;
        }
        return false;
    }

    bool valid() const {
        return (minutes == 0 || minutes == 1 || minutes == 5 || minutes == 15 || minutes == 30) &&
            (days == 0 || days == 1 || days == 7 || days == 30 || days == 90) && pausedUntil >= 0 &&
            excluded.size() <= 4096 && excluded.find(L'\0') == excluded.npos;
    }
};

inline bool parseExclusions(std::wstring_view input, std::wstring& result) {
    PrivacyPolicy next;
    for (size_t start = 0; start < input.size();) {
        const auto end = input.find_first_of(L",;\r\n，；", start);
        auto name = input.substr(start, end - start);
        const auto left = name.find_first_not_of(L" \t");
        if (left != name.npos) {
            name = name.substr(left, name.find_last_not_of(L" \t") - left + 1);
            if (name.size() <= 4 || name.size() > 255 || _wcsnicmp(name.data()+name.size()-4,L".exe",4) ||
                name.find_first_of(L"\\/:*?\"<>|\t") != name.npos) return false;
            if (!next.blocks(name)) {
                if (!next.excluded.empty()) next.excluded += L'\n';
                next.excluded += name;
            }
        }
        if (end == input.npos) break;
        start = end + 1;
    }
    if (!next.valid()) return false;
    result = std::move(next.excluded);
    return true;
}

// Narrow signals only. No network, dictionary lookups or logging. Scan in
// overlapping blocks to bound temporary allocations even on a 32 MiB paste.
inline bool sensitiveText(std::wstring_view text) {
    const auto first = text.find_first_not_of(L" \t\r\n");
    if (first == text.npos) return false;
    text = text.substr(first, text.find_last_not_of(L" \t\r\n") - first + 1);
    if (text.size() == 6 && text.find_first_not_of(L"0123456789") == text.npos) return true;
    for (size_t i = 0; i < text.size(); i += 4096) {
        std::wstring s(text.substr(i, 4096 + 128));
        CharLowerBuffW(s.data(), static_cast<DWORD>(s.size()));
        for (auto marker : {L"-----begin private key", L"-----begin rsa private key", L"-----begin openssh private key",
                L"-----begin ec private key", L"-----begin encrypted private key", L"authorization: bearer ",
                L"authorization: basic ", L"验证码", L"动态口令", L"一次性密码", L"verification code", L"one-time code"})
            if (s.find(marker) != s.npos) return true;
        for (const std::wstring_view prefix : {L"sk-",L"ghp_",L"gho_",L"ghu_",L"ghs_",L"ghr_",L"github_pat_",
                L"akia", L"asia", L"xoxb-", L"xoxp-", L"bearer ", L"eyj", L"glpat-", L"sk_live_"}) {
            for (auto at = s.find(prefix); at != s.npos; at = s.find(prefix,at+1)) {
                if (at && iswalnum(s[at-1])) continue;
                const auto start = at + prefix.size();
                size_t count = 0;
                while (start+count < s.size() && count < 12 &&
                       (iswalnum(s[start+count]) || s[start+count] == L'_' || s[start+count] == L'-')) ++count;
                if (count >= 12) return true;
            }
        }
        for (const std::wstring_view key : {L"password",L"passwd",L"pwd",L"密码",L"api_key",L"api-key",L"apikey",
                L"access_token",L"auth_token",L"refresh_token",L"token",L"client_secret",L"secret",L"otp",L"pin"}) {
            for (auto at = s.find(key); at != s.npos; at = s.find(key,at+1)) {
                const auto split = s.find_first_not_of(L" \t\"'", at + key.size());
                if (split != s.npos && (s[split] == L':' || s[split] == L'=' || s[split] == L'：') &&
                    s.find_first_not_of(L" \t\"'\r\n", split+1) != s.npos) return true;
            }
        }
    }
    return false;
}

} // namespace clipnest

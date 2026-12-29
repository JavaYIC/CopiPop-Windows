#pragma once

#include "model.h"
#include <windows.h>
#include <string_view>
#include <unordered_map>

namespace clipnest {

struct TextHit {
    size_t start = 0, length = 0;
};

inline std::wstring fold(std::wstring_view value) {
    std::wstring result(value);
    if (!result.empty()) CharLowerBuffW(result.data(), static_cast<DWORD>(result.size()));
    return result;
}

inline std::wstring sourceName(const std::wstring& source) {
    const auto key = fold(source);
    if (key == L"msedge.exe") return L"Microsoft Edge";
    if (key == L"chrome.exe") return L"Google Chrome";
    if (key == L"notepad.exe") return L"记事本";
    if (key == L"explorer.exe") return L"文件资源管理器";
    if (key == L"code.exe") return L"VS Code";
    if (key == L"winword.exe") return L"Word";
    if (key == L"powerpnt.exe") return L"PowerPoint";
    return key.size() > 4 && key.compare(key.size() - 4, 4, L".exe") == 0
        ? source.substr(0, source.size() - 4) : source;
}

// A normalized search index exists only for an active, case-insensitive
// query. It is invalidated by any Store refresh. Limit additional text to
// 8 MiB and reuse one scratch buffer for entries beyond the budget.
class ClipSearch {
public:
    explicit ClipSearch(bool cache = true) : cacheEnabled_(cache) {}
    void begin(const std::wstring& foldedQuery, uint64_t revision) {
        terms_.clear();
        auto upper = foldedQuery;
        if (!upper.empty()) CharUpperBuffW(upper.data(), static_cast<DWORD>(upper.size()));
        caseSensitive_ = upper == foldedQuery;
        if (revision_ != revision || foldedQuery.empty()) {
            cache_.clear();
            scratch_.clear();
            cachedChars_ = 0;
            revision_ = revision;
        }
        for (auto start = foldedQuery.find_first_not_of(L" \t"); start != foldedQuery.npos;) {
            const auto end = foldedQuery.find_first_of(L" \t", start);
            terms_.push_back(foldedQuery.substr(start, end - start));
            start = end == foldedQuery.npos ? end : foldedQuery.find_first_not_of(L" \t", end);
        }
    }

    const std::vector<std::wstring>& terms() const { return terms_; }

    void forget(uint64_t id) {
        const auto it = cache_.find(id);
        if (it == cache_.end()) return;
        cachedChars_ -= it->second.size();
        cache_.erase(it);
    }

    bool matches(const Clip& clip) {
        if (terms_.empty()) return true;
        if (caseSensitive_) {
            // Chinese characters and digits need no case conversion or joined copy.
            for (const auto& term : terms_) {
                if (clip.title.find(term) == term.npos && clip.group.find(term) == term.npos &&
                    clip.tags.find(term) == term.npos && clip.keyword.find(term) == term.npos &&
                    clip.source.find(term) == term.npos && clip.text.find(term) == term.npos &&
                    sourceName(clip.source).find(term) == term.npos) return false;
            }
            return true;
        }
        const auto& value = normalized(clip);
        for (const auto& term : terms_) if (value.find(term) == value.npos) return false;
        return true;
    }

private:
    const std::wstring& normalized(const Clip& c) {
        const auto hit = cache_.find(c.id);
        if (hit != cache_.end()) return hit->second;
        const auto source = sourceName(c.source);
        scratch_.clear();
        scratch_.reserve(c.title.size() + c.text.size() + c.source.size() + source.size() +
                         c.group.size() + c.tags.size() + c.keyword.size() + 6);
        scratch_.append(c.title).append(L"\n").append(c.text).append(L"\n").append(c.source).append(L"\n")
            .append(source).append(L"\n").append(c.group).append(L"\n").append(c.tags).append(L"\n").append(c.keyword);
        CharLowerBuffW(scratch_.data(), static_cast<DWORD>(scratch_.size()));
        if (!cacheEnabled_ || cachedChars_ + scratch_.size() > 4 * 1024 * 1024) return scratch_;
        cachedChars_ += scratch_.size();
        return cache_.emplace(c.id, scratch_).first->second;
    }

    uint64_t revision_ = 0;
    size_t cachedChars_ = 0;
    bool cacheEnabled_, caseSensitive_ = true;
    std::vector<std::wstring> terms_;
    std::unordered_map<uint64_t, std::wstring> cache_;
    std::wstring scratch_;
};

} // namespace clipnest

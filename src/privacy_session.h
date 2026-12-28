#pragma once

#include "clipboard.h"
#include <deque>
#include <mutex>

namespace clipnest {

// Only a neutral descriptor crosses into the history list. Payloads in this
// container cannot be serialized, bound to a slot or exported as favorites.
class PrivacySession {
    struct Entry {
        Clip label;
        Payload payload;
        ULONGLONG received, expires;
        size_t bytes;
    };
    mutable std::mutex mutex_;
    PrivacyPolicy policy_;
    std::deque<Entry> items_;
    size_t bytes_ = 0;
    uint64_t next_ = uint64_t{1} << 63;

    void remove(size_t i) {
        auto& item = items_[i];
        bytes_ -= item.bytes;
        for (auto& part : item.payload) SecureZeroMemory(part.bytes.data(), part.bytes.size());
        items_.erase(items_.begin() + i);
    }

public:
    enum class Decision { Save, Skip, Temporary };
    ~PrivacySession() { clear(); }
    static bool temporary(uint64_t id) { return (id >> 63) != 0; }
    PrivacyPolicy policy() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return policy_;
    }
    void configure(const PrivacyPolicy& value) {
        std::lock_guard<std::mutex> lock(mutex_);
        policy_ = value;
        for (auto& item : items_)
            item.expires = (std::min)(item.expires, item.received + 60000ULL * policy_.minutes);
    }

    static bool sensitive(const Payload& data) {
        if (sensitiveText(plainText(data))) return true;
        // Also check literal credential markers in rich-only clips and in
        // link targets absent from the plain-text representation.
        for (const auto& part : data) {
            if (part.format != Format::Html && part.format != Format::Rtf) continue;
            for (size_t i = 0; i < part.bytes.size(); i += 4096) {
                const auto n = (std::min)(size_t{4224}, part.bytes.size() - i);
                std::wstring chunk;
                chunk.reserve(n);
                for (size_t j = 0; j < n; ++j) chunk.push_back(part.bytes[i+j]);
                if (sensitiveText(chunk)) return true;
            }
        }
        return false;
    }

    Decision route(const Clip& clip, Payload& data, ULONGLONG now = GetTickCount64()) {
        const auto settings = policy();
        if (!settings.active() || settings.blocks(clip.source)) return Decision::Skip;
        if (!settings.detect || !sensitive(data)) return Decision::Save;
        constexpr size_t budget = 8 * 1024 * 1024;
        if (!settings.minutes) return Decision::Skip;
        size_t bytes = 0;
        for (const auto& part : data) bytes += part.bytes.size();
        if (bytes > budget) return Decision::Skip;
        std::lock_guard<std::mutex> lock(mutex_);
        if (!policy_.active() || policy_.blocks(clip.source) || !policy_.minutes) return Decision::Skip;
        while (items_.size() >= 10 || bytes_ + bytes > budget) remove(items_.size()-1);
        Clip label;
        label.id = next_++;
        label.copied = clip.copied;
        label.title = L"敏感内容 · 仅临时保留";
        label.text = L"此条仅保存在内存中，可直接复制或粘贴。";
        label.source = clip.source;
        restrictClipboard(data);
        items_.push_front({std::move(label),std::move(data),now,now + 60000ULL * policy_.minutes,bytes});
        bytes_ += bytes;
        return Decision::Temporary;
    }
    std::vector<Clip> labels(ULONGLONG now = GetTickCount64()) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<Clip> result;
        for (const auto& item : items_) if (now < item.expires) result.push_back(item.label);
        return result;
    }
    bool load(uint64_t id, Payload& result, ULONGLONG now = GetTickCount64()) const {
        std::lock_guard<std::mutex> lock(mutex_);
        result.clear();
        for (const auto& item : items_) if (id == item.label.id && now < item.expires) {
            result = item.payload;
            return true;
        }
        return false;
    }
    bool expire(ULONGLONG now = GetTickCount64()) {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto before = items_.size();
        for (size_t i = items_.size(); i; --i) if (items_[i-1].expires <= now) remove(i-1);
        return items_.size() != before;
    }
    void clear(uint64_t id = 0) {
        std::lock_guard<std::mutex> lock(mutex_);
        for (size_t i = items_.size(); i; --i) if (!id || items_[i-1].label.id == id) remove(i-1);
    }
};

} // namespace clipnest

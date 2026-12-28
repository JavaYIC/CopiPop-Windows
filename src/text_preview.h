#pragma once

#include "clipboard.h"
#include "latest_job.h"
#include "search.h"
#include "store.h"
#include <algorithm>
#include <memory>
#include <vector>

namespace clipnest {

// Store counts for other pages, offsets only for the page being displayed.
// Searching a multi-megabyte note for one common character must not allocate
// a separate object for every occurrence in the document.
class TextPages {
    struct Page {
        size_t start = 0, length = 0, before = 0, count = 0;
    };
    std::vector<Page> pages_;
    std::vector<TextHit> hits_;
    size_t total_ = 0, page_ = 0, hit_ = 0;

    static std::vector<TextHit> locate(std::wstring_view text, const std::vector<std::wstring>& terms) {
        std::vector<TextHit> out;
        if (terms.empty() || text.empty()) return out;
        const auto source = fold(text);
        std::vector<uint16_t> lengths(source.size());
        for (const auto& term : terms) {
            if (term.empty()) continue;
            for (auto at = source.find(term); at != source.npos; at = source.find(term, at + 1)) {
                if (term.size() > lengths[at]) lengths[at] = static_cast<uint16_t>(term.size());
            }
        }
        // Resolve overlaps left to right. A longer term at the same position wins.
        for (size_t at = 0; at < source.size();) {
            const auto n = lengths[at];
            if (n) out.push_back({at, n});
            at += n ? n : 1;
        }
        return out;
    }

    void select(std::wstring_view text, const std::vector<std::wstring>& terms, size_t page, size_t hit) {
        if (page_ != page) {
            page_ = page;
            hits_ = locate(slice(text), terms);
        }
        hit_ = hit;
    }

public:
    static constexpr size_t pageSize = 65536;
    template<class Cancelled>
    void build(std::wstring_view text, const std::vector<std::wstring>& terms, Cancelled cancelled) {
        *this = {};
        size_t overlap = 0;
        for (const auto& term : terms) overlap = (std::max)(overlap, term.size());
        // Search has an input limit of 256. Never split a hit at a page edge.
        for (size_t start = 0; start < text.size();) {
            if (cancelled()) return;
            size_t length = (std::min)(pageSize, text.size() - start);
            if (start + length < text.size() &&
                (IS_HIGH_SURROGATE(text[start + length - 1]) ||
                (text[start + length - 1] == L'\r' && text[start + length] == L'\n'))) --length;
            auto found = locate(text.substr(start, length + overlap), terms);
            size_t count = 0;
            for (const auto& hit : found) {
                if (hit.start >= length) break;
                if (hit.start + hit.length > length) { length = hit.start; break; }
                ++count;
            }
            if (!length) return;
            if (!total_ && count) {
                page_ = pages_.size();
                found.resize(count);
                hits_ = std::move(found);
            }
            pages_.push_back({start, length, total_, count});
            total_ += count;
            start += length;
        }
    }

    bool step(std::wstring_view text, const std::vector<std::wstring>& terms, int delta, bool byPage) {
        if (pages_.empty()) return false;
        const auto adjacent = [&](size_t at) {
            return delta > 0 ? (at + 1) % pages_.size() : (at + pages_.size() - 1) % pages_.size();
        };
        if (byPage) {
            if (pages_.size() < 2) return false;
            select(text, terms, adjacent(page_), 0);
        } else if (!total_) return false;
        else if (delta > 0 && hit_ + 1 < hits_.size()) ++hit_;
        else if (delta < 0 && hit_ > 0) --hit_;
        else {
            auto at = adjacent(page_);
            while (!pages_[at].count) at = adjacent(at);
            select(text, terms, at, delta > 0 ? 0 : pages_[at].count - 1);
        }
        return true;
    }

    std::wstring_view slice(std::wstring_view text) const {
        if (pages_.empty()) return text;
        const auto& page = pages_[page_];
        return text.substr(page.start, page.length);
    }
    size_t count() const { return pages_.size(); }
    size_t page() const { return page_; }
    size_t total() const { return total_; }
    size_t ordinal() const { return hits_.empty() ? 0 : pages_[page_].before + hit_ + 1; }
    const std::vector<TextHit>& hits() const { return hits_; }
    TextHit active() const { return hit_ < hits_.size() ? hits_[hit_] : TextHit{}; }
};

// Read full text only for the selected row. A new row, version or query
// invalidates any result still in flight, including messages already posted.
class TextPreview {
    using Body = std::shared_ptr<const std::wstring>;
    struct Result {
        Body body;
        TextPages pages;
        bool sensitive = false;
    };
    LatestJob<Result> reader_;
    uint64_t id_ = 0, revision_ = 0;
    std::vector<std::wstring> terms_;
    Result result_;
    bool pending_ = false, failed_ = false, changed_ = false;

public:
    void clear() {
        if (!id_) return;
        if (pending_) reader_.cancel();
        result_ = {};
        id_ = revision_ = 0;
        terms_.clear();
        pending_ = failed_ = false;
        changed_ = true;
    }

    void prepare(HWND window, UINT message, const Store& store, const Clip& clip, bool possibleTail,
                 const std::vector<std::wstring>& terms) {
        if (id_ == clip.id && revision_ == clip.revision && terms_ == terms) return;
        Body cached = id_ == clip.id && revision_ == clip.revision ? result_.body : nullptr;
        const bool cachedSensitive = cached && result_.sensitive;
        clear();
        id_ = clip.id;
        revision_ = clip.revision;
        terms_ = terms;
        changed_ = true;
        if (!possibleTail) {
            if (terms.empty()) return;
            result_.body = cached ? cached : std::make_shared<const std::wstring>(clip.text);
            result_.pages.build(*result_.body, terms, [] { return false; });
            return;
        }
        pending_ = reader_.start(window, message, [folder = store.folder(), id = id_, cached, cachedSensitive, terms]
                                 (const LatestJob<Result>::Ticket& ticket) {
            Result result;
            result.body = cached;
            if (!cached) {
                Store reader(folder);
                if (!reader.openReadOnly()) return result;
                Payload payload;
                for (int attempt = 0; attempt < 3 && !ticket.cancelled(); ++attempt) {
                    const auto read = reader.readPayload(id, payload);
                    if (read == PayloadRead::Busy) continue;
                    if (read == PayloadRead::Loaded && !ticket.cancelled())
                        result.body = std::make_shared<const std::wstring>(plainText(payload));
                    break;
                }
            }
            if (result.body && !ticket.cancelled())
                result.sensitive = cached ? cachedSensitive : sensitiveText(*result.body);
            if (result.body && !ticket.cancelled())
                result.pages.build(*result.body, terms, [&] { return ticket.cancelled(); });
            return result;
        });
        failed_ = !pending_;
    }

    bool collect() {
        auto result = reader_.take();
        if (!result) return false;
        pending_ = false;
        failed_ = !result->body;
        result_ = std::move(*result);
        changed_ = true;
        return true;
    }
    bool step(int delta, bool byPage) {
        return result_.body && result_.pages.step(*result_.body, terms_, delta, byPage);
    }
    bool changed() { return std::exchange(changed_, false); }
    bool pending() const { return pending_; }
    bool sensitive() const { return result_.sensitive; }
    bool failed() const { return failed_; }
    const TextPages& pages() const { return result_.pages; }
    std::wstring_view visible(const Clip& fallback) const {
        return result_.body ? result_.pages.slice(*result_.body) : std::wstring_view(fallback.text);
    }
    void stop() { reader_.stop(); }
};

} // namespace clipnest

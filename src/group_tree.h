#pragma once

#include "model.h"
#include <windows.h>
#include <commctrl.h>
#include <filesystem>
#include <map>
#include <set>

namespace clipnest {

// The first two rows are views. All other keys are relative folder paths.
class GroupTree {
public:
    static constexpr wchar_t rootOnly[] = L":root";
    struct Row {
        std::wstring key, label;
        HTREEITEM handle;
        int count = 0;
    };
    HWND window = nullptr;
    bool rebuilding = false;

    const Row* row(HTREEITEM handle) const {
        TVITEMW item{};
        item.mask = TVIF_PARAM;
        item.hItem = handle;
        if (!handle || !TreeView_GetItem(window, &item) || static_cast<size_t>(item.lParam) >= rows_.size())
            return nullptr;
        return &rows_[item.lParam];
    }

    HTREEITEM hit(POINT pt) const {
        TVHITTESTINFO info{};
        info.pt = pt;
        return TreeView_HitTest(window, &info);
    }

    void refresh(const std::vector<std::wstring>& groups, const std::vector<Clip>& clips, const std::wstring& key) {
        if (!window || rebuilding) return;
        rebuilding = true;
        if (rows_.empty() || groups != paths_) {
            std::set<std::wstring> folded;
            for (const auto& r : rows_) {
                if (TreeView_GetChild(window, r.handle) &&
                    !(TreeView_GetItemState(window, r.handle, TVIS_EXPANDED) & TVIS_EXPANDED))
                    folded.insert(r.key);
            }
            SendMessageW(window, WM_SETREDRAW, FALSE, 0);
            TreeView_DeleteAllItems(window);
            rows_.clear();
            index_.clear();
            paths_ = groups;
            add(L"", L"全部收藏", TVI_ROOT);
            add(rootOnly, L"未分组", TVI_ROOT);
            for (const auto& path : paths_) {
                const std::filesystem::path part(path);
                const auto parent = part.parent_path().wstring();
                const auto it = index_.find(parent);
                const auto handle = it != index_.end() && !parent.empty() ? rows_[it->second].handle : TVI_ROOT;
                add(path, part.filename().wstring(), handle);
            }
            for (const auto& r : rows_)
                if (!folded.count(r.key) && TreeView_GetChild(window, r.handle))
                    TreeView_Expand(window, r.handle, TVE_EXPAND);
            SendMessageW(window, WM_SETREDRAW, TRUE, 0);
        }
        for (auto& r : rows_) r.count = 0;
        for (const auto& clip : clips) {
            if (!clip.pinned) continue;
            ++rows_[0].count;
            auto i = index_.find(clip.group.empty() ? rootOnly : clip.group);
            if (i != index_.end()) ++rows_[i->second].count;
        }
        const auto it = index_.find(key);
        const auto target = rows_[it == index_.end() ? 0 : it->second].handle;
        if (TreeView_GetSelection(window) != target) {
            TreeView_SelectItem(window, target);
            TreeView_EnsureVisible(window, target);
        }
        rebuilding = false;
        InvalidateRect(window, nullptr, FALSE);
    }

private:
    void add(const std::wstring& key, std::wstring label, HTREEITEM parent) {
        TVINSERTSTRUCTW node{};
        node.hParent = parent;
        node.hInsertAfter = TVI_LAST;
        node.item.mask = TVIF_TEXT | TVIF_PARAM;
        node.item.pszText = label.data();
        node.item.lParam = static_cast<LPARAM>(rows_.size());
        const auto handle = TreeView_InsertItem(window, &node);
        index_[key] = rows_.size();
        rows_.push_back({key, std::move(label), handle});
    }
    std::vector<Row> rows_;
    std::vector<std::wstring> paths_;
    std::map<std::wstring, size_t> index_;
};

} // namespace clipnest

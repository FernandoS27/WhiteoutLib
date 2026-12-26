// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file entry_path.h
/// @brief The paths of a root's entries, with a folder's text held once for all
///        its files.
///
/// Internal header — not part of the public include path.
#pragma once

#include <whiteout/common_types.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace whiteout::storages::casc {

/// Text that stays where it is put, so that a path can point at it: blocks that
/// never move, whichever pool holds them.
class TextPool {
public:
    TextPool() = default;
    TextPool(TextPool&& other) noexcept {
        swap(other);
    }
    TextPool& operator=(TextPool&& other) noexcept {
        TextPool taken(std::move(other));
        swap(taken);
        return *this;
    }

    /// A copy of @p text that lives as long as the pool; @ref at reads it.
    const char* add(std::string_view text) {
        size_t const need = sizeof(u32) + text.size();
        if (need > m_left)
            grow(need);
        char* const out = m_next;
        u32 const size = static_cast<u32>(text.size());
        std::memcpy(out, &size, sizeof(size));
        std::copy(text.begin(), text.end(), out + sizeof(size));
        m_next += need;
        m_left -= need;
        return out;
    }

    /// The text @ref add put at @p text; empty for nullptr.
    static std::string_view at(const char* text) {
        if (text == nullptr)
            return {};
        u32 size = 0;
        std::memcpy(&size, text, sizeof(size));
        return {text + sizeof(size), size};
    }

    /// Take over @p other's text. What points at it still does.
    void absorb(TextPool&& other) {
        m_blocks.insert(m_blocks.end(), std::make_move_iterator(other.m_blocks.begin()),
                        std::make_move_iterator(other.m_blocks.end()));
        m_size += other.m_size;
        other = TextPool();
    }

    /// Bytes allocated.
    size_t size() const {
        return m_size;
    }

private:
    /// Half of what is there already, so that a small pool stays small and a
    /// large one asks seldom.
    void grow(size_t need) {
        size_t const block =
            std::max(need, std::clamp(m_size / 2, size_t(1) << 10, size_t(1) << 18));
        m_blocks.push_back(std::make_unique_for_overwrite<char[]>(block));
        m_next = m_blocks.back().get();
        m_left = block;
        m_size += block;
    }

    void swap(TextPool& other) noexcept {
        std::swap(m_blocks, other.m_blocks);
        std::swap(m_next, other.m_next);
        std::swap(m_left, other.m_left);
        std::swap(m_size, other.m_size);
    }

    std::vector<std::unique_ptr<char[]>> m_blocks;
    char* m_next = nullptr; ///< Where the last block's free part begins.
    size_t m_left = 0;      ///< How much of it is free.
    size_t m_size = 0;
};

/// An entry's path: its folder, up to and with the separator, and its name,
/// each a text in the root's TextPool. Whole paths are most of what a manifest
/// of a million files weighs, and most of a path is its folder.
class EntryPath {
public:
    EntryPath() = default;
    /// Both from TextPool::add, or nullptr for no text.
    EntryPath(const char* folder, const char* name) : m_folder(folder), m_name(name) {}

    bool empty() const {
        return m_folder == nullptr && m_name == nullptr;
    }
    std::string_view folder() const {
        return TextPool::at(m_folder);
    }
    std::string_view name() const {
        return TextPool::at(m_name);
    }

    /// Write the whole path into @p out, which keeps its capacity.
    std::string_view into(std::string& out) const {
        out.assign(folder());
        out.append(name());
        return out;
    }
    std::string str() const {
        std::string out;
        into(out);
        return out;
    }

    friend bool operator==(const EntryPath& path, std::string_view whole) {
        std::string_view const folder = path.folder();
        return whole.size() == folder.size() + path.name().size() && whole.starts_with(folder) &&
               whole.ends_with(path.name());
    }

    friend bool operator==(const EntryPath& a, const EntryPath& b) {
        return a == std::string_view(b.str());
    }

private:
    const char* m_folder = nullptr;
    const char* m_name = nullptr;
};

/// Puts paths into a pool, each folder's text once.
class PathWriter {
public:
    explicit PathWriter(TextPool& pool) : m_pool(&pool) {}

    EntryPath add(std::string_view path) {
        size_t const separator = path.find_last_of("\\/:");
        size_t const name = separator == std::string_view::npos ? 0 : separator + 1;
        return {folder(path.substr(0, name)),
                name < path.size() ? m_pool->add(path.substr(name)) : nullptr};
    }

private:
    const char* folder(std::string_view text) {
        if (text.empty())
            return nullptr;
        // A manifest lists a folder's files one after another.
        if (text == m_last.first)
            return m_last.second;
        auto it = m_folders.find(text);
        if (it == m_folders.end()) {
            const char* const at = m_pool->add(text);
            it = m_folders.emplace(TextPool::at(at), at).first;
        }
        m_last = *it;
        return m_last.second;
    }

    TextPool* m_pool;
    std::unordered_map<std::string_view, const char*> m_folders;
    std::pair<std::string_view, const char*> m_last{};
};

} // namespace whiteout::storages::casc

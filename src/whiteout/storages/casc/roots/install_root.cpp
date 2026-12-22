// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "../../common/hex.h"
#include "../../common/jenkins.h"
#include "../manifest_layout.h"
#include "common/root_build_utils.h"
#include "install_root.h"

#include <cstring>

namespace whiteout::storages::casc {

using storages::common::jenkinsHash;

// ── Parser ──────────────────────────────────────────────────────────────────

std::unique_ptr<InstallRoot> InstallRoot::parse(std::span<const u8> data,
                                                interfaces::WorkerPool* /*pool*/) {
    // Any version is accepted, and bytes after the last file are ignored.
    auto layout = parseInstallLayout(data);
    if (!layout) {
        return nullptr;
    }

    // Upper bound sanity.
    if (layout->files.empty() || layout->files.size() > 10'000'000) {
        return nullptr;
    }

    auto root = std::make_unique<InstallRoot>();

    // Tags are informational; which files each covers does not matter for file access.
    for (auto& tag : layout->tags.tags) {
        root->m_tags.push_back({std::move(tag.name), static_cast<i16>(tag.type)});
    }

    root->m_entries.reserve(layout->files.size());
    PathWriter paths(root->m_text);
    for (const auto& file : layout->files) {
        RootEntry entry{};

        // CKey: first 16 bytes of the hash (even if hashSize > 16).
        std::memcpy(entry.cKey.data(), file.hash, entry.cKey.size());
        entry.fileSize = file.size;
        entry.path = paths.add(file.name);
        entry.fileDataId = kInvalidFileDataId;
        entry.localeFlags = 0xFFFFFFFF; // All locales.
        entry.contentFlags = 0;

        // Compute Jenkins hash for path lookup.
        auto hash = jenkinsHash(std::string(file.name));
        entry.fileNameHash = u64(hash.pc) | (u64(hash.pb) << 32);

        root->m_entries.push_back(std::move(entry));
    }

    root->buildIndices();
    return root;
}

// ── Lookup ──────────────────────────────────────────────────────────────────

std::vector<const RootEntry*> InstallRoot::findByPath(const std::string& path) const {
    return findByPathOrHash(path, m_entries, m_byPath, m_byNameHash);
}

std::vector<const RootEntry*> InstallRoot::findByFileDataId(u32 /*fileDataId*/,
                                                            FileIdHint /*hint*/) const {
    return {}; // Install manifest does not use FileDataId.
}

// ── Index building ──────────────────────────────────────────────────────────

void InstallRoot::buildIndices() {
    buildPathAndHashIndex(m_byPath, m_byNameHash, m_entries);
}

} // namespace whiteout::storages::casc

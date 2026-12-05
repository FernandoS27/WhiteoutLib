// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/mndx_catalog.h>

#include "codec/blte.h"
#include "roots/mndx_root.h"
#include "tables/encoding.h"

namespace whiteout::storages::casc {

struct MndxCatalog::Impl {
    std::unique_ptr<MndxRoot> root;
    /// Per entry (same order as root->entryAt), empty when no encoding table was given.
    std::vector<std::array<u8, 16>> eKeys;
    bool hasEncoding = false;
};

MndxCatalog::MndxCatalog(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
MndxCatalog::~MndxCatalog() = default;
MndxCatalog::MndxCatalog(MndxCatalog&&) noexcept = default;
MndxCatalog& MndxCatalog::operator=(MndxCatalog&&) noexcept = default;

std::optional<MndxCatalog> MndxCatalog::open(std::span<const u8> root,
                                             std::span<const u8> encodingBlte) {
    auto impl = std::make_unique<Impl>();
    impl->root = MndxRoot::parse(root);
    if (!impl->root)
        return std::nullopt;

    if (!encodingBlte.empty()) {
        auto decoded = blteDecode(encodingBlte);
        if (!decoded.success)
            return std::nullopt;
        EncodingTable encoding = EncodingTable::parse(decoded.data);
        if (!encoding.isValid())
            return std::nullopt;
        impl->hasEncoding = true;
        impl->eKeys.resize(impl->root->recordCount());
        for (size_t i = 0; i < impl->eKeys.size(); ++i) {
            // Records whose CKey is absent from the table keep a zero EKey.
            if (const EncodingEntry* e = encoding.findByCKey(impl->root->entryAt(i).cKey))
                impl->eKeys[i] = e->eKey;
        }
    }
    return MndxCatalog(std::move(impl));
}

bool MndxCatalog::hasEncoding() const {
    return m_impl && m_impl->hasEncoding;
}

MndxInfo MndxCatalog::info() const {
    MndxInfo out;
    if (!m_impl)
        return out;
    const auto& h = m_impl->root->headerInfo();
    out.headerVersion = h.headerVersion;
    out.formatVersion = h.formatVersion;
    out.buildId = h.buildId;
    out.buildId2 = h.buildId2;
    out.packageCount = static_cast<u32>(m_impl->root->packages().size());
    out.recordCount = static_cast<u32>(m_impl->root->recordCount());
    return out;
}

std::vector<std::string> MndxCatalog::packages() const {
    return m_impl ? m_impl->root->packages() : std::vector<std::string>{};
}

std::vector<MndxRecord> MndxCatalog::records() const {
    if (!m_impl)
        return {};
    std::vector<MndxRecord> out = m_impl->root->records();
    if (m_impl->hasEncoding) {
        for (size_t i = 0; i < out.size(); ++i)
            out[i].eKey = m_impl->eKeys[i];
    }
    return out;
}

std::vector<std::string> MndxCatalog::originalNames() const {
    std::vector<std::string> out;
    if (!m_impl)
        return out;
    out.reserve(m_impl->root->recordCount());
    for (size_t i = 0; i < m_impl->root->recordCount(); ++i)
        out.push_back(m_impl->root->originalName(i));
    return out;
}

std::optional<u32> MndxCatalog::findPackage(const std::string& packagePath) const {
    return m_impl ? m_impl->root->findPackage(packagePath) : std::nullopt;
}

std::optional<u32> MndxCatalog::findInPackage(u32 packageIndex, const std::string& file) const {
    if (!m_impl)
        return std::nullopt;
    const RootEntry* e = m_impl->root->findInPackage(packageIndex, file);
    if (!e)
        return std::nullopt;
    return static_cast<u32>(e - &m_impl->root->entryAt(0));
}

std::optional<u32> MndxCatalog::findByPackageList(std::span<const u32> packages,
                                                  const std::string& file) const {
    if (!m_impl)
        return std::nullopt;
    const RootEntry* e = m_impl->root->findByPackageList(packages, file);
    if (!e)
        return std::nullopt;
    return static_cast<u32>(e - &m_impl->root->entryAt(0));
}

} // namespace whiteout::storages::casc

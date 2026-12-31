// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/mndx_builder.h>

#include "roots/mndx_writer.h"

#include <algorithm>
#include <functional>
#include <unordered_map>

namespace whiteout::storages::casc {

namespace {

/// The longest name the client's lookups do not truncate:
/// https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/mndx-root.md#path-normalization-client
constexpr size_t kMaxNameBytes = 260;
constexpr u32 kMaxTier = 63;

std::string forwardSlashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

/// The client's lookup form of a name, without MndxRoot::normalizeGamePath()'s 260-byte cut: a
/// full path may be longer than either of the two names the client looks up in it.
std::string lowered(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return forwardSlashes(std::move(s));
}

std::optional<MndxRefusal::Reason> checkName(const std::string& name) {
    using Reason = MndxRefusal::Reason;
    if (name.empty()) {
        return Reason::EmptyName;
    }
    if (name.find('\0') != std::string::npos) {
        return Reason::NulByte;
    }
    if (name.size() > kMaxNameBytes) {
        return Reason::NameTooLong;
    }
    auto const separator = [](char c) { return c == '/' || c == '\\'; };
    // The client keeps a leading separator and drops a trailing one from what it looks up, so
    // either way the stored name would not be the one asked for.
    if (separator(name.front()) || separator(name.back())) {
        return Reason::BadSeparator;
    }
    return std::nullopt;
}

std::optional<MndxRefusal::Reason> checkContent(const std::array<u8, 16>& cKey, u32 size) {
    if (size == 0) {
        return MndxRefusal::Reason::ZeroSize;
    }
    if (cKey == std::array<u8, 16>{}) {
        return MndxRefusal::Reason::ZeroCKey;
    }
    return std::nullopt;
}

bool refuse(MndxRefusal* out, MndxRefusal::Reason reason) {
    if (out) {
        out->reason = reason;
    }
    return false;
}

} // namespace

struct MndxBuilder::Impl {
    MndxBuildInput in; ///< Always complete: build() passes it on as it is.
    std::unordered_map<std::string, u32> packages; ///< Name -> index into in.packages.
    std::unordered_map<std::string, u32> files;    ///< Path -> index into in.files.
    /// Hash of the lowercase form -> index into in.fullNames. A root has several hundred thousand
    /// full names, too many to keep a second copy of as keys.
    std::unordered_multimap<size_t, u32> fullNames;

    u32 packageFor(const std::string& name) {
        auto const [it, isNew] = packages.try_emplace(name, static_cast<u32>(in.packages.size()));
        if (isNew) {
            in.packages.push_back(name);
        }
        return it->second;
    }

    MndxBuildFile& fileFor(const std::string& path) {
        auto const [it, isNew] = files.try_emplace(path, static_cast<u32>(in.files.size()));
        if (isNew) {
            in.files.push_back({path, {}});
        }
        return in.files[it->second];
    }

    /// The full name whose lowercase form is @p lowercase, if any.
    const std::string* findFullName(const std::string& lowercase) const {
        auto const [first, last] = fullNames.equal_range(std::hash<std::string>{}(lowercase));
        for (auto it = first; it != last; ++it) {
            if (lowered(in.fullNames[it->second]) == lowercase) {
                return &in.fullNames[it->second];
            }
        }
        return nullptr;
    }

    /// Record @p name unless the root has it already, in any case.
    void addFullName(const std::string& lowercase, std::string name) {
        if (findFullName(lowercase)) {
            return;
        }
        fullNames.emplace(std::hash<std::string>{}(lowercase),
                          static_cast<u32>(in.fullNames.size()));
        in.fullNames.push_back(std::move(name));
    }
};

MndxBuilder::MndxBuilder(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
MndxBuilder::~MndxBuilder() = default;
MndxBuilder::MndxBuilder(MndxBuilder&&) noexcept = default;
MndxBuilder& MndxBuilder::operator=(MndxBuilder&&) noexcept = default;

std::optional<MndxBuilder> MndxBuilder::from(const MndxCatalog& catalog) {
    MndxInfo const info = catalog.info();
    // A parsed root has a non-zero format version; a moved-from catalog answers with zeros.
    if (info.formatVersion == 0) {
        return std::nullopt;
    }

    auto impl = std::make_unique<Impl>();
    impl->in.headerVersion = info.headerVersion;
    impl->in.formatVersion = info.formatVersion;
    impl->in.buildId = info.buildId;
    impl->in.buildId2 = info.buildId2;
    for (const std::string& package : catalog.packages()) {
        impl->packageFor(package);
    }
    size_t const packageCount = impl->in.packages.size();

    // records() lists a file's records next to each other in record-table order, which appending
    // keeps.
    std::vector<MndxRecord> const records = catalog.records();
    std::vector<std::string> names = catalog.originalNames();
    for (size_t i = 0; i < records.size(); ++i) {
        const MndxRecord& r = records[i];
        if (r.packageIndex >= packageCount) {
            return std::nullopt;
        }
        impl->fileFor(r.path.substr(r.nameOffset))
            .records.push_back({r.packageIndex, r.tier, r.size, r.cKey});
        if (!names[i].empty()) {
            std::string const lowercase = lowered(names[i]);
            impl->addFullName(lowercase, std::move(names[i]));
        }
    }
    return MndxBuilder(std::move(impl));
}

size_t MndxBuilder::repoint(const std::string& fullPath, const std::array<u8, 16>& cKey, u32 size,
                            MndxRefusal* refusal) {
    if (!m_impl) {
        refuse(refusal, MndxRefusal::Reason::NoRoot);
        return 0;
    }
    if (auto const reason = checkContent(cKey, size)) {
        refuse(refusal, *reason);
        return 0;
    }
    std::string path = lowered(fullPath);
    if (!path.empty() && path.back() == '/') {
        path.pop_back();
    }

    // A record is (package, file path), so try every split of the path into the two. Nested
    // packages make more than one of them match.
    size_t changed = 0;
    for (size_t slash = path.find('/'); slash != std::string::npos;
         slash = path.find('/', slash + 1)) {
        auto const package = m_impl->packages.find(path.substr(0, slash));
        if (package == m_impl->packages.end()) {
            continue;
        }
        auto const file = m_impl->files.find(path.substr(slash + 1));
        if (file == m_impl->files.end()) {
            continue;
        }
        for (auto& record : m_impl->in.files[file->second].records) {
            if (record.package == package->second) {
                record.cKey = cKey;
                record.size = size;
                ++changed;
            }
        }
    }
    if (changed == 0) {
        refuse(refusal, MndxRefusal::Reason::NotFound);
    }
    return changed;
}

bool MndxBuilder::add(const MndxNewFile& file, MndxRefusal* refusal) {
    using Reason = MndxRefusal::Reason;
    if (!m_impl) {
        return refuse(refusal, Reason::NoRoot);
    }
    for (const std::string* name : {&file.package, &file.file}) {
        if (auto const reason = checkName(*name)) {
            return refuse(refusal, *reason);
        }
    }
    if (auto const reason = checkContent(file.cKey, file.size)) {
        return refuse(refusal, *reason);
    }
    if (file.tier > kMaxTier) {
        return refuse(refusal, Reason::TierOutOfRange);
    }

    std::string const package = lowered(file.package);
    std::string const path = lowered(file.file);
    auto const knownPackage = m_impl->packages.find(package);
    auto const knownFile = m_impl->files.find(path);
    if (knownPackage != m_impl->packages.end() && knownFile != m_impl->files.end()) {
        for (const auto& record : m_impl->in.files[knownFile->second].records) {
            if (record.package == knownPackage->second) {
                return refuse(refusal, Reason::FileExists);
            }
        }
    }

    // The full name: lowercase package, file path in its case. Folder listings of a nested
    // package match its lowercase path byte for byte, so that part is lowercased as well.
    std::string const lowercase = package + '/' + path;
    std::string fullName = package + '/' + forwardSlashes(file.file);
    for (size_t slash = lowercase.find('/', package.size() + 1); slash != std::string::npos;
         slash = lowercase.find('/', slash + 1)) {
        if (m_impl->packages.contains(lowercase.substr(0, slash))) {
            fullName.replace(0, slash, lowercase, 0, slash);
        }
    }
    const std::string* const knownName = m_impl->findFullName(lowercase);
    if (knownName && *knownName != fullName) {
        return refuse(refusal, Reason::CaseMismatch);
    }

    // Nothing is refused past this point.
    u32 const index = m_impl->packageFor(package);
    m_impl->fileFor(path).records.push_back({index, file.tier, file.size, file.cKey});
    m_impl->addFullName(lowercase, std::move(fullName));
    return true;
}

std::optional<std::vector<u8>> MndxBuilder::build() const {
    std::vector<u8> out;
    if (!m_impl || !buildMndxRoot(m_impl->in, out)) {
        return std::nullopt;
    }
    return out;
}

} // namespace whiteout::storages::casc

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file mndx_builder.h
 * @brief Writes a new MNDX root from an existing one, with files added or repointed.
 *
 * A MndxBuilder starts from a MndxCatalog of a StarCraft II root, owns a copy of what it needs
 * (nothing refers back to the catalog) and writes a complete new root. It edits the root only: the
 * new content keys must also be put in ENCODING, and the root in the build config, by the caller.
 *
 * What build() keeps from the source root: the header version, format version and build ids (the
 * client compares the build ids with its own build), every package, every record with its CKey,
 * size and tier, the order of a file's records, and the original-case name of every record. The
 * bytes are not the source's: the tries are rebuilt, so package indexes may be renumbered, and a
 * full name that no record uses is dropped.
 *
 * Names: the client looks up package paths and package-relative file paths lowercased, with '\'
 * as '/', and keeps the original case only in the full names "<package>/<file>" that folder
 * listings read:
 * https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/mndx-root.md#path-normalization-client
 *
 * Packages nest ("x.sc2mod" holds "x.sc2mod/base.sc2data"). In Blizzard's roots a file of an inner
 * package has a second record in the enclosing one, under the longer relative path, with the same
 * CKey and size and the same full name:
 * https://github.com/sc2-arcade-watcher/sc2-file-format-docs/blob/c030f307ca4c150f56909f2a7dd5de9da1b9718b/mndx-root.md#measured-98745-d
 * Whether the client needs that second record is not known. add() adds exactly the one record
 * asked for; the caller adds the enclosing one with a second call.
 *
 * @code
 *   auto builder = MndxBuilder::from(*MndxCatalog::open(rootBytes, {}));
 *   builder->repoint("mods/x.sc2mod/base.sc2data/GameData/UnitData.xml", cKey, size);
 *   builder->add({"mods/y.sc2mod/base.sc2data", "GameData/UnitData.xml", cKey, size, 0});
 *   builder->add({"mods/y.sc2mod", "base.sc2data/GameData/UnitData.xml", cKey, size, 0});
 *   auto newRoot = builder->build();
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/mndx_builder.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>
#include <whiteout/storages/casc/mndx_catalog.h>

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// A record for MndxBuilder::add().
struct MndxNewFile {
    std::string package; ///< Package path, any case; a package not in the root is created.
    std::string file;    ///< Path inside the package, in its original case.
    std::array<u8, 16> cKey{};
    u32 size = 0; ///< Decoded size.
    u32 tier = 0; ///< 0..63.
};

/// Why MndxBuilder::add() or repoint() changed nothing.
struct MndxRefusal {
    enum class Reason {
        NoRoot,         ///< The builder was moved from.
        EmptyName,      ///< Empty package path or file path.
        NulByte,        ///< A name holds a NUL byte.
        NameTooLong,    ///< Package or file path over 260 bytes, which the client truncates.
        BadSeparator,   ///< A package or file path starts or ends with '/' or '\'.
        ZeroSize,       ///< No file in a root has size 0.
        ZeroCKey,       ///< The CKey is all zero.
        TierOutOfRange, ///< Above 63.
        FileExists,     ///< The package already has this file (compared without case).
        CaseMismatch,   ///< The full name is in the root in another case.
        NotFound,       ///< repoint() matched no record.
    };
    Reason reason = Reason::NoRoot;
};

/// Offline MNDX root writer.
class MndxBuilder {
public:
    ~MndxBuilder();
    MndxBuilder(const MndxBuilder&) = delete;
    MndxBuilder& operator=(const MndxBuilder&) = delete;
    MndxBuilder(MndxBuilder&& other) noexcept;
    MndxBuilder& operator=(MndxBuilder&& other) noexcept;

    /**
     * @param catalog The root to start from; not referenced after the call.
     * @return The builder, or std::nullopt if @p catalog was moved from or a record names a
     *         package the root does not have.
     */
    static std::optional<MndxBuilder> from(const MndxCatalog& catalog);

    /**
     * @brief Give every record of a file a new CKey and size; tiers stay.
     *
     * The records of nested packages that share the path are all changed.
     * @param fullPath "<package path>/<file path>", compared without case, '\' == '/'.
     * @param refusal  If not null, set when the call returns 0.
     * @return Number of records changed.
     */
    size_t repoint(const std::string& fullPath, const std::array<u8, 16>& cKey, u32 size,
                   MndxRefusal* refusal = nullptr);

    /**
     * @brief Add one record.
     *
     * The stored full name is the lowercased package path, '/', and the file path in its case; a
     * leading part of it that is the path of a nested package is lowercased too. The records of a
     * nested pair share one full name, so both calls must give the file name in the same case. If
     * the nested package is not in the root yet, write its part of the path in lowercase.
     * @param refusal If not null, set when the call returns false.
     * @return False if refused; the builder is then unchanged.
     */
    bool add(const MndxNewFile& file, MndxRefusal* refusal = nullptr);

    /**
     * @return The decoded root (not BLTE-encoded). The same edits give the same bytes. The builder
     *         stays usable. std::nullopt for a moved-from builder, or if the source root had
     *         names or records that cannot be written (e.g. two records of one file in one
     *         package).
     */
    std::optional<std::vector<u8>> build() const;

private:
    struct Impl;
    explicit MndxBuilder(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::storages::casc

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file mndx_catalog.h
 * @brief Offline reader for the MNDX root of StarCraft II / Heroes of the Storm.
 *
 * A MndxCatalog is built from a decoded MNDX root and, optionally, the BLTE-encoded ENCODING
 * table, with no CASC install or CDN access. It owns its data (nothing refers back to a
 * Storage) and answers the questions an installer or tool asks: which packages exist, which
 * files each holds with their CKey / EKey / size / tier, and original-case names.
 *
 * @code
 *   auto cat = MndxCatalog::open(rootBytes, encodingBlteBytes);
 *   auto records = cat->records();
 *   auto names = cat->originalNames();       // index-aligned with records
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/mndx_catalog.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>
#include <whiteout/storages/casc/types.h>

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// Offline MNDX root reader.
/// @bind methods, move_only, no_default_ctor, js_name=MndxCatalog
class MndxCatalog {
public:
    ~MndxCatalog();
    MndxCatalog(const MndxCatalog&) = delete;
    MndxCatalog& operator=(const MndxCatalog&) = delete;
    MndxCatalog(MndxCatalog&& other) noexcept;
    MndxCatalog& operator=(MndxCatalog&& other) noexcept;

    /**
     * @brief Parse an MNDX root.
     * @param root         The decoded (BLTE-decoded) MNDX root bytes.
     * @param encodingBlte The BLTE-encoded ENCODING table, or empty to skip EKey resolution
     *                     (every MndxRecord::eKey is then zero).
     * @return The catalog, or std::nullopt if the root or the encoding table is malformed.
     */
    static std::optional<MndxCatalog> open(std::span<const u8> root,
                                           std::span<const u8> encodingBlte);

    /// @return True if an encoding table was supplied, so records carry EKeys.
    bool hasEncoding() const;

    /// @return Header words and counts.
    MndxInfo info() const;

    /// @return MAR0 package paths; MndxRecord::packageIndex indexes into this list.
    std::vector<std::string> packages() const;

    /// @return Every record: one per (file, package) pair.
    std::vector<MndxRecord> records() const;

    /// @return Original-case full name of every record, index-aligned with records(); nested
    ///         packages that hold the same file share one name, so there are fewer distinct
    ///         names than records.
    std::vector<std::string> originalNames() const;

    /// @return Package index of a package path (case-insensitive, '\\' == '/'), if known.
    std::optional<u32> findPackage(const std::string& packagePath) const;

    /// @return Index into records() of @p file inside exactly @p packageIndex (no fallback to other
    ///         or enclosing packages).
    std::optional<u32> findInPackage(u32 packageIndex, const std::string& file) const;

    /// @return Index into records() of @p file in the first package of @p packages that holds
    ///         it (list order wins, no fallback).
    std::optional<u32> findByPackageList(std::span<const u32> packages,
                                         const std::string& file) const;

private:
    struct Impl;
    explicit MndxCatalog(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::storages::casc

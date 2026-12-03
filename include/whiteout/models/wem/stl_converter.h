// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file stl_converter.h
 * @brief STL ⇄ WEM (PRINT_EXPORT_DESIGN §13).
 *
 * STL is a list of triangles with no unit, no shared vertex and no colour. The
 * export writes every drawn section's triangles, posed when asked, in
 * millimetres and 3MF's frame (the slicers' own). The import welds corners
 * that coincide exactly into one `Generic` mesh, in centimetres, taking the
 * numbers as millimetres unless told otherwise.
 */

#pragma once

#include <optional>
#include <string>

#include "../stl/stl.h"
#include "converter_base.h"
#include "interchange.h"

namespace whiteout {
namespace models {
namespace wem {

struct StlWriteOptions {
    AxisPreset axes = AxisPreset::ZUpMax;
    /// What one document number measures. The file is in millimetres.
    LengthUnit documentUnit = LengthUnit::Millimetre;
    std::optional<PoseAt> pose;
    bool bakeChildModels = true;
    /// Text for the 80-byte header.
    std::string header = "binary STL, millimetres";
};

struct StlReadOptions {
    AxisPreset axes = AxisPreset::ZUpMax;
    /// What the file's numbers measure; STL does not say.
    LengthUnit fileUnit = LengthUnit::Millimetre;
};

class StlConverter final : public FormatConverter {
public:
    std::string formatId() const override;
    std::string formatName() const override;
    std::span<const ProfileId> profiles() const override;
    bool supportsImport() const override;
    bool supportsExport() const override;
    u32 defaultExportVersion() const override;

    Result<Document> importFromBytes(std::span<const u8> data) const override;
    Result<std::vector<u8>> exportToBytes(const Document& document, ProfileId profile,
                                          u32 version = 0) const override;

    Result<Document> fromStl(const stl::Asset& asset, const StlReadOptions& options = {}) const;
    Result<stl::Asset> toStl(const Document& document, ProfileId profile,
                             const StlWriteOptions& options = {}) const;
};

} // namespace wem
} // namespace models
} // namespace whiteout

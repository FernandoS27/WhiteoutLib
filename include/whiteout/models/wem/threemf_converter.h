// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file threemf_converter.h
 * @brief 3MF ⇄ WEM (PRINT_EXPORT_DESIGN §11, §13, §17).
 *
 * 3MF holds triangles to print, so the export writes a document's geometry as
 * one closed body would be written: every drawn section's triangles, posed at a
 * clip time when asked, in millimetres and 3MF's frame, with one vertex per
 * welded point and the properties per corner. Making a game model printable
 * (closing, thickening, colouring) is the print pipeline's work before this;
 * used without it, the converter writes a document as it stands.
 *
 * Import produces a `Generic` document in centimetres, one mesh an object
 * instance, the package's images handed back for the host to keep.
 */

#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "../threemf/threemf.h"
#include "converter_base.h"
#include "interchange.h"

namespace whiteout {
namespace models {
namespace wem {

/// How colour travels in a printed file (§11).
enum class PrintColour : u8 {
    Texture,       ///< A texture group per document texture; untextured faces by base material.
    VertexColours, ///< A colour group from the first colour layer.
    Filaments,     ///< Base materials, one a filament, a face's from its `print.filament` layer.
    Bodies,        ///< One object a mesh, under one assembly: a body a filament.
    None,          ///< Geometry alone.
};

/// The Face layer, U32, holding each face's filament (0-based) for `Filaments`.
inline constexpr const char* kPrintFilamentLayer = "print.filament";

struct ThreeMfWriteOptions {
    /// 3MF's frame: +Z up, the model facing the printer's front.
    AxisPreset axes = AxisPreset::ZUpMax;
    /// What one document number measures. The file is in millimetres.
    LengthUnit documentUnit = LengthUnit::Millimetre;
    PrintColour colour = PrintColour::Texture;
    /// `paint_color` on each triangle beside its base material, for the
    /// slicers that read their own paint (Filaments only).
    bool slicerPaint = false;
    /// The filament colours, sRGB, for `Filaments` and `Bodies`; a face past
    /// the end takes the last.
    std::vector<std::array<u8, 4>> filaments;
    /// Bake the geometry at a clip time; the bind pose otherwise.
    std::optional<PoseAt> pose;
    /// Bake each attached child model in at its attach point.
    bool bakeChildModels = true;
    /// The `Title` metadata and the object's name; the document's name when empty.
    std::string title;
    /// The `Application` metadata.
    std::string application = "WhiteoutLib";
};

struct ThreeMfExport {
    threemf::Package package;
    /// What the host encodes as PNG and adds to `package.attachments` under
    /// `/3D/Textures/<name>`, the path each `Texture2D` already names.
    std::vector<InterchangeImage> images;
};

struct ThreeMfReadOptions {
    /// Every package unit is restated in centimetres, `Generic`'s.
    AxisPreset axes = AxisPreset::ZUpMax;
};

/// One image a package carries, for the host to decode: the
/// `Document::textures` entry it is the pixels of.
struct ThreeMfMedia {
    u32 texture = kInvalidIndex;
    std::vector<u8> bytes;
};

struct ThreeMfImport {
    Document document;
    std::vector<ThreeMfMedia> media;
};

/// The `paint_color` string of a triangle painted whole with filament
/// @p filament (1-based), as PrusaSlicer and Bambu Studio encode it.
std::string PaintCodeForFilament(u32 filament);

class ThreeMfConverter final : public FormatConverter {
public:
    std::string formatId() const override;
    std::string formatName() const override;
    std::span<const ProfileId> profiles() const override;
    bool supportsImport() const override;
    bool supportsExport() const override;
    u32 defaultExportVersion() const override;

    /// Images are dropped here; the typed entry point returns them.
    Result<Document> importFromBytes(std::span<const u8> data) const override;
    /// The package with geometry and flat colours, textures unwritten.
    Result<std::vector<u8>> exportToBytes(const Document& document, ProfileId profile,
                                          u32 version = 0) const override;

    Result<ThreeMfImport> fromThreeMf(const threemf::Package& package,
                                      const ThreeMfReadOptions& options = {}) const;
    Result<ThreeMfExport> toThreeMf(const Document& document, ProfileId profile,
                                    const ThreeMfWriteOptions& options = {}) const;
};

} // namespace wem
} // namespace models
} // namespace whiteout

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Variant data: objects whose layout their own type definition gives
/// (ExtendedData, vertex arrays). Read by member name, against the names D2R uses.

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/models/d2r/model.h>

#include "granny_file.h"

namespace whiteout::models::d2r::detail {

/// One ExtendedData object, read by member name. Absent members read as absent.
class VariantReader {
public:
    VariantReader(const GrannyFile& file, GrannyFile::Variant variant);

    bool valid() const {
        return object_ != GrannyFile::kNull;
    }
    const std::vector<Member>& members() const {
        return members_;
    }
    const Member* find(std::string_view name) const;

    std::optional<i64> integer(std::string_view name) const;
    std::optional<f32> real(std::string_view name) const;
    std::optional<Vector3f> real3(std::string_view name) const;
    std::string_view string(std::string_view name) const;
    GrannyFile::Array array(std::string_view name) const;
    /// A member's value as a number, for Int32/UInt32/Real32 members of width 0.
    std::optional<f32> scalar(const Member& m) const;

private:
    const GrannyFile& file_;
    u64 object_ = GrannyFile::kNull;
    std::vector<Member> members_;
};

/// Decodes a mesh's vertex array into `mesh`. Fails, naming the layout, on any
/// layout other than D2R's three.
bool decodeVertices(const GrannyFile& file, GrannyFile::VariantArray vertices, Mesh& mesh, std::string* error);

/// The member list of a vertex type, `Name:Kind[width], ...`, for messages and censuses.
std::string describeType(const GrannyFile& file, u64 type);

} // namespace whiteout::models::d2r::detail

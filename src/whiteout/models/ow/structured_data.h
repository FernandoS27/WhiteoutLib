// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// The game's structured data, version 2: typed instances whose fields are
/// found by a 32-bit hash. The hashes are the game's own and stand for no name
/// we know, so a reader declares the ones it uses. Internal header.
///
/// Layout: `{count, offset}` of instances, inline types and field bags, then the
/// size and offset of the dynamic data and the offset of the instances' data. An
/// instance's data is the index of its bag (-1: no fields) and then the bag's
/// fields in order, each of the size the bag gives or, where that is 0, of the
/// size written before it.

#include <optional>
#include <span>
#include <string>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/vector_types.h>

#include "bytes.h"

namespace whiteout::models::ow::detail {

class StructuredData;

/// An instance's fields. One that is absent reads as zero or nothing.
class Instance {
public:
    Instance() = default;

    u32 type() const {
        return type_;
    }
    /// The same for the same instance of a file.
    u64 id() const {
        return at_;
    }
    bool has(u32 field) const;
    std::optional<u8> u8At(u32 field) const;
    std::optional<u32> u32At(u32 field) const;
    std::optional<f32> f32At(u32 field) const;
    Vector2f vector2(u32 field) const;
    Vector3f vector3(u32 field) const;
    Quaternion quaternion(u32 field) const;

    /// A 64-bit field as it is stored.
    u64 raw(u32 field) const;
    /// A reference to another file, unscrambled.
    Guid reference(u32 field) const;
    /// An array of such references.
    std::vector<Guid> references(u32 field) const;
    /// An array of plain 64-bit values, which the game does not scramble.
    std::vector<u64> rawArray(u32 field) const;
    std::vector<u32> u32Array(u32 field) const;
    std::vector<u8> u8Array(u32 field) const;
    /// An instance stored inside this one.
    Instance object(u32 field) const;
    /// An array of them.
    std::vector<Instance> inlineArray(u32 field) const;
    /// One stored beside this one, which has a type of its own.
    Instance embedded(u32 field) const;
    /// An array of them; one that is not there is left out.
    std::vector<Instance> embeddedArray(u32 field) const;
    /// An array of points.
    std::vector<Vector3f> vector3Array(u32 field) const;

private:
    friend class StructuredData;
    struct Field {
        u64 offset;
        u64 size;
    };
    Instance(const StructuredData* file, u64 at, u32 type) : file_(file), at_(at), type_(type) {}
    std::optional<Field> find(u32 field) const;
    /// Where an array's elements of @p stride bytes are in the dynamic data.
    struct Elements {
        u64 at = 0;
        u32 count = 0;
    };
    Elements elements(u32 field, u32 stride) const;
    /// The 64-bit value at @p offset in each element of an array of @p stride bytes.
    std::vector<u64> values(u32 field, u32 stride, u32 offset) const;

    const StructuredData* file_ = nullptr;
    u64 at_ = 0;
    u32 type_ = 0;
};

/// Holds spans of the bytes it read; both have to outlive its instances.
class StructuredData {
public:
    bool read(std::span<const u8> bytes, std::string* why);

    size_t count() const {
        return instances_.size();
    }
    Instance instance(size_t index) const;
    /// The file's own object.
    Instance root() const {
        return instance(0);
    }
    std::vector<Instance> all(u32 type) const;

private:
    friend class Instance;
    struct InstanceRow {
        u32 type;
        u64 at;
    };
    struct FieldRow {
        u32 hash;
        u32 size;
    };

    /// Calls @p visit with each field of the instance at @p at until it returns
    /// false. The offset past the instance, or nothing when it is broken; when
    /// @p visit stops the walk, the offset it stopped at.
    template <typename Visit>
    std::optional<u64> walk(u64 at, Visit&& visit) const;
    Guid unscramble(u32 field, u64 value) const;

    Bytes bytes_;
    Bytes dynamic_;
    u64 checksum_ = 0;
    std::vector<InstanceRow> instances_;
    std::vector<std::vector<FieldRow>> bags_;
};

} // namespace whiteout::models::ow::detail

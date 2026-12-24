// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// Bounds-checked little-endian reads over one buffer. Internal header.

#include <cstring>
#include <span>

#include <whiteout/common_types.h>
#include <whiteout/vector_types.h>

namespace whiteout::models::ow::detail {

class Bytes {
public:
    Bytes() = default;
    explicit Bytes(std::span<const u8> data) : data_(data) {}

    u64 size() const {
        return data_.size();
    }

    /// Whether @p count records of @p stride bytes at @p offset are inside.
    bool has(u64 offset, u64 count, u64 stride = 1) const {
        return offset <= data_.size() && (stride == 0 || count <= (data_.size() - offset) / stride);
    }

    /// A value at @p offset, or zero past the end. Check an array's extent with
    /// @ref has once and then read freely.
    template <typename T>
    T at(u64 offset) const {
        T value{};
        if (has(offset, sizeof(T))) {
            std::memcpy(&value, data_.data() + offset, sizeof(T));
        }
        return value;
    }

    Vector3f vector3(u64 offset) const {
        return {at<f32>(offset), at<f32>(offset + 4), at<f32>(offset + 8)};
    }
    Quaternion quaternion(u64 offset) const {
        return {at<f32>(offset), at<f32>(offset + 4), at<f32>(offset + 8), at<f32>(offset + 12)};
    }

    std::span<const u8> sub(u64 offset, u64 count) const {
        return has(offset, count)
                   ? data_.subspan(static_cast<size_t>(offset), static_cast<size_t>(count))
                   : std::span<const u8>{};
    }
    std::span<const u8> all() const {
        return data_;
    }

private:
    std::span<const u8> data_;
};

/// @p half with @p extra more mantissa bits under its own ten.
f32 halfToFloat(u16 half, u32 extra = 0, u32 extraBits = 0);

} // namespace whiteout::models::ow::detail

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "structured_data.h"

#include <array>
#include <bit>
#include <utility>

namespace whiteout::models::ow::detail {

namespace {

constexpr u64 kHeaderSize = 36;
constexpr u64 kInstanceSize = 16;
constexpr u64 kPairSize = 8;
constexpr u64 kArrayHeaderSize = 16;
constexpr u32 kNoFields = 0xFFFFFFFF;

/// CRC-64 (Jones, reflected), starting at 0 and inverted at the end.
u64 checksum(std::span<const u8> bytes) {
    static const std::array<u64, 256> table = [] {
        std::array<u64, 256> t{};
        for (u64 i = 0; i < t.size(); ++i) {
            u64 value = i;
            for (int bit = 0; bit < 8; ++bit) {
                value = (value >> 1) ^ ((value & 1) != 0 ? 0x95AC9329AC4BC9B5ull : 0);
            }
            t[static_cast<size_t>(i)] = value;
        }
        return t;
    }();
    u64 crc = 0;
    for (const u8 byte : bytes) {
        crc = (crc >> 8) ^ table[static_cast<size_t>((crc ^ byte) & 0xFF)];
    }
    return ~crc;
}

} // namespace

bool StructuredData::read(std::span<const u8> bytes, std::string* why) {
    bytes_ = Bytes(bytes);
    instances_.clear();
    bags_.clear();
    const auto broken = [&](const char* what) {
        *why = std::string("structured data: ") + what;
        return false;
    };
    if (!bytes_.has(0, kHeaderSize)) {
        return broken("no header");
    }
    checksum_ = checksum(bytes_.sub(0, kHeaderSize));

    const u32 instanceCount = bytes_.at<u32>(0), instancesAt = bytes_.at<u32>(4);
    const u32 bagCount = bytes_.at<u32>(16), bagsAt = bytes_.at<u32>(20);
    const u32 dynamicSize = bytes_.at<u32>(24), dynamicAt = bytes_.at<u32>(28);
    if (!bytes_.has(instancesAt, instanceCount, kInstanceSize) ||
        !bytes_.has(bagsAt, bagCount, kPairSize) || !bytes_.has(dynamicAt, dynamicSize)) {
        return broken("a table is outside the file");
    }
    dynamic_ = Bytes(bytes_.sub(dynamicAt, dynamicSize));

    bags_.reserve(bagCount);
    for (u32 i = 0; i < bagCount; ++i) {
        const u32 count = bytes_.at<u32>(bagsAt + i * kPairSize);
        const u32 at = bytes_.at<u32>(bagsAt + i * kPairSize + 4);
        if (!bytes_.has(at, count, kPairSize)) {
            return broken("a field bag is outside the file");
        }
        std::vector<FieldRow>& bag = bags_.emplace_back(count);
        for (u32 k = 0; k < count; ++k) {
            bag[k] = {bytes_.at<u32>(at + k * kPairSize), bytes_.at<u32>(at + k * kPairSize + 4)};
        }
    }

    u64 at = bytes_.at<u32>(32);
    instances_.reserve(instanceCount);
    for (u32 i = 0; i < instanceCount; ++i) {
        const u64 row = instancesAt + i * kInstanceSize;
        instances_.push_back({bytes_.at<u32>(row), at});
        const u32 size = bytes_.at<u32>(row + 12);
        if (!bytes_.has(at, size)) {
            return broken("an instance is outside the file");
        }
        at += size;
    }
    return true;
}

Instance StructuredData::instance(size_t index) const {
    return index < instances_.size() ? Instance(this, instances_[index].at, instances_[index].type)
                                     : Instance();
}

std::vector<Instance> StructuredData::all(u32 type) const {
    std::vector<Instance> found;
    for (const InstanceRow& row : instances_) {
        if (row.type == type) {
            found.push_back(Instance(this, row.at, row.type));
        }
    }
    return found;
}

template <typename Visit>
std::optional<u64> StructuredData::walk(u64 at, Visit&& visit) const {
    if (!bytes_.has(at, 4)) {
        return std::nullopt;
    }
    const u32 bag = bytes_.at<u32>(at);
    at += 4;
    if (bag == kNoFields) {
        return at;
    }
    if (bag >= bags_.size()) {
        return std::nullopt;
    }
    for (const FieldRow& field : bags_[bag]) {
        u64 size = field.size;
        if (size == 0) {
            if (!bytes_.has(at, 4)) {
                return std::nullopt;
            }
            size = bytes_.at<u32>(at);
            at += 4;
        }
        if (!bytes_.has(at, size)) {
            return std::nullopt;
        }
        if (!visit(field.hash, at, size)) {
            return at;
        }
        at += size;
    }
    return at;
}

Guid StructuredData::unscramble(u32 field, u64 value) const {
    if (value == 0) {
        return 0;
    }
    value ^= (field | (static_cast<u64>(field) << 32)) ^ checksum_;
    constexpr std::array<std::pair<int, int>, 4> kSwaps{{{0, 3}, {7, 1}, {2, 6}, {4, 5}}};
    for (const auto& [a, b] : kSwaps) {
        const u64 difference = ((value >> (8 * a)) ^ (value >> (8 * b))) & 0xFF;
        value ^= (difference << (8 * a)) | (difference << (8 * b));
    }
    return value;
}

std::optional<Instance::Field> Instance::find(u32 field) const {
    std::optional<Field> found;
    if (file_ != nullptr) {
        file_->walk(at_, [&](u32 hash, u64 at, u64 size) {
            if (hash == field) {
                found = Field{at, size};
            }
            return !found;
        });
    }
    return found;
}

bool Instance::has(u32 field) const {
    return find(field).has_value();
}

std::optional<u8> Instance::u8At(u32 field) const {
    const auto f = find(field);
    return f && f->size == 1 ? std::optional(file_->bytes_.at<u8>(f->offset)) : std::nullopt;
}

std::optional<f32> Instance::f32At(u32 field) const {
    const auto bits = u32At(field);
    return bits ? std::optional(std::bit_cast<f32>(*bits)) : std::nullopt;
}

std::optional<u32> Instance::u32At(u32 field) const {
    const auto f = find(field);
    return f && f->size == 4 ? std::optional(file_->bytes_.at<u32>(f->offset)) : std::nullopt;
}

Vector2f Instance::vector2(u32 field) const {
    const auto f = find(field);
    return f && f->size == 8
               ? Vector2f{file_->bytes_.at<f32>(f->offset), file_->bytes_.at<f32>(f->offset + 4)}
               : Vector2f{0.0f, 0.0f};
}

Vector3f Instance::vector3(u32 field) const {
    const auto f = find(field);
    return f && f->size >= 12 ? file_->bytes_.vector3(f->offset) : Vector3f{0.0f, 0.0f, 0.0f};
}

Quaternion Instance::quaternion(u32 field) const {
    const auto f = find(field);
    return f && f->size == 16 ? file_->bytes_.quaternion(f->offset)
                              : Quaternion{0.0f, 0.0f, 0.0f, 1.0f};
}

u64 Instance::raw(u32 field) const {
    const auto f = find(field);
    return f && f->size == 8 ? file_->bytes_.at<u64>(f->offset) : 0;
}

Guid Instance::reference(u32 field) const {
    const u64 value = raw(field);
    return value == 0 ? 0 : file_->unscramble(field, value);
}

std::vector<Guid> Instance::references(u32 field) const {
    std::vector<Guid> guids = values(field, 16, 8);
    for (Guid& guid : guids) {
        guid = guid == 0 ? 0 : file_->unscramble(field, guid);
    }
    return guids;
}

std::vector<u64> Instance::rawArray(u32 field) const {
    return values(field, 8, 0);
}

std::vector<u32> Instance::u32Array(u32 field) const {
    std::vector<u32> items(elements(field, 4).count);
    for (size_t i = 0; i < items.size(); ++i) {
        items[i] = file_->dynamic_.at<u32>(elements(field, 4).at + i * 4);
    }
    return items;
}

std::vector<u8> Instance::u8Array(u32 field) const {
    std::vector<u8> items(elements(field, 1).count);
    for (size_t i = 0; i < items.size(); ++i) {
        items[i] = file_->dynamic_.at<u8>(elements(field, 1).at + i);
    }
    return items;
}

Instance::Elements Instance::elements(u32 field, u32 stride) const {
    const auto header = u32At(field);
    if (!header || *header == kNoFields || !file_->dynamic_.has(*header, kArrayHeaderSize)) {
        return {};
    }
    const Elements found{file_->dynamic_.at<u64>(*header + 8), file_->dynamic_.at<u32>(*header)};
    return file_->dynamic_.has(found.at, found.count, stride) ? found : Elements{};
}

std::vector<u64> Instance::values(u32 field, u32 stride, u32 offset) const {
    std::vector<u64> values;
    const Elements in = elements(field, stride);
    values.reserve(in.count);
    for (u32 i = 0; i < in.count; ++i) {
        values.push_back(file_->dynamic_.at<u64>(in.at + u64(i) * stride + offset));
    }
    return values;
}

std::vector<Vector3f> Instance::vector3Array(u32 field) const {
    std::vector<Vector3f> points;
    const Elements in = elements(field, 12);
    points.reserve(in.count);
    for (u32 i = 0; i < in.count; ++i) {
        points.push_back(file_->dynamic_.vector3(in.at + u64(i) * 12));
    }
    return points;
}

Instance Instance::embedded(u32 field) const {
    const auto f = find(field);
    return f && f->size >= 4 ? file_->instance(file_->bytes_.at<u32>(f->offset)) : Instance();
}

std::vector<Instance> Instance::embeddedArray(u32 field) const {
    std::vector<Instance> items;
    for (const u64 value : values(field, 8, 0)) {
        if (static_cast<u32>(value) < file_->count()) {
            items.push_back(file_->instance(static_cast<u32>(value)));
        }
    }
    return items;
}

Instance Instance::object(u32 field) const {
    const auto f = find(field);
    return f ? Instance(file_, f->offset, 0) : Instance();
}

std::vector<Instance> Instance::inlineArray(u32 field) const {
    std::vector<Instance> items;
    const auto f = find(field);
    if (!f || f->size < 4) {
        return items;
    }
    const u32 count = file_->bytes_.at<u32>(f->offset);
    const u64 end = f->offset + f->size;
    u64 at = f->offset + 4;
    for (u32 i = 0; i < count && at < end; ++i) {
        const auto next = file_->walk(at, [](u32, u64, u64) { return true; });
        if (!next || *next > end) {
            break;
        }
        items.push_back(Instance(file_, at, 0));
        at = *next;
    }
    return items;
}

} // namespace whiteout::models::ow::detail

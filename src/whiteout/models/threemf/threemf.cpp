// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/threemf/threemf.h"

#include <algorithm>

namespace whiteout {
namespace models {
namespace threemf {

namespace {

struct UnitRow {
    Unit unit;
    const char* name;
    f64 millimetres;
};

constexpr UnitRow kUnits[] = {
    {Unit::Micron, "micron", 0.001},     {Unit::Millimeter, "millimeter", 1.0},
    {Unit::Centimeter, "centimeter", 10.0}, {Unit::Inch, "inch", 25.4},
    {Unit::Foot, "foot", 304.8},         {Unit::Meter, "meter", 1000.0},
};

int HexDigit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

} // namespace

const char* UnitName(Unit unit) {
    for (const UnitRow& row : kUnits) {
        if (row.unit == unit) {
            return row.name;
        }
    }
    return "millimeter";
}

std::optional<Unit> UnitFromName(std::string_view name) {
    for (const UnitRow& row : kUnits) {
        if (name == row.name) {
            return row.unit;
        }
    }
    return std::nullopt;
}

f64 MillimetresPer(Unit unit) {
    for (const UnitRow& row : kUnits) {
        if (row.unit == unit) {
            return row.millimetres;
        }
    }
    return 1.0;
}

std::string FormatColor(const Color& color) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "#";
    const u8 channels[4] = {color.r, color.g, color.b, color.a};
    for (u32 i = 0; i < (color.a == 255 ? 3u : 4u); ++i) {
        out.push_back(kHex[channels[i] >> 4]);
        out.push_back(kHex[channels[i] & 15]);
    }
    return out;
}

std::optional<Color> ParseColor(std::string_view text) {
    if (text.empty() || text[0] != '#' || (text.size() != 7 && text.size() != 9)) {
        return std::nullopt;
    }
    u8 channels[4] = {0, 0, 0, 255};
    for (std::size_t i = 0; i * 2 + 1 < text.size(); ++i) {
        const int hi = HexDigit(text[1 + i * 2]);
        const int lo = HexDigit(text[2 + i * 2]);
        if (hi < 0 || lo < 0) {
            return std::nullopt;
        }
        channels[i] = static_cast<u8>(hi * 16 + lo);
    }
    return Color{channels[0], channels[1], channels[2], channels[3]};
}

bool Transform::isIdentity() const {
    return m == Transform{}.m;
}

Vector3f Transform::apply(const Vector3f& p) const {
    return {p.x * m[0] + p.y * m[3] + p.z * m[6] + m[9],
            p.x * m[1] + p.y * m[4] + p.z * m[7] + m[10],
            p.x * m[2] + p.y * m[5] + p.z * m[8] + m[11]};
}

Transform Transform::then(const Transform& next) const {
    Transform out;
    for (u32 row = 0; row < 4; ++row) {
        for (u32 col = 0; col < 3; ++col) {
            f32 sum = row == 3 ? next.m[9 + col] : 0.0f;
            for (u32 k = 0; k < 3; ++k) {
                sum += m[row * 3 + k] * next.m[k * 3 + col];
            }
            out.m[row * 3 + col] = sum;
        }
    }
    return out;
}

const char* ObjectTypeName(ObjectType type) {
    switch (type) {
    case ObjectType::Model:
        return "model";
    case ObjectType::SolidSupport:
        return "solidsupport";
    case ObjectType::Support:
        return "support";
    case ObjectType::Surface:
        return "surface";
    case ObjectType::Other:
        return "other";
    }
    return "model";
}

const Object* ModelPart::findObject(u32 id) const {
    for (const Object& object : objects) {
        if (object.id == id) {
            return &object;
        }
    }
    return nullptr;
}

u32 ModelPart::highestId() const {
    u32 highest = 0;
    const auto see = [&](u32 id) { highest = std::max(highest, id); };
    for (const BaseMaterials& r : baseMaterials) {
        see(r.id);
    }
    for (const ColorGroup& r : colorGroups) {
        see(r.id);
    }
    for (const Texture2D& r : textures) {
        see(r.id);
    }
    for (const Texture2DGroup& r : textureGroups) {
        see(r.id);
    }
    for (const MetallicTextureDisplay& r : metallicDisplays) {
        see(r.id);
    }
    for (const Object& r : objects) {
        see(r.id);
    }
    return highest;
}

const Attachment* Package::findAttachment(std::string_view path) const {
    const auto bare = [](std::string_view p) {
        return !p.empty() && p.front() == '/' ? p.substr(1) : p;
    };
    for (const Attachment& attachment : attachments) {
        if (bare(attachment.path) == bare(path)) {
            return &attachment;
        }
    }
    return nullptr;
}

const ModelPart* Package::findPart(std::string_view path) const {
    for (const auto& [name, part] : parts) {
        if (name == path) {
            return &part;
        }
    }
    return nullptr;
}

} // namespace threemf
} // namespace models
} // namespace whiteout

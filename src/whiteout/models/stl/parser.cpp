// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/stl/parser.h"

#include <cstring>

#include "../../common/text.h"

namespace whiteout {
namespace models {
namespace stl {

namespace {

f32 ReadF32(const u8* p) {
    const u32 bits = static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
                     (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
    f32 value;
    std::memcpy(&value, &bits, 4);
    return value;
}

Vector3f ReadVector(const u8* p) {
    return {ReadF32(p), ReadF32(p + 4), ReadF32(p + 8)};
}

bool ReadVector(std::string_view& rest, Vector3f& out) {
    f32 values[3];
    for (f32& value : values) {
        if (!text::ParseF32(text::NextToken(rest), value)) {
            return false;
        }
    }
    out = {values[0], values[1], values[2]};
    return true;
}

std::string HeaderText(std::span<const u8> header) {
    std::string out;
    for (const u8 c : header) {
        if (c == 0) {
            break;
        }
        out.push_back(c >= 0x20 && c < 0x7F ? static_cast<char>(c) : '?');
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

ParseOutcome Ascii(std::string_view source) {
    ParseOutcome outcome;
    Asset asset;
    asset.ascii = true;
    u32 malformed = 0;
    Triangle current;
    u32 corner = 0;
    bool inFacet = false;
    bool sawSolid = false;
    text::ForEachLine(source, [&](std::string_view line) {
        std::string_view rest = line;
        const std::string_view keyword = text::NextToken(rest);
        if (keyword == "solid") {
            if (!sawSolid) {
                asset.name = std::string(text::Trim(rest));
            }
            sawSolid = true;
        } else if (keyword == "facet") {
            inFacet = true;
            corner = 0;
            current = Triangle{};
            if (text::NextToken(rest) == "normal" && !ReadVector(rest, current.normal)) {
                current.normal = Vector3f{0.0f, 0.0f, 0.0f};
            }
        } else if (keyword == "vertex") {
            if (!inFacet || corner >= 3 || !ReadVector(rest, current.corners[corner])) {
                inFacet = false;
                ++malformed;
                return;
            }
            ++corner;
        } else if (keyword == "endfacet") {
            if (inFacet && corner == 3) {
                asset.triangles.push_back(current);
            } else if (inFacet) {
                ++malformed;
            }
            inFacet = false;
        }
    });
    if (!sawSolid) {
        outcome.error = "not an STL file";
        return outcome;
    }
    if (malformed != 0) {
        outcome.warnings.push_back(std::to_string(malformed) + " malformed facet(s) were skipped");
    }
    outcome.asset = std::move(asset);
    return outcome;
}

} // namespace

ParseOutcome Parser::FromBytes(std::span<const u8> bytes) {
    if (bytes.size() >= 84) {
        const u32 count = static_cast<u32>(bytes[80]) | (static_cast<u32>(bytes[81]) << 8) |
                          (static_cast<u32>(bytes[82]) << 16) | (static_cast<u32>(bytes[83]) << 24);
        if (84 + u64{count} * 50 == bytes.size()) {
            ParseOutcome outcome;
            Asset asset;
            asset.name = HeaderText(bytes.first(80));
            asset.triangles.resize(count);
            const u8* p = bytes.data() + 84;
            for (u32 i = 0; i < count; ++i, p += 50) {
                Triangle& t = asset.triangles[i];
                t.normal = ReadVector(p);
                t.corners[0] = ReadVector(p + 12);
                t.corners[1] = ReadVector(p + 24);
                t.corners[2] = ReadVector(p + 36);
                t.attribute = static_cast<u16>(p[48] | (p[49] << 8));
            }
            outcome.asset = std::move(asset);
            return outcome;
        }
    }
    const std::string_view source(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    std::string_view head = source;
    if (text::NextToken(head) == "solid") {
        return Ascii(source);
    }
    ParseOutcome outcome;
    outcome.error = bytes.size() >= 84
                        ? "a binary STL whose triangle count does not match its size"
                        : "too short to be an STL file";
    return outcome;
}

} // namespace stl
} // namespace models
} // namespace whiteout

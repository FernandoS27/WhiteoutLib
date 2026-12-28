// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "shader_reader.h"

#include <algorithm>
#include <tuple>

#include <whiteout/models/ow/model.h>

#include "../../common/deflate.h"

namespace whiteout::models::ow {

const ShaderProgram* ShaderGroup::main() const {
    using P = ShaderProgram;
    const auto rank = [](const P& p) {
        return std::tuple((p.pass & P::kBestColor) == P::kBestColor, (p.pass & P::kVariant) == 0,
                          (p.pass & P::kDebugged) == 0, (p.pass & P::kLit) == 0);
    };
    const P* best = nullptr;
    for (const P& program : programs) {
        if (program.pixel && program.permutation == 0 && (program.pass & P::kDrawsColor) != 0 &&
            (best == nullptr || rank(program) > rank(*best))) {
            best = &program;
        }
    }
    return best;
}

const ShaderProgram* ShaderGroup::mainVertex() const {
    const ShaderProgram* pixel = main();
    if (pixel == nullptr) {
        return nullptr;
    }
    const u32 pass = pixel->pass & ~ShaderProgram::kLit;
    const ShaderProgram* best = nullptr;
    const ShaderProgram* shared = nullptr;
    for (const ShaderProgram& program : programs) {
        if (program.pixel || program.permutation != 0) {
            continue;
        }
        if (program.pass == pixel->pass) {
            return &program;
        }
        if (program.pass == pass) {
            best = &program;
        } else if (shared == nullptr && (program.pass & pass) == pass &&
                   (program.pass & ShaderProgram::kVariant) == 0) {
            shared = &program;
        }
    }
    return best != nullptr ? best : shared;
}

bool ShaderReflection::reads(u32 slot) const {
    return std::any_of(textures.begin(), textures.end(),
                       [&](const Texture& t) { return t.slot == slot; });
}

const ShaderReflection::Constant* ShaderReflection::constant(u32 id) const {
    for (const Buffer& buffer : buffers) {
        for (const Constant& constant : buffer.constants) {
            if (constant.id == id) {
                return &constant;
            }
        }
    }
    return nullptr;
}

namespace detail {

bool readShaderGroup(const Bytes& in, ShaderGroup& group) {
    const u32 count = in.at<u32>(0x64);
    const u64 keys = in.at<u64>(0x10), shaders = in.at<u64>(0x68), reflections = in.at<u64>(0x78);
    if (!in.has(0, 0x80) || !in.has(keys, count, 8) || !in.has(shaders, count, 8) ||
        !in.has(reflections, count, 8)) {
        return false;
    }
    group.flags = in.at<u32>(0x60);
    // Each stage's programs are together.
    const u32 firstPixel = in.at<u16>(0x40), pixels = in.at<u16>(0x42);
    for (u32 i = 0; i < count; ++i) {
        const u64 row = u64(i) * 8;
        group.programs.push_back({in.at<u32>(keys + row + 4), in.at<u32>(keys + row),
                                  in.at<u64>(shaders + row), in.at<u64>(reflections + row),
                                  i >= firstPixel && i - firstPixel < pixels});
    }
    return true;
}

bool readShaderReflection(const Bytes& in, const Bytes& shader, ShaderReflection& out) {
    const u64 buffers = in.at<u64>(0), textures = in.at<u64>(8);
    const u32 bufferCount = in.at<u8>(0x3C), textureCount = in.at<u8>(0x3D);
    if (!in.has(0, 0x3F) || !in.has(buffers, bufferCount, 32) || !in.has(textures, textureCount, 8)) {
        return false;
    }
    for (u32 i = 0; i < bufferCount; ++i) {
        const u64 row = buffers + u64(i) * 32;
        const u64 constants = row + in.at<u32>(row); // from the row itself
        const u32 count = in.at<u16>(row + 0x1A);
        if (!in.has(constants, count, 12)) {
            return false;
        }
        ShaderReflection::Buffer& buffer = out.buffers.emplace_back();
        buffer.id = in.at<u64>(row + 0x10);
        buffer.size = in.at<u16>(row + 0x18);
        buffer.reg = in.at<u32>(row + 0x1C);
        for (u32 c = 0; c < count; ++c) {
            const u64 at = constants + u64(c) * 12;
            buffer.constants.push_back(
                {in.at<u32>(at), in.at<u16>(at + 6), in.at<u16>(at + 4), in.at<u32>(at + 8)});
        }
    }
    // The program lists its own in the same order, by a bank and a place in it.
    constexpr u32 kMaterialBank = 0x38, kMaterialBankShort = 0x40, kFirstMaterial = 55;
    const u64 registers = shader.at<u64>(0x18), samplers = shader.at<u64>(0x20);
    const bool known = shader.at<u8>(0x29) == textureCount && shader.has(registers, textureCount, 6);
    for (u32 i = 0; i < textureCount; ++i) {
        const u64 row = textures + u64(i) * 8;
        ShaderReflection::Texture& texture = out.textures.emplace_back();
        texture.slot = in.at<u32>(row);
        texture.type = in.at<u32>(row + 4);
        if (known) {
            const u64 at = registers + u64(i) * 6;
            const u32 bank = shader.at<u8>(at + 5);
            texture.reg = shader.at<u8>(at + 4) +
                          (bank == kMaterialBank || bank == kMaterialBankShort ? kFirstMaterial : 0);
            constexpr u8 kRaw = 16;
            texture.shape = shader.at<u8>(at + 1) == kRaw
                                ? ShaderReflection::Shape::RawBuffer
                                : static_cast<ShaderReflection::Shape>(shader.at<u8>(at + 2));
        }
    }
    const u32 samplerCount = shader.at<u8>(0x2A);
    for (u32 i = 0; shader.has(samplers, samplerCount, 4) && i < samplerCount; ++i) {
        out.samplers.push_back(shader.at<u8>(samplers + u64(i) * 4 + 2));
    }
    return true;
}

/// A shader file is a header, then a DXBC container in a gzip member with no
/// name, a few words into what that unpacks to.
bool readShaderCode(const Bytes& in, ShaderCode& out) {
    constexpr u64 kGzipHeader = 10, kGzipEnd = 8, kPrefix = 56;
    constexpr u64 kMaxRatio = 1032; // Deflate's own.
    const u64 at = in.at<u64>(112);
    const u32 packed = in.at<u32>(132), size = in.at<u32>(136);
    if (packed <= kGzipHeader + kGzipEnd || !in.has(at, packed) || in.at<u32>(at) != 0x00088B1F ||
        size > packed * kMaxRatio) {
        return false;
    }
    std::vector<u8> code = deflate_raw_decompress(
        in.sub(at + kGzipHeader, packed - kGzipHeader - kGzipEnd), size);
    if (code.size() < kPrefix + 32 || Bytes(code).at<u32>(kPrefix) != 0x43425844) { // DXBC
        return false;
    }
    code.erase(code.begin(), code.begin() + kPrefix);
    out.code = std::move(code);
    out.stage = static_cast<ShaderCode::Stage>(in.at<u8>(8));
    return true;
}

namespace {

/// The elements of a compiled program's list @p kind; nothing without one.
std::optional<std::vector<ShaderSignature::Element>> signatureList(const Bytes& code, u32 kind) {
    const u32 parts = code.at<u32>(28);
    if (!code.has(32, parts, 4)) {
        return std::nullopt;
    }
    for (u32 i = 0; i < parts; ++i) {
        const u64 part = code.at<u32>(32 + u64(i) * 4);
        const u64 list = part + 8;
        if (code.at<u32>(part) != kind) {
            continue;
        }
        const u32 count = code.at<u32>(list);
        const u64 first = list + code.at<u32>(list + 4);
        if (!code.has(first, count, 32)) {
            return std::nullopt;
        }
        std::vector<ShaderSignature::Element> out(count);
        for (u32 e = 0; e < count; ++e) {
            const u64 row = first + u64(e) * 32;
            ShaderSignature::Element& element = out[e];
            constexpr u64 kLongest = 64;
            for (u64 c = list + code.at<u32>(row + 4);
                 element.name.size() < kLongest && code.has(c, 1) && code.at<u8>(c) != 0; ++c) {
                element.name.push_back(static_cast<char>(code.at<u8>(c)));
            }
            element.index = code.at<u32>(row + 8);
            const u32 component = code.at<u32>(row + 16);
            element.component = component <= 3 ? static_cast<ShaderSignature::Component>(component)
                                               : ShaderSignature::Component::Unknown;
            element.mask = code.at<u8>(row + 24);
            element.used = code.at<u8>(row + 25);
        }
        return out;
    }
    return std::nullopt;
}

} // namespace

std::optional<ShaderSignature> shaderSignature(const Bytes& file) {
    ShaderCode shader;
    if (!readShaderCode(file, shader)) {
        return std::nullopt;
    }
    constexpr u32 kInputs = 0x31475349, kOutputs = 0x3147534F; // ISG1, OSG1
    auto inputs = signatureList(Bytes(shader.code), kInputs);
    if (!inputs) {
        return std::nullopt;
    }
    return ShaderSignature{std::move(*inputs),
                           signatureList(Bytes(shader.code), kOutputs).value_or(std::vector<ShaderSignature::Element>{})};
}

std::optional<ShaderInputs> shaderInputs(const Bytes& file) {
    const auto signature = shaderSignature(file);
    if (!signature) {
        return std::nullopt;
    }
    ShaderInputs out;
    for (const ShaderSignature::Element& input : signature->inputs) {
        // Beyond the sets, the same name is every other input's.
        if (input.name == "TEXCOORD" && input.index < kMaxUvSets && input.used != 0) {
            out.uvSets |= 1u << input.index;
        } else if (input.name == "COLOR" && input.index == 0) {
            out.color = input.used;
        }
    }
    return out;
}

} // namespace detail
} // namespace whiteout::models::ow

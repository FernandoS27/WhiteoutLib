// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// ow_format_test: the Overwatch reader over files built here, so that every
/// layout it reads is written down twice, and over broken ones.

#include <whiteout/models/ow/ow.h>

#include "../src/whiteout/common/deflate.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::models::ow;
using Catch::Approx;

namespace {

using Bytes = std::vector<u8>;

template <typename T>
void put(Bytes& out, T value) {
    const size_t at = out.size();
    out.resize(at + sizeof(T));
    std::memcpy(out.data() + at, &value, sizeof(T));
}

template <typename T>
void set(Bytes& out, size_t at, T value) {
    if (out.size() < at + sizeof(T)) {
        out.resize(at + sizeof(T));
    }
    std::memcpy(out.data() + at, &value, sizeof(T));
}

/// Appends @p data on an 8-byte boundary; its offset.
u64 append(Bytes& out, const Bytes& data) {
    out.resize((out.size() + 7) / 8 * 8);
    const u64 at = out.size();
    out.insert(out.end(), data.begin(), data.end());
    return at;
}

// ---- Structured data -------------------------------------------------------

constexpr u64 kGuidMaterial = 0x0E00000000000005ull; // 008
constexpr u64 kGuidModel = 0x0D00000000000007ull;    // 00C
constexpr u64 kGuidLook = 0x0980000000000009ull;     // 01A
constexpr u64 kGuidClip = 0x0A0000000000000Bull;     // 006
constexpr u64 kGuidCloth = 0x001000000000000Dull;    // 081

struct Field {
    u32 hash;
    Bytes value;
    bool sized = false; ///< Its size is written in the data, as arrays' are.
    bool reference = false;
};
using Object = std::vector<Field>;

Bytes bytes64(u64 value) {
    Bytes out;
    put(out, value);
    return out;
}

/// The reader's unscrambling, backwards.
u64 scramble(u64 guid, u32 field, const Bytes& header) {
    u64 crc = 0;
    for (size_t i = 0; i < 36; ++i) {
        crc ^= header[i];
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1) != 0 ? 0x95AC9329AC4BC9B5ull : 0);
        }
    }
    std::array<u8, 8> b;
    std::memcpy(b.data(), &guid, 8);
    std::swap(b[0], b[3]), std::swap(b[1], b[7]), std::swap(b[2], b[6]), std::swap(b[4], b[5]);
    std::memcpy(&guid, b.data(), 8);
    return guid ^ ~crc ^ (field | (u64(field) << 32));
}

/// Builds a file of @p objects by type. @p nested objects are what an inline
/// array's bytes were made from: see @ref array.
class StructuredBuilder {
public:
    /// An inline array of objects, for use as a field's value.
    Bytes array(const std::vector<Object>& items) {
        Bytes out;
        put(out, static_cast<u32>(items.size()));
        for (const Object& item : items) {
            write(out, item);
        }
        return out;
    }
    /// One object, likewise.
    Bytes object(const Object& item) {
        Bytes out;
        write(out, item);
        return out;
    }
    void add(u32 type, const Object& object) {
        Bytes data;
        write(data, object);
        instances_.push_back({type, std::move(data)});
    }
    /// An array of references in the dynamic data; the field @p hash.
    Field references(u32 hash, const std::vector<u64>& guids) {
        std::vector<u64> values;
        for (const u64 guid : guids) {
            values.push_back(0);
            values.push_back(0xFEEDFACE00000000ull | references_.size());
            references_.emplace_back(values.back(), std::pair(guid, hash));
        }
        Field field{hash, dynamicArray(values)};
        set(dynamic_, dynamic_.size() - 8 * values.size() - 16, static_cast<u32>(guids.size()));
        return field;
    }
    /// A plain array of 64-bit values in the dynamic data; the field's value.
    Bytes dynamicArray(const std::vector<u64>& values) {
        const u32 header = static_cast<u32>(append(dynamic_, {}));
        put(dynamic_, static_cast<u32>(values.size()));
        put(dynamic_, u32{0});
        put(dynamic_, u64{header} + 16);
        for (const u64 value : values) {
            put(dynamic_, value);
        }
        Bytes out;
        put(out, header);
        return out;
    }

    Bytes build() {
        Bytes out(36);
        u64 at = append(out, {});
        for (const auto& [type, data] : instances_) {
            put(out, type), put(out, u32{0}), put(out, i32{-1}),
                put(out, static_cast<u32>(data.size()));
        }
        set(out, 0, static_cast<u32>(instances_.size())), set(out, 4, static_cast<u32>(at));
        std::vector<u32> bagOffsets;
        for (const auto& bag : bags_) {
            bagOffsets.push_back(static_cast<u32>(append(out, {})));
            for (const auto& [hash, size] : bag) {
                put(out, hash), put(out, size);
            }
        }
        at = append(out, {});
        for (size_t i = 0; i < bags_.size(); ++i) {
            put(out, static_cast<u32>(bags_[i].size())), put(out, bagOffsets[i]);
        }
        set(out, 16, static_cast<u32>(bags_.size())), set(out, 20, static_cast<u32>(at));
        at = append(out, dynamic_);
        set(out, 24, static_cast<u32>(dynamic_.size())), set(out, 28, static_cast<u32>(at));
        set(out, 32, static_cast<u32>(append(out, {})));
        // The references are scrambled by the header, which is final only now.
        const Bytes header(out.begin(), out.begin() + 36);
        for (const auto& [type, data] : instances_) {
            out.insert(out.end(), data.begin(), data.end());
        }
        for (size_t o = 0; o + 8 <= out.size(); ++o) {
            for (const auto& [mark, reference] : references_) {
                if (std::memcmp(out.data() + o, &mark, 8) == 0) {
                    set(out, o, scramble(reference.first, reference.second, header));
                }
            }
        }
        return out;
    }

private:
    void write(Bytes& out, const Object& object) {
        std::vector<std::pair<u32, u32>> bag;
        for (const Field& field : object) {
            bag.emplace_back(field.hash, field.sized ? 0 : static_cast<u32>(field.value.size()));
        }
        put(out, static_cast<i32>(bags_.size()));
        bags_.push_back(bag);
        for (const Field& field : object) {
            if (field.sized) {
                put(out, static_cast<u32>(field.value.size()));
            }
            if (field.reference) {
                u64 guid;
                std::memcpy(&guid, field.value.data(), 8);
                const u64 mark = 0xFEEDFACE00000000ull | references_.size();
                references_.emplace_back(mark, std::pair(guid, field.hash));
                put(out, mark);
            } else {
                out.insert(out.end(), field.value.begin(), field.value.end());
            }
        }
    }

    std::vector<std::pair<u32, Bytes>> instances_;
    std::vector<std::vector<std::pair<u32, u32>>> bags_;
    std::vector<std::pair<u64, std::pair<u64, u32>>> references_;
    Bytes dynamic_;
};

Field reference(u32 hash, u64 guid) {
    return {hash, bytes64(guid), false, true};
}

Bytes lookFile() {
    StructuredBuilder b;
    const Bytes materials =
        b.array({{reference(0x33E51FDC, kGuidMaterial), {0xDC05EA3B, bytes64(77)}},
                 {{0xDC05EA3B, bytes64(78)}, reference(0x33E51FDC, kGuidMaterial + 1)}});
    b.add(0x5207484B,
          {{0x11111111, bytes64(1)},
           {0xBAFDAFBA, materials, true},
           b.references(0x33DA887B, {0x02000000000000BAull, 0x020000001000011Aull}),
           {0x22222222, bytes64(2)}});
    return b.build();
}

// ---- Models ----------------------------------------------------------------

void chunk(Bytes& out, const char* tag, u16 version, const Bytes& data) {
    const std::array<char, 4> stored{tag[3], tag[2], tag[1], tag[0]};
    for (const char c : stored) {
        put(out, c);
    }
    put(out, static_cast<u32>(data.size())), put(out, static_cast<u32>(data.size()));
    put(out, u16{0xC65C}), put(out, version);
    out.insert(out.end(), data.begin(), data.end());
}

Bytes chunkFile(const std::vector<std::tuple<const char*, u16, Bytes>>& chunks) {
    Bytes out;
    put(out, u32{0xF123456F}), put(out, u32{1}), put(out, u64{0});
    for (const auto& [tag, version, data] : chunks) {
        chunk(out, tag, version, data);
    }
    return out;
}

/// Two bones a metre apart and a cloth bone; the mesh reaches them through a
/// remap that swaps them.
Bytes skeletonChunk() {
    Bytes out(120);
    Bytes hierarchy, transforms, locals, ids, remap;
    for (const i16 parent : {i16{-1}, i16{0}, i16{1}}) {
        put(hierarchy, u32{0}), put(hierarchy, parent);
    }
    const auto transform = [](Bytes& to, f32 y) {
        for (const f32 v : {0.f, 0.f, 0.f, 1.f, 1.f, 1.f, 1.f, 0.f, 0.f, y, 0.f, 0.f}) {
            put(to, v);
        }
    };
    for (int i = 0; i < 3; ++i) {
        transform(transforms, static_cast<f32>(i)), transform(locals, i == 0 ? 0.0f : 1.0f);
    }
    put(ids, u32{0xAAAA}), put(ids, u32{0xBBBB});
    for (const u16 bone : {u16{2}, u16{1}, u16{0}}) {
        put(remap, bone);
    }
    set(out, 0, append(out, hierarchy)), set(out, 24, append(out, transforms)),
        set(out, 32, append(out, locals));
    set(out, 56, append(out, ids)), set(out, 80, append(out, remap));
    set(out, 108, u16{3}), set(out, 110, u16{2}), set(out, 112, u16{1}), set(out, 114, u16{3}),
        set(out, 116, u16{2});
    return out;
}

constexpr u64 kStreamA = 0x0C10000000000001ull, kStreamB = 0x0C10000000000002ull;

/// Six vertices in two streams and two submeshes: the detailed level draws
/// vertices 1, 2, 3 and 5, the other one 0, 1 and 5.
Bytes meshChunk(bool external, std::map<Guid, Bytes>* files = nullptr) {
    Bytes a, b;
    for (int i = 0; i < 6; ++i) {
        const f32 at = static_cast<f32>(i);
        put(a, at), put(a, at * 2), put(a, -at);
        for (const u16 bone : {u16(i % 2), u16{0}, u16{1}, u16{0}}) {
            put(a, bone);
        }
        for (const u8 weight : {u8{200}, u8{0}, u8{55}, u8{0}}) {
            put(a, weight);
        }
        for (const i8 n : {i8{0}, i8{127}, i8{0}, i8{0}, i8{127}, i8{0}, i8{0}, i8{-127}}) {
            put(b, n);
        }
        put(b, u16{0x3C00}), put(b, u16{0x3800}); // (1, 0.5)
        put(b, u32{0});                           // a vertex id, which is passed over
    }
    Bytes elements;
    const auto element = [&](u8 semantic, u8 format, u8 stream, u32 offset) {
        put(elements, semantic), put(elements, u8{0}), put(elements, format), put(elements, stream);
        put(elements, (offset << 12) | 0xABCu);
    };
    element(0, 2, 0, 0), element(4, 7, 0, 12), element(5, 8, 0, 20);
    element(1, 9, 1, 0), element(3, 9, 1, 4), element(9, 4, 1, 8), element(16, 12, 1, 12);
    Bytes indices;
    for (const u16 i : {0, 1, 2, 2, 1, 4, 0, 1, 5}) {
        put(indices, u16(i));
    }

    Bytes out(40);
    Bytes vb(96);
    set(vb, 0, u32{6}), set(vb, 8, u8{24}), set(vb, 9, u8{16}), set(vb, 10, u8{7});
    set(vb, 16, append(out, elements));
    if (external) {
        set(vb, 11, u8{0x10}), set(vb, 80, kStreamA), set(vb, 88, kStreamB);
        (*files)[kStreamA] = a, (*files)[kStreamB] = b;
    } else {
        set(vb, 80, append(out, a)), set(vb, 88, append(out, b));
    }
    Bytes ib(16);
    set(ib, 0, u32{9}), set(ib, 8, append(out, indices));
    Bytes submeshes(256);
    const auto submesh = [&](size_t at, u32 firstVertex, u32 firstIndex, u32 count, u16 flags,
                             u8 material, u8 lods) {
        set(submeshes, at + 60, firstVertex), set(submeshes, at + 64, firstIndex);
        set(submeshes, at + 96, count), set(submeshes, at + 100, count),
            set(submeshes, at + 104, u16{3});
        set(submeshes, at + 106, u16{1}), set(submeshes, at + 108, flags);
        set(submeshes, at + 119, material), set(submeshes, at + 120, lods);
        set(submeshes, at + 40, material == 0 ? ~u64{0} : u64{6});
        set(submeshes, at + 123, static_cast<u8>(material == 0 ? 4 : 7));
    };
    submesh(0, 1, 0, 6, 0x20E, 0, 1), submesh(128, 0, 6, 3, 0x22E, 1, 2);
    set(out, 0, append(out, vb)), set(out, 8, append(out, ib)),
        set(out, 16, append(out, submeshes));
    set(out, 24, u32{6}), set(out, 28, u32{2}), set(out, 32, u16{2}), set(out, 34, u8{1}),
        set(out, 35, u8{1});
    return out;
}

/// Two particles skinned to bones 1 and 0, in that order in the cloth's list;
/// the second hangs from the first and moves the cloth bone.
Bytes clothChunk(u16 moved = 2) {
    Bytes out(16);
    Bytes cloth(0x158);
    const auto table = [&]<typename T>(u32 which, const std::vector<T>& values) {
        Bytes data;
        for (const T value : values) {
            put(data, value);
        }
        set(cloth, which * 8, append(out, data));
    };
    const auto four = [](f32 first) {
        return std::vector<f32>{first, first + 1, first + 2, first + 3};
    };
    table(0, std::vector<f32>{0, 0, 0, 1, 0, -1, 0, 1}), table(1, std::vector<f32>(8, 0.5f));
    table(2, std::vector<f32>{0, 3}), table(3, std::vector<f32>{0, 0.25f}),
        table(4, std::vector<f32>{1, 0.75f});
    std::vector<f32> frames(32);
    frames[16 + 5] = 9.0f; // the second particle's second row
    table(5, frames), table(6, std::vector<u16>{0, 1}), table(7, std::vector<f32>{0, 1.5f});
    table(8, std::vector<u16>{0xFFFF, 0}), table(9, std::vector<u16>{0xFFFF, 0}),
        table(10, std::vector<u16>{1, 0});
    table(11, std::vector<f32>{1.0f, 0.0f, 0.0f, 0.0f, 0.3f, 0.1f, 0.0f, 0.0f});
    table(12, std::vector<u16>{0, 0, 0, 0, 0, 1, 0, 0}), table(13, std::vector<u16>{0xFFFF, moved});
    table(14, std::vector<u16>{0, 1, 0}), table(15, std::vector<u16>{0, 1, 1, 0}),
        table(16, std::vector<f32>{1.0f, 2.0f});
    table(17, std::vector<u16>{1, 0, 1}), table(18, std::vector<f32>{0.5f, 0.25f, 0.125f});
    table(19, std::vector<u16>{0, 1}), table(21, std::vector<u16>{1, 2, 2, 2});
    Bytes capsule, plane, binds;
    for (const f32 first : {1.0f, 5.0f, 9.0f}) {
        for (const f32 v : four(first)) {
            put(capsule, v), put(binds, v), first < 9.0f ? put(plane, v) : void();
        }
    }
    for (const f32 v : {0.1f, 0.2f, 0.3f, 0.4f}) {
        put(capsule, v);
    }
    put(capsule, u16{1}), put(capsule, u8{4}), capsule.resize(80);
    put(plane, 0.6f), put(plane, 0.7f), put(plane, u16{2}), plane.resize(48);
    binds.insert(binds.end(), binds.begin(), binds.begin() + 48);
    set(cloth, 23 * 8, append(out, capsule)), set(cloth, 24 * 8, append(out, plane)),
        set(cloth, 25 * 8, append(out, binds));
    table(26, std::vector<u16>{1, 0, 0xFFFF});
    std::memcpy(cloth.data() + 0xD8, "cape", 4);
    set(cloth, 0xF8, 2.0f);
    size_t at = 0xFC;
    for (const int count : {2, 2, 1, 1, 1, 0, 2, 0, 2, 1, 1, 3, 2, 1, 1}) {
        set(cloth, at, static_cast<u16>(count)), at += 2;
    }
    set(cloth, 0x128, kGuidCloth);
    set(out, 0, u64{1}), set(out, 8, append(out, cloth));
    return out;
}

Bytes modelFile(const Bytes& mesh, u16 meshVersion = 31, const Bytes& cloth = clothChunk()) {
    Bytes header(112), keys;
    put(keys, u64{77}), put(keys, u64{78});
    set(header, 8, append(header, keys)), set(header, 104, u16{2});
    Bytes parts;
    put(parts, u32{0xA0}), put(parts, u32{0xBA}), put(parts, u32{0x1000011A});
    set(header, 0, append(header, parts)), set(header, 106, u8{3});

    StructuredBuilder b;
    Bytes place, turn;
    put(place, 1.0f), put(place, 2.0f), put(place, 3.0f);
    put(turn, 0.0f), put(turn, 1.0f), put(turn, 0.0f), put(turn, 0.0f);
    b.add(0xCB79EE74, {{0xEDF0511C, bytes64(0x0F40000000000011ull)},
                       {0xFF592924, bytes64(0x123400000000BBBBull)},
                       {0x7DC1550F, place},
                       {0xAF9D3A0C, turn}});
    const Bytes data = b.build();
    Bytes structured(16);
    set(structured, 8, static_cast<u64>(data.size())), set(structured, 0, append(structured, data));
    return chunkFile({{"MDLC", 357, header},
                      {"MRNM", meshVersion, mesh},
                      {"mskl", 32, skeletonChunk()},
                      {"CLTH", 25, cloth},
                      {"MSTU", 2, structured}});
}

// ---- Clips -----------------------------------------------------------------

/// The smallest-three words of @p q, whose largest component is w and positive.
void putRotation6(Bytes& out, const Quaternion& q) {
    const auto part = [](f32 v, f32 half) {
        return static_cast<u32>(std::lround(v / 1.41421356f * (half * 2) + half));
    };
    put(out, static_cast<u16>(part(q.x, 0x4000) | 0x8000)); // the axis, 3, in two spare bits
    put(out, static_cast<u16>(part(q.y, 0x4000) | 0x8000));
    put(out, static_cast<u16>(part(q.z, 0x8000)));
}
void putRotation8(Bytes& out, const Quaternion& q) {
    const auto part = [](f32 v, f32 half) {
        return static_cast<u32>(std::lround(v / 0.70710678f * half + half));
    };
    const u32 a = part(q.x, 0x100000), b = part(q.y, 0x80000), c = part(q.z, 0x100000);
    put(out, static_cast<u16>(a >> 5)), put(out, static_cast<u16>(b >> 4)),
        put(out, static_cast<u16>(c >> 5));
    put(out, static_cast<u16>((3u << 14) | ((c & 31) << 9) | ((b & 15) << 5) | (a & 31)));
}

const Quaternion kTurn{0.6f * 0.5f, -0.3f, 0.2f, std::sqrt(1.0f - 0.09f - 0.09f - 0.04f)};

/// Two tracks, one in each set of encodings, over @p frames frames.
Bytes clipFile(u16 frames) {
    Bytes out(0x78);
    set(out, 0, u8{4}), set(out, 1, u8{0x20}), set(out, 2, u16{3}), set(out, 0x0C, frames),
        set(out, 0x0E, u16{30});
    set(out, 0x14, static_cast<f32>(frames) / 30.0f), set(out, 0x1C, 30.0f);
    Bytes ids;
    put(ids, u32{0xBBBB}), put(ids, u32{0xAAAA}), put(ids, u32{0xCCCC});
    set(out, 0x38, append(out, ids));
    set(out, 0x28, u64{0x0710000000000001ull});
    const u64 tracks = append(out, Bytes(96));
    set(out, 0x70, tracks);
    const auto times = [&](std::vector<u16> keys) {
        Bytes t;
        for (const u16 key : keys) {
            frames <= 255 ? put(t, static_cast<u8>(key)) : put(t, key);
        }
        return append(out, t);
    };
    const auto place = [&](u32 track, u32 part, u32 count, u64 timeAt, u64 valueAt) {
        const u64 at = tracks + track * 32;
        set(out, at + part * 2, static_cast<u16>(count));
        set(out, at + 8 + part * 4,
            static_cast<i32>((static_cast<i64>(timeAt) - static_cast<i64>(at)) / 4));
        set(out, at + 20 + part * 4,
            static_cast<i32>((static_cast<i64>(valueAt) - static_cast<i64>(at)) / 4));
    };
    Bytes scales, halves, floats, narrow, wide, wideScale;
    // 1, 1/2 and 1/4 and in each one part in 32768 more.
    for (const u16 v : {u16(1024), u16(512), u16(256), u16(1 << 10 | 1 << 5 | 1)}) {
        put(wideScale, v);
    }
    for (const u16 v : {1024, 2048, 512}) {
        put(scales, u16(v));
    }
    // 32, 16 and -8 over 32, the first with its lowest extra bit set.
    put(halves, u16{0x5000}), put(halves, u16{0x4C00}), put(halves, u16{0xC800}),
        put(halves, u16{1u << 5}), put(halves, u16{0});
    for (const f32 v : {0.f, 0.f, 0.f, 1.f, 2.f, 3.f}) {
        put(floats, v);
    }
    putRotation6(narrow, Quaternion{0, 0, 0, 1}), putRotation6(narrow, kTurn);
    putRotation8(wide, kTurn);
    const std::vector<u16> ends{0, frames};
    u64 t = times({0}), v = append(out, scales);
    place(0, 0, 1, t, v);
    t = times({0}), v = append(out, halves);
    place(0, 1, 1, t, v);
    t = times(ends), v = append(out, narrow);
    place(0, 2, 2, t, v);
    t = times(ends), v = append(out, floats);
    place(1, 1, 2, t, v);
    t = times({0}), v = append(out, wide);
    place(1, 2, 1, t, v);
    set(out, tracks + 32 + 6, u16{0x600});
    t = times({0}), v = append(out, wideScale);
    place(2, 0, 1, t, v);
    set(out, tracks + 64 + 6, u16{0x100});
    return out;
}

/// Three bones over 40 frames in the second encoding: @p words is its stream.
Bytes streamClipFile(const std::vector<u16>& words) {
    Bytes out(0x80);
    set(out, 1, u8{0xBC}), set(out, 2, u16{3}), set(out, 0x0C, u16{40}), set(out, 0x14, 2.0f),
        set(out, 0x1C, 20.0f);
    Bytes ids, stream;
    put(ids, u32{0xA}), put(ids, u32{0xB}), put(ids, u32{0xC});
    set(out, 0x38, append(out, ids));
    for (const u16 word : words) {
        put(stream, word);
    }
    set(out, 0x78, append(out, stream));
    return out;
}
constexpr u16 op(u32 code, u32 bone) {
    return static_cast<u16>((code << 11) | bone);
}

/// @p inside, of @p tag, after @p own bytes of the chunk it belongs to.
Bytes nested(Bytes own, const char* tag, const Bytes& inside, u32 innerOwn) {
    const size_t at = own.size();
    chunk(own, tag, 0, inside);
    set(own, at + 8, innerOwn);
    return own;
}

void checkClose(const Quaternion& a, const Quaternion& b, f32 within) {
    CHECK(a.x == Approx(b.x).margin(within));
    CHECK(a.y == Approx(b.y).margin(within));
    CHECK(a.z == Approx(b.z).margin(within));
    CHECK(a.w == Approx(b.w).margin(within));
}

/// A shader file whose inputs are a position and one `TEXCOORD` for each of
/// @p used, read when it is true.
Bytes shaderFile(const std::vector<bool>& used) {
    constexpr size_t kPrefix = 56, kList = 36 + 8;
    Bytes code(32);
    set(code, 0, u32(0x43425844)); // DXBC
    set(code, 28, u32(1)), set(code, 32, u32(36));
    set(code, 36, u32(0x31475349)); // ISG1
    const u32 count = u32(used.size()) + 1, names = 8 + count * 32;
    set(code, kList, count), set(code, kList + 4, u32(8));
    for (u32 i = 0; i < count; ++i) {
        const size_t input = kList + 8 + i * 32;
        set(code, input + 4, i == 0 ? names : names + 12), set(code, input + 8, i == 0 ? 0u : i - 1);
        set(code, input + 24, u8(3)), set(code, input + 25, u8(i == 0 || used[i - 1] ? 3 : 0));
    }
    std::memcpy((code.resize(kList + names + 21), code.data() + kList + names),
                "SV_Position\0TEXCOORD", 21);
    code.insert(code.begin(), kPrefix, u8(0));

    const Bytes packed = zlib_compress(code); // Two bytes, what deflate made, and four.
    Bytes file(148);
    set(file, 112, u64(file.size())), set(file, 132, u32(packed.size() - 6 + 18)),
        set(file, 136, u32(code.size()));
    put(file, u32(0x00088B1F)), put(file, u32(0)), put(file, u16(0));
    file.insert(file.end(), packed.begin() + 2, packed.end() - 4);
    put(file, u32(0)), put(file, u32(code.size()));
    return file;
}

/// Every way to parse @p bytes, for the ones that must only not crash.
void parseEverything(const Bytes& bytes) {
    Parser parser;
    const FetchFile none = [](Guid) { return Bytes{}; };
    (void)parser.parseModel(bytes, none), (void)parser.parseSkeleton(bytes),
        (void)parser.parseLook(bytes);
    (void)parser.parseMaterial(bytes), (void)parser.parseMaterialData(bytes),
        (void)parser.parseClip(bytes);
    (void)parser.parseEntity(bytes), (void)parser.parseBlendTreeSet(bytes),
        (void)parser.parseHero(bytes);
    (void)parser.parseSkin(bytes), (void)parser.parseUnlock(bytes);
    (void)parser.parseMapHeader(bytes);
    (void)parser.parseClipEffect(bytes), (void)parser.parseClothSettings(bytes);
    (void)parser.parseMap(bytes), (void)parser.parseEnvironment(bytes);
    (void)parser.parseShaderGroup(bytes), (void)parser.parseShaderUvSets(bytes);
    (void)parser.parseText(bytes), (void)Parser::isModel(bytes);
}

} // namespace

TEST_CASE("OW GUIDs carry their type", "[ow]") {
    CHECK(assetType(kGuidModel) == AssetType::Model);
    CHECK(assetType(kGuidMaterial) == AssetType::Material);
    CHECK(assetType(kGuidLook) == AssetType::Look);
    CHECK(assetType(kGuidClip) == AssetType::Animation);
    CHECK(assetType(0) == AssetType::None);
    CHECK(assetIndex(kGuidClip) == 0xB);

    CHECK(assetPath(kGuidModel) == "contentmanifestfiles\\windows-rdev\\0d00000000000007");
    CHECK(textPath(1, "enus") ==
          "contentmanifestfiles\\windows-rdev\\enus\\text\\0000000000000001");
    CHECK(guidOfPath(assetPath(kGuidLook)) == kGuidLook);
    CHECK(guidOfPath("a/b/0D00000000000007.model") == kGuidModel);
    CHECK(guidOfPath("0D0000000000000.model") == 0);
    CHECK(guidOfPath("contentmanifestfiles\\readme_here_now.txt") == 0);
}

TEST_CASE("OW materials give their textures and constants", "[ow]") {
    Bytes material(116);
    set(material, 0, u64(1)), set(material, 24, u64(3)),
        set(material, 112, u32(Material::kBlended));
    Parser parser;
    const auto read = parser.parseMaterial(material);
    REQUIRE(read);
    CHECK(read->shaderGroup == 1);
    CHECK(read->data == 3);
    CHECK(read->state == Material::kBlended);

    Bytes data(144);
    set(data, 0, u64(80)), set(data, 16, u64(64)), set(data, 56, u16(3)), set(data, 60, u8(1));
    set(data, 64, u64(9)), set(data, 72, slots::kBaseColor);
    set(data, 80, constants::kUvScale), set(data, 84, u16(24)),
        set(data, 86, u16(8)); // at 104, from the record
    set(data, 88, constants::kEmissiveScale), set(data, 92, u16(24)), set(data, 94, u16(4));
    set(data, 96, u32(5)), set(data, 100, u16(4000)), set(data, 102, u16(4)); // outside the file
    set(data, 104, 2.0f), set(data, 108, 3.0f), set(data, 112, 10.0f);
    const auto values = parser.parseMaterialData(data);
    REQUIRE(values);
    CHECK(values->texture(slots::kBaseColor) == 9);
    CHECK(values->texture(slots::kNormal) == 0);
    const Constant* scale = values->constant(constants::kUvScale);
    REQUIRE(scale);
    CHECK(scale->size == 2);
    CHECK(scale->value[1] == 3.0f);
    REQUIRE(values->constant(constants::kEmissiveScale));
    CHECK(values->constant(constants::kEmissiveScale)->value[0] == 10.0f);
    CHECK(values->constant(5) == nullptr);
}

TEST_CASE("OW shaders say which UV sets they read", "[ow]") {
    Bytes group(128);
    set(group, 100, u32(2)), set(group, 104, u64(112));
    set(group, 112, u64(7)), set(group, 120, u64(8));
    Parser parser;
    const auto shaders = parser.parseShaderGroup(group);
    REQUIRE(shaders);
    CHECK(shaders->shaders == std::vector<Guid>{7, 8});
    set(group, 100, u32(3));
    CHECK_FALSE(parser.parseShaderGroup(group));

    CHECK(parser.parseShaderUvSets(shaderFile({true, false})) == 1u);
    CHECK(parser.parseShaderUvSets(shaderFile({false, true})) == 2u);
    // The fourth is no UV set.
    CHECK(parser.parseShaderUvSets(shaderFile({true, false, true, true})) == 5u);
    CHECK(parser.parseShaderUvSets(shaderFile({})) == 0u);

    Bytes broken = shaderFile({true});
    set(broken, 136, u32(0xFFFFFFFF)); // More than deflate can make of it.
    CHECK_FALSE(parser.parseShaderUvSets(broken));
    CHECK_FALSE(parser.parseShaderUvSets(Bytes(200)));
}

TEST_CASE("OW structured data finds fields by hash", "[ow]") {
    Parser parser;
    const auto look = parser.parseLook(lookFile());
    REQUIRE(look);
    REQUIRE(look->entries.size() == 2);
    CHECK(look->find(77) == kGuidMaterial);
    CHECK(look->find(78) == kGuidMaterial + 1); // its fields are in the other order
    CHECK(look->find(79) == 0);
    CHECK(look->shownParts == std::vector<u32>{0xBA, 0x1000011A});

    StructuredBuilder b;
    const Bytes children =
        b.array({{reference(0x436BEFE6, 0x0C80000000000033ull), reference(0x2D3CDFA9, 0x44),
                   reference(0x49F782CE, 0x55), Field{0x2263EA37, Bytes{1}}},
                  {}});
    b.add(0x01010101, {{0xF29E4995, children, true}});
    b.add(0x191835F9, {reference(0x9297ADB4, kGuidLook), reference(0x2D124BE2, kGuidModel)});
    const auto entity = parser.parseEntity(b.build());
    REQUIRE(entity);
    CHECK(entity->model == kGuidModel);
    CHECK(entity->look == kGuidLook);
    CHECK(entity->blendTreeSet == 0);
    REQUIRE(entity->children.size() == 2);
    CHECK(entity->children[0].entity == 0x0C80000000000033ull);
    CHECK(entity->children[0].hardpoint == 0x44);
    CHECK(entity->children[0].identifier == 0x55);
    CHECK(entity->children[0].startsHidden);
    CHECK(entity->children[1].entity == 0);
    CHECK_FALSE(entity->children[1].startsHidden);

    StructuredBuilder s;
    s.add(0x02020202,
          {{0xE1FA44F9, s.dynamicArray({kGuidClip, kGuidModel, kGuidClip, kGuidClip + 1})}});
    const auto set = parser.parseBlendTreeSet(s.build());
    REQUIRE(set);
    CHECK(set->clips == std::vector<Guid>{kGuidClip, kGuidClip + 1});

    StructuredBuilder h;
    h.add(0x03030303, {reference(0x0EDCE350, 0x0DE0000000000001ull), reference(0x950BBA06, 5),
                       reference(0xAC91BECC, 6), reference(0x485AA39C, 7)});
    const auto hero = parser.parseHero(h.build());
    REQUIRE(hero);
    CHECK(hero->name == 0x0DE0000000000001ull);
    CHECK(hero->entity == 5);
    CHECK(hero->otherEntities == std::vector<Guid>{6});
    CHECK(hero->playable);

    StructuredBuilder u;
    u.add(0x04040404, {reference(0xB48F1D22, 0x0DE0000000000002ull), reference(0x4C167404, 8),
                       reference(0xF76EE871, 0x0400000000000009ull)});
    const auto unlock = parser.parseUnlock(u.build());
    REQUIRE(unlock);
    CHECK(unlock->name == 0x0DE0000000000002ull);
    CHECK(unlock->theme == 8);
    CHECK(unlock->charm == 0);
    CHECK(unlock->souvenir == 0x0400000000000009ull);

    StructuredBuilder t;
    t.add(0x05050505, {Field{0x16051DC7, bytes64(0x02E000000000013Bull)}, reference(0x02F889AE, 0x0A500000000049A7ull)});
    const auto skin = parser.parseSkin(t.build());
    REQUIRE(skin);
    CHECK(skin->hero == 0x02E000000000013Bull);
    CHECK(skin->base == 0x0A500000000049A7ull);

    StructuredBuilder m;
    const Bytes variants = m.array({{reference(0x364ADD04, 0x0800010000000011ull)},
                                    {},
                                    {reference(0x364ADD04, 0x0800010000000010ull)}});
    m.add(0x02514B6A, {reference(0x5DB91CE2, 0x0DE0000000000003ull),
                       reference(0x364ADD04, 0x0800010000000010ull), Field{0x78715D57, variants, true}});
    const auto header = parser.parseMapHeader(m.build());
    REQUIRE(header);
    CHECK(header->name == 0x0DE0000000000003ull);
    CHECK(header->maps == std::vector<Guid>{0x0800010000000010ull, 0x0800010000000011ull});
}

TEST_CASE("OW models decode to the vertices they draw", "[ow]") {
    const bool external = GENERATE_COPY(false, true);
    CAPTURE(external);
    std::map<Guid, Bytes> files;
    const Bytes bytes = modelFile(meshChunk(external, &files));
    CHECK(Parser::isModel(bytes));
    Parser parser;
    const auto model = parser.parseModel(bytes, [&](Guid guid) { return files[guid]; });
    REQUIRE(model);
    CHECK_FALSE(parser.hasIssues());
    CHECK(model->materialKeys == std::vector<u64>{77, 78});
    CHECK(model->mostDetailed() == 1);
    REQUIRE(model->submeshes.size() == 2);

    const Submesh& mesh = model->submeshes[0];
    CHECK(mesh.lods == 1);
    CHECK(model->partIds == std::vector<u32>{0xA0, 0xBA, 0x1000011A});
    CHECK(model->partsOf(mesh).empty());
    CHECK(model->partsOf(model->submeshes[1]) == std::vector<u32>{0xBA, 0x1000011A});
    CHECK_FALSE(mesh.prop());
    CHECK(model->submeshes[1].prop());
    CHECK_FALSE(mesh.overlay());
    // Indices 0, 1, 2 and 4 from vertex 1 on.
    REQUIRE(mesh.positions.size() == 4);
    CHECK(mesh.positions[0].x == 1.0f);
    CHECK(mesh.positions[3].x == 5.0f);
    CHECK(mesh.positions[3].z == -5.0f);
    CHECK(mesh.indices == std::vector<u32>{0, 1, 2, 2, 1, 3});
    CHECK(mesh.normals[0].y == 1.0f);
    CHECK(mesh.tangents[0].w == -1.0f);
    CHECK(mesh.uvs[0][2].x == 1.0f);
    CHECK(mesh.uvs[0][2].y == 0.5f);
    CHECK(mesh.uvs[1].empty());
    CHECK(mesh.colors.empty());
    // Vertex 1 has lane 1 and vertex 2 lane 0, each past the submesh's bone
    // offset of 1 and through a remap of {2, 1, 0}.
    REQUIRE(mesh.influences.size() == 4);
    CHECK(mesh.influences[0].bones[0] == 0);
    CHECK(mesh.influences[1].bones[0] == 1);
    CHECK(mesh.influences[0].weights[0] == Approx(200.0 / 255.0));
    CHECK(mesh.influences[0].weights[2] == Approx(55.0 / 255.0));
    CHECK(model->submeshes[1].overlay());
    CHECK(model->submeshes[1].material == 1);

    REQUIRE(model->skeleton.bones.size() == 3);
    CHECK(model->skeleton.find(0xBBBB) == 1u);
    CHECK_FALSE(model->skeleton.find(0xCCCC));
    CHECK(model->skeleton.bones[2].cloth);
    CHECK_FALSE(model->skeleton.bones[2].id);
    CHECK(model->skeleton.bones[2].parent == 1);
    CHECK(model->skeleton.bones[2].world.translation.y == 2.0f);
    CHECK(model->skeleton.bones[2].local.translation.y == 1.0f);
    // The particle that moves the cloth bone hangs from both others, by weights
    // the file leaves at 0.4 together.
    const ClothHold& hold = model->skeleton.bones[2].hold;
    CHECK(hold.bones[0] == 1);
    CHECK(hold.bones[1] == 0);
    CHECK(hold.weights[0] == Approx(0.75f));
    CHECK(hold.weights[1] == Approx(0.25f));
    CHECK(model->skeleton.bones[1].hold.weights[0] == 0.0f);

    REQUIRE(model->cloths.size() == 1);
    const Cloth& cloth = model->cloths[0];
    CHECK(cloth.name == "cape");
    CHECK(cloth.settings == kGuidCloth);
    CHECK(cloth.density == 2.0f);
    CHECK(cloth.particleCount == 2);
    CHECK(cloth.heldCount == 1);
    CHECK(cloth.levelCount == 1);
    REQUIRE(cloth.particles.size() == 2);
    const Cloth::Particle& particle = cloth.particles[1];
    CHECK(particle.rest.y == -1.0f);
    CHECK(particle.attachNormal.w == 0.5f);
    CHECK(particle.inverseMass == 3.0f);
    CHECK(particle.density == 0.25f);
    CHECK(particle.pullWeight == 0.75f);
    CHECK(particle.frame[1].y == 9.0f);
    CHECK(particle.level == 1);
    CHECK(particle.tetherLength == 1.5f);
    CHECK(particle.parent == 0);
    CHECK(particle.tetherRoot == 0);
    CHECK(cloth.particles[0].neighbour == 1);
    CHECK(particle.holders[1] == 1);
    CHECK(particle.weights[1] == 0.1f);
    CHECK(particle.drives == 2);
    CHECK(cloth.particles[0].drives == Cloth::kNone);
    CHECK(cloth.triangles == std::vector<std::array<u16, 3>>{{0, 1, 0}});
    REQUIRE(cloth.links.size() == 2);
    CHECK(cloth.links[1].a == 1);
    CHECK(cloth.links[1].length == 2.0f);
    REQUIRE(cloth.bends.size() == 1);
    CHECK(cloth.bends[0].particles[1] == 0);
    CHECK(cloth.bends[0].weights[2] == 0.125f);
    CHECK(cloth.phases[0].size() == 1);
    CHECK(cloth.phases[1].empty());
    REQUIRE(cloth.phases[2].size() == 2);
    CHECK(cloth.phases[2][0].begin == 1);
    CHECK(cloth.phases[2][0].end == 2);
    REQUIRE(cloth.capsules.size() == 1);
    CHECK(cloth.capsules[0].rotation.x == 5.0f);
    CHECK(cloth.capsules[0].scale.w == 12.0f);
    CHECK(cloth.capsules[0].radii[1] == 0.2f);
    CHECK(cloth.capsules[0].length == 0.3f);
    CHECK(cloth.capsules[0].friction == 0.4f);
    CHECK(cloth.capsules[0].bone == 1);
    CHECK(cloth.capsules[0].mode == 4);
    REQUIRE(cloth.planes.size() == 1);
    CHECK(cloth.planes[0].push == 0.6f);
    CHECK(cloth.planes[0].bone == 2);
    CHECK(cloth.bones == std::vector<u16>{1, 0});
    REQUIRE(cloth.binds.size() == 2);
    CHECK(cloth.binds[1].translation.x == 1.0f);
    CHECK(cloth.binds[1].rotation.x == 5.0f);
    CHECK(cloth.binds[1].scale.x == 9.0f);

    REQUIRE(model->hardpoints.size() == 1);
    CHECK(model->hardpoints[0].id == 0x0F40000000000011ull);
    CHECK(model->hardpoints[0].bone == 1u);
    CHECK(model->hardpoints[0].position.z == 3.0f);
    CHECK(model->hardpoints[0].rotation.y == 1.0f);

    const auto detailed =
        parser.parseModel(bytes, [&](Guid guid) { return files[guid]; }, kMostDetailed);
    REQUIRE(detailed);
    CHECK(detailed->submeshes.size() == 1);
}

TEST_CASE("OW models pick the level with the most triangles", "[ow]") {
    Parser parser;
    Bytes mesh = meshChunk(false);
    // The first submesh moves from level 0 to level 1, where the second is, and
    // the second becomes the one that every level shares.
    u64 rows;
    std::memcpy(&rows, mesh.data() + 16, 8);
    set(mesh, rows + 120, u8{2}), set(mesh, rows + 128 + 120, u8{7});
    const auto model = parser.parseModel(modelFile(mesh), {}, kMostDetailed);
    REQUIRE(model);
    CHECK(model->submeshes.size() == 2);
    CHECK(model->mostDetailed() == 2);
}

TEST_CASE("OW entities name either kind of model", "[ow]") {
    constexpr u64 kModel = 0x0D00000000000001ull, kLook = 0x0980000000000001ull;
    constexpr u64 kHeroModel = 0x0E88000000000001ull, kHeroLook = 0x0188000000000001ull;
    CHECK(assetType(kHeroModel) == AssetType::HeroModel);
    CHECK(assetType(kHeroLook) == AssetType::HeroLook);
    const Field model = reference(0x2D124BE2, kModel), look = reference(0x9297ADB4, kLook);
    const Field heroModel = reference(0xF5ADE169, kHeroModel),
                heroLook = reference(0xEE77FFF9, kHeroLook);
    const auto parse = [](const Object& component) {
        StructuredBuilder b;
        b.add(0x73BB2F3A, {{0x11111111, bytes64(1)}});
        b.add(0x191835F9, component);
        Parser parser;
        const auto entity = parser.parseEntity(b.build());
        REQUIRE(entity);
        return std::pair(entity->model, entity->look);
    };
    CHECK(parse({model, look}) == std::pair(kModel, kLook));
    CHECK(parse({heroModel, heroLook}) == std::pair(kHeroModel, kHeroLook));
    CHECK(parse({model, look, heroModel, heroLook}) == std::pair(kModel, kLook));
    CHECK(parse({look, heroModel, heroLook}) == std::pair(kHeroModel, kHeroLook));
    CHECK(parse({model, heroModel, heroLook}) == std::pair(kHeroModel, kHeroLook));
}

TEST_CASE("OW models say what they cannot read", "[ow]") {
    Parser parser;
    std::map<Guid, Bytes> files;
    const auto model = parser.parseModel(modelFile(meshChunk(true, &files)));
    REQUIRE(model); // the skeleton and the rest are still of use
    CHECK(model->submeshes.empty());
    CHECK(parser.getIssues().size() == 2);

    // A cloth that makes no sense leaves the model whole.
    const auto torn = parser.parseModel(modelFile(meshChunk(false), 31, clothChunk(1)));
    REQUIRE(torn);
    CHECK(torn->submeshes.size() == 2);
    REQUIRE(parser.getIssues().size() == 1);
    CHECK(parser.getIssues()[0] == "cloth: a particle moves a bone that is not cloth");

    CHECK_FALSE(parser.parseModel(modelFile(meshChunk(false), 32)));
    REQUIRE(parser.hasIssues());
    CHECK(parser.getIssues()[0] == "MRNM chunk is version 32, not 31");
    CHECK_FALSE(parser.parseModel(Bytes(64)));
    CHECK_FALSE(parser.parseSkeleton(chunkFile({{"MDLC", 357, Bytes(112)}})));
    CHECK(parser.parseSkeleton(chunkFile({{"mskl", 32, skeletonChunk()}})));
}

TEST_CASE("OW clips decode every key encoding", "[ow]") {
    const u16 frames = GENERATE(u16{60}, u16{255}, u16{256}, u16{900}); // one byte a key, then two
    CAPTURE(frames);
    Parser parser;
    const auto clip = parser.parseClip(clipFile(frames));
    REQUIRE(clip);
    CHECK(clip->info.additive);
    CHECK(clip->info.fullBody);
    CHECK(clip->info.frameCount == frames);
    CHECK(clip->info.effect == 0x0710000000000001ull);
    REQUIRE(clip->tracks.size() == 3);

    const Track& packed = clip->tracks[0];
    CHECK(packed.boneId == 0xBBBB);
    const TrackSample start = sample(packed, 0.0f);
    CHECK(start.scale->y == 2.0f);
    CHECK(start.scale->z == 0.5f);
    CHECK(start.translation->x == Approx(1.0f + 1.0f / 2097152.0f).epsilon(1e-8)); // the extra bit
    CHECK(start.translation->x > 1.0f);
    CHECK(start.translation->y == 0.5f);
    CHECK(start.translation->z == -0.25f);
    checkClose(*start.rotation, {0, 0, 0, 1}, 1e-4f);
    checkClose(*sample(packed, frames).rotation, kTurn, 1e-4f);
    checkClose(*sample(packed, frames + 100.0f).rotation, kTurn, 1e-4f);
    const Quaternion half = *sample(packed, frames * 0.5f).rotation;
    CHECK(half.x * half.x + half.y * half.y + half.z * half.z + half.w * half.w == Approx(1.0f));
    CHECK(half.x == Approx(kTurn.x * 0.5f).margin(0.02f));

    const Track& wide = clip->tracks[1];
    CHECK_FALSE(sample(wide, 0.0f).scale);
    CHECK(sample(wide, frames * 0.5f).translation->z == Approx(1.5f));
    checkClose(*sample(wide, 3.0f).rotation, kTurn, 1e-6f);

    const Vector3f scale = *sample(clip->tracks[2], 3.0f).scale;
    CHECK(scale.x == 1.0f + 1.0f / 32768.0f);
    CHECK(scale.y == 0.5f + 1.0f / 32768.0f);
    CHECK(scale.z == 0.25f + 1.0f / 32768.0f);
}

TEST_CASE("OW clips of one stream decode to the same tracks", "[ow]") {
    Bytes turn6, turn8;
    putRotation6(turn6, kTurn), putRotation8(turn8, kTurn);
    const auto word = [](const Bytes& bytes, size_t i) {
        return static_cast<u16>(bytes[i * 2] | (bytes[i * 2 + 1] << 8));
    };
    std::vector<u16> words;
    const auto block = [&](u16 frame, const std::vector<u16>& operations) {
        words.push_back(frame), words.push_back(static_cast<u16>(operations.size()));
        words.insert(words.end(), operations.begin(), operations.end());
    };
    std::vector<u16> first{op(4, 0), op(5, 0), op(6, 0)};
    // Bone 1: a scale and 10 frames on another, a position in three halves.
    first.insert(first.end(), {op(7, 1), 1024, 2048, 512, op(0, 10), 2048, 2048, 512});
    first.insert(first.end(), {op(9, 1), 0x5000, 0x4C00, 0xC800, 1u << 5, 0});
    // Bone 2: both encodings of a turn, the later one at frame 20, and a wide scale.
    first.insert(first.end(), {op(8, 2), word(turn6, 0), word(turn6, 1), word(turn6, 2)});
    first.insert(first.end(), {op(16 + 11, 2), 20, word(turn8, 0), word(turn8, 1), word(turn8, 2),
                               word(turn8, 3)});
    first.insert(first.end(), {op(10, 2), 1024, 512, 256, 1 << 10 | 1 << 5 | 1});
    block(0, first);
    // Later: bone 1 keeps its place up to here, then moves to (1, 2, 3).
    block(30, {op(3, 1), op(16 + 12, 1), 40, 0x3F80, 0, 0x4000, 0, 0x4040, 0, op(16 + 1, 1), 35});
    words.push_back(0), words.push_back(0);

    Parser parser;
    const auto clip = parser.parseClip(streamClipFile(words));
    REQUIRE(clip);
    CHECK(clip->info.duration == 2.0f);
    CHECK(clip->info.fullBody);
    REQUIRE(clip->tracks.size() == 3);
    CHECK(clip->tracks[2].boneId == 0xC);
    const TrackSample none = sample(clip->tracks[0], 5.0f);
    CHECK(none.scale->x == 1.0f);
    CHECK(none.rotation->w == 1.0f);
    CHECK(none.translation->x == 0.0f);

    const Track& moving = clip->tracks[1];
    CHECK(moving.scale.frames == std::vector<u16>{0, 10, 35});
    CHECK(sample(moving, 5.0f).scale->x == 1.5f);
    CHECK(sample(moving, 35.0f).scale->x == 2.0f);
    CHECK(moving.translation.frames == std::vector<u16>{0, 30, 40});
    CHECK(sample(moving, 30.0f).translation->y == 0.5f);
    CHECK(sample(moving, 35.0f).translation->y == 1.25f);
    CHECK(sample(moving, 40.0f).translation->z == 3.0f);
    CHECK(moving.rotation.empty());

    const Track& turning = clip->tracks[2];
    checkClose(turning.rotation.values[0], kTurn, 1e-4f);
    checkClose(turning.rotation.values[1], kTurn, 1e-6f);
    CHECK(turning.rotation.frames == std::vector<u16>{0, 20});
    CHECK(turning.scale.values[0].y == 0.5f + 1.0f / 32768.0f);

    // Keys must go forward, a block must end with an operation, and a bone be one
    // of the clip's.
    for (const std::vector<u16>& broken :
         {std::vector<u16>{0, 1, op(4, 3)}, {0, 2, op(4, 0), op(4, 0)}, {0, 2, op(7, 0), 1024},
          {0, 1, op(1, 0)}, {0, 1, op(13, 0)}, {5, 1, op(4, 0), 5, 1, op(5, 0)},
          {0, 1, op(0, 3)}, {0, 2, op(16 + 4, 0), 41}}) {
        CHECK_FALSE(parser.parseClip(streamClipFile(broken)));
    }
}

TEST_CASE("OW clip effects say what the children play", "[ow]") {
    const auto part = [](const std::vector<f32>& starts, u64 clip, u64 child, u8 action) {
        Bytes command(0x40), when(0x70);
        set(command, 0x00, clip), set(command, 0x10, child), set(command, 0x20, action),
            set(command, 0x23, u8{0x80});
        set(when, 0x66, static_cast<u8>(starts.size()));
        if (!starts.empty()) {
            set(when, 0x00, u64{0x70});
        }
        for (const f32 start : starts) {
            put(when, start);
        }
        const auto own = static_cast<u32>(when.size());
        return std::pair(nested(when, "ECEC", command, 0x40), own);
    };
    Bytes effect(0x90);
    for (const auto& [bytes, own] :
         {part({0.0f, 1.5f}, kGuidClip, 0x55, 4), part({}, kGuidClip, 0x55, 4),
          part({2.0f}, 0, 0x56, 1)}) {
        effect = nested(effect, "ECMP", bytes, own);
    }
    Bytes file = chunkFile({{"EFCT", 5, effect}});
    set(file, 16 + 8, u32{0x90});
    Parser parser;
    const auto commands = parser.parseClipEffect(file);
    REQUIRE(commands);
    REQUIRE(commands->size() == 3);
    CHECK((*commands)[0].clip == kGuidClip);
    CHECK((*commands)[0].child == 0x55);
    CHECK((*commands)[0].action == ChildCommand::kPlay);
    CHECK((*commands)[0].start == 0.0f);
    CHECK((*commands)[1].start == 1.5f);
    CHECK((*commands)[2].child == 0x56);
    CHECK((*commands)[2].action == 1);
    CHECK_FALSE(parser.parseClipEffect(Bytes(64)));
}

TEST_CASE("OW cloth settings are the game's own where the file has none", "[ow]") {
    const auto number = [](f32 value) {
        Bytes out;
        put(out, value);
        return out;
    };
    Bytes down, count;
    put(down, 0.0f), put(down, -3.0f), put(down, 0.0f), put(count, u32{7});
    StructuredBuilder b;
    b.add(0x51B148E0, {{0x599AB8D7, down},
                       {0xE8EDB42A, number(0.5f)},
                       {0x063FEDA8, number(0.6f)},
                       {0xF1028BDB, number(0.7f)},
                       {0x9F2D1AC3, number(0.8f)},
                       {0x81759372, count},
                       {0x7D559DEA, Bytes{0}},
                       {0x5086AFCC, Bytes{0}}});
    Parser parser;
    const auto settings = parser.parseClothSettings(b.build());
    REQUIRE(settings);
    CHECK(settings->gravity.y == -3.0f);
    CHECK(settings->warpStiffness == 0.5f);
    CHECK(settings->weftStiffness == 0.6f);
    CHECK(settings->bendStiffness == 0.2f);
    CHECK(settings->windGain == 1.0f);
    CHECK(settings->airResistance == 0.7f);
    CHECK(settings->lift == 0.8f);
    CHECK(settings->iterations == 7);
    CHECK_FALSE(settings->bendByCentroid);
    CHECK_FALSE(settings->collides);
    CHECK(settings->pullDamping == 0.7f);
    CHECK_FALSE(parser.parseClothSettings(lookFile()));
}

TEST_CASE("OW maps name what lights them", "[ow]") {
    constexpr u64 kCube = 0x0C00000000000011ull, kEnvironment = 0x0688000000000012ull;
    REQUIRE(assetType(kCube) == AssetType::Texture);
    REQUIRE(assetType(kEnvironment) == AssetType::Environment);
    Bytes file(0x500);
    Parser parser;
    CHECK_FALSE(parser.parseMap(file));
    set(file, 0xC0, kCube), set(file, 0x458, kEnvironment), set(file, 0x460, kEnvironment + 1);
    const auto map = parser.parseMap(file);
    REQUIRE(map);
    CHECK(map->reflections == kCube);
    CHECK(map->environment == kEnvironment);

    const auto number = [](f32 value) {
        Bytes out;
        put(out, value);
        return out;
    };
    Bytes color;
    put(color, 1.0f), put(color, 0.5f), put(color, 0.25f);
    StructuredBuilder b;
    b.add(0x01010101, {});
    b.add(0xDABD6A9B, {{0xC3E03C7F, color}, {0xA1C4B45C, number(4.0f)}});
    b.add(0xBE191792, {{0x15B2A706, number(3.0f)}, {0x7BB043F1, number(0.2f)}});
    b.add(0x8DF2DB03, {{0x42A91A5C, number(1.1f)}, {0xC82EC3B4, number(0.52f)}});
    b.add(0xA6B0A9FC, {{0x4AE1EDFB, number(0.2f)}});
    b.add(0xB786B5F3, {{0x25274294, b.object({{0x1DEBAB65, number(0.5f)},
                                              {0x4042339B, number(1.25f)}})}});
    b.add(0x40181BF1, {reference(0x450286A4, kCube)});
    const auto environment = parser.parseEnvironment(b.build());
    REQUIRE(environment);
    CHECK(environment->sun.x == 4.0f);
    CHECK(environment->sun.z == 1.0f);
    CHECK(environment->tone.a == 0.2f);
    CHECK(environment->tone.b == 0.3f); // the game's own, where the file has none
    CHECK(environment->tone.white == 3.0f);
    CHECK(environment->exposure == 1.1f);
    CHECK(environment->contrast == 0.52f);
    CHECK(environment->ambient == 1.2f);
    CHECK(environment->grading == kCube);

    // By half of 2^ev over the luminance, as far as the two limits.
    const Adaptation& eye = environment->adaptation;
    CHECK(eye.darkEv == -0.5f);
    CHECK(eye.exposure(1.0f) == 0.8f);
    CHECK(eye.exposure(0.01f) == 2.0f);
    CHECK(std::abs(eye.exposure(0.5f) - 0.8409f) < 1e-3f);
    CHECK(std::abs(eye.exposure(0.325f) - 0.5f * std::exp2(-0.375f) / 0.325f) < 1e-3f);

    const auto plain = parser.parseEnvironment(lookFile());
    REQUIRE(plain);
    CHECK(plain->sun.x == 0.0f);
    CHECK(plain->exposure == 1.0f);
    CHECK(plain->contrast == 0.5f);
    CHECK(plain->ambient == 1.0f);
}

TEST_CASE("OW broken files are refused, not followed", "[ow]") {
    const std::vector<Bytes> files{lookFile(), modelFile(meshChunk(false)), clipFile(60), clipFile(900),
                                   streamClipFile({0, 8, op(4, 0), op(7, 1), 9, 9, 9, op(0, 3), 8, 8,
                                                   8, 2, 1, op(1, 1), 0, 0})};
    std::mt19937 random(7);
    for (const Bytes& file : files) {
        for (size_t size = 0; size < file.size(); size += 1 + size / 64) {
            parseEverything(Bytes(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size)));
        }
        for (int i = 0; i < 4000; ++i) {
            Bytes broken = file;
            for (int k = 0; k < 3; ++k) {
                broken[random() % broken.size()] = static_cast<u8>(random());
            }
            parseEverything(broken);
        }
    }
    SUCCEED();
}

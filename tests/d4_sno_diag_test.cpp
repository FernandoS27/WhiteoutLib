// Diagnostic test: parse a D4 SNO file and check for null values.
#include <catch2/catch_all.hpp>

#include <whiteout/sno/sno_reader.h>
#include <whiteout/sno/sno_types.h>
#include <whiteout/sno/sno_value.h>

#include "whiteout/sno/d4/binary_types.h"
#include "whiteout/sno/d4/sno_defs.h"
#include "whiteout/sno/d4/type_layouts.h"

#include <cstring>
#include <span>
#include <string>
#include <vector>

using namespace whiteout;
using namespace whiteout::sno;

static void countValues(const SnoValue& v, int& total, int& nulls, int depth = 0) {
    ++total;
    if (v.isNull()) {
        ++nulls;
        return;
    }
    if (depth > 10)
        return;
    if (v.isObject()) {
        for (auto& [k, child] : v.asObject()) {
            countValues(child, total, nulls, depth + 1);
        }
    } else if (v.isArray()) {
        for (size_t i = 0; i < v.size(); ++i) {
            auto* e = v.at(i);
            if (e)
                countValues(*e, total, nulls, depth + 1);
        }
    }
}

TEST_CASE("D4 SNO synthetic parse", "[sno][d4][diag]") {
    // Build a minimal SNO binary: 0xDEADBEEF header + known format hash + payload.
    constexpr u32 kMagic = 0xDEADBEEF;
    constexpr u32 kFmtHash = 123576590u; // SoundTableDefinition, pre-3.1.3

    std::vector<u8> data(16 + 72, 0);
    std::memcpy(data.data(), &kMagic, 4);
    std::memcpy(data.data() + 4, &kFmtHash, 4);

    i32 testInt = 42;
    std::memcpy(data.data() + 16 + 4, &testInt, 4);

    float testFloat = 3.14f;
    std::memcpy(data.data() + 16 + 8, &testFloat, 4);

    SnoReader reader;
    auto file = reader.parse(data);

    REQUIRE(file.has_value());
    REQUIRE_FALSE(file->root.isNull());
    REQUIRE(file->root.isObject());

    const auto& obj = file->root.asObject();
    CHECK(obj.size() > 0);

    int total = 0, nulls = 0;
    countValues(file->root, total, nulls);
    CHECK(total > 0);
}

// Blizzard rehashes a root type's format hash whenever its layout changes, so
// the registry keeps the hashes of older builds aliased to the same type
// (data/d4_legacy_format_hashes.json).  Without them, assets from an older
// build resolve to nothing when the caller supplies no SnoGroup.
TEST_CASE("D4 SNO legacy format hashes still resolve", "[sno][d4][diag]") {
    auto parseWithFormatHash = [](u32 formatHash) {
        std::vector<u8> data(16 + 120, 0);
        constexpr u32 kMagic = 0xDEADBEEF;
        std::memcpy(data.data(), &kMagic, 4);
        std::memcpy(data.data() + 4, &formatHash, 4);

        SnoReader reader;
        return reader.parse(data);
    };

    auto current = parseWithFormatHash(0xF9CD83E7u);
    auto legacy = parseWithFormatHash(0xF9CD83E6u);

    REQUIRE(current.has_value());
    REQUIRE(legacy.has_value());
    CHECK(current->typeName == "TextureDefinition");
    CHECK(legacy->typeName == current->typeName);

    auto legacySoundTable = parseWithFormatHash(123576590u);
    REQUIRE(legacySoundTable.has_value());
    CHECK(legacySoundTable->typeName == "SoundTableDefinition");
}

// A meta file: {0xDEADBEEF, headerWord, 0, 0} followed by a zeroed record.
static std::vector<u8> makeSno(u32 headerWord, size_t recordSize) {
    std::vector<u8> data(16 + recordSize, 0);
    constexpr u32 kMagic = 0xDEADBEEF;
    std::memcpy(data.data(), &kMagic, 4);
    std::memcpy(data.data() + 4, &headerWord, 4);
    return data;
}

// From 3.2 on most groups write 0 in the header and keep the hash in CoreTOC.
// Without CoreTOC's table, a zero used to send the file to the D3 reader for
// every group D3 also has; the group alone now says which D4 root it is.
TEST_CASE("D4 SNO zero header hash resolves through the group", "[sno][d4][diag]") {
    SnoReader reader;
    auto tex = reader.parse(makeSno(0, 128), SnoGroup::Texture);
    REQUIRE(tex.has_value());
    CHECK(tex->typeName == "TextureDefinition");

    auto app = reader.parse(makeSno(0, 320), SnoGroup::Appearance);
    REQUIRE(app.has_value());
    CHECK(app->typeName == "AppearanceDefinition");

    // No group, no table: nothing says which type it is.
    CHECK_FALSE(reader.parse(makeSno(0, 128)).has_value());
}

// A D4 hash nobody knows (the next patch's) used to fall into parseD3 whenever
// D3 has the same group id, which it does for Texture, Appearance and Actor.
TEST_CASE("D4 SNO unknown format hash stays D4", "[sno][d4][diag]") {
    constexpr u32 kFutureHash = 0xFEEDF00Du;
    REQUIRE(d4::SnoTypeRegistry::instance().typeHashFromKey(kFutureHash) == 0);
    REQUIRE(d4::rootTypeHashForFormatHash(kFutureHash) == 0);

    SnoReader reader;
    auto tex = reader.parse(makeSno(kFutureHash, 128), SnoGroup::Texture);
    REQUIRE(tex.has_value());
    CHECK(tex->typeName == "TextureDefinition");
    CHECK(tex->formatHash == kFutureHash);
}

TEST_CASE("D3 SNO version word still goes to the D3 reader", "[sno][d4][diag]") {
    SnoReader reader;
    auto acr = reader.parse(makeSno(288, 512), SnoGroup::Actor); // D3 Actor version 288
    REQUIRE(acr.has_value());
    CHECK(acr->formatHash == 288u); // parseD3 reports the version here
    CHECK_FALSE(reader.parse(makeSno(288, 512)).has_value());
}

// 0x400000 arrays (vertex/index buffers, shader bytecode) live in the payload
// like 0x200000 ones; they used to come back empty.  The size word's bit 31 is
// a "borrowed buffer" flag, and a payload may still carry its own SNO header.
TEST_CASE("D4 SNO bulk-read arrays come from the payload", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    u32 const fmt = d4::formatHashForGroup(static_cast<i32>(SnoGroup::Shader));
    auto* shd = reg.findType(reg.typeHashFromKey(fmt));
    REQUIRE(shd != nullptr);
    const SnoFieldDef* field = nullptr;
    for (const auto& f : reg.fields(*shd))
        if (std::string(reg.fieldName(f)) == "pShaderData")
            field = &f;
    REQUIRE(field != nullptr);
    REQUIRE((field->flags & 0x400000) != 0);
    REQUIRE((field->flags & 0x200000) == 0);

    auto meta = makeSno(fmt, shd->size);
    u32 const desc[2] = {4u, 3u | 0x80000000u}; // {dwOffset, dwSizeAndFlags}
    std::memcpy(meta.data() + 16 + field->offset + 8, desc, sizeof(desc));
    std::vector<u8> const payload = {0xAA, 0xBB, 0xCC, 0xDD, 1, 2, 3};

    auto bytesOf = [](const SnoFile& file) {
        const SnoValue* v = file.root.field("pShaderData");
        REQUIRE(v != nullptr);
        REQUIRE(v->isArray());
        REQUIRE(v->asArray().isByte());
        return v->asArray().asByteData();
    };

    SnoReader reader;
    auto file = reader.parse(meta, SnoGroup::Shader, payload);
    REQUIRE(file.has_value());
    CHECK(file->typeName == "ShaderDefinition");
    CHECK(bytesOf(*file) == std::vector<u8>{1, 2, 3});

    std::vector<u8> withHeader = makeSno(0, 0);
    withHeader.insert(withHeader.end(), payload.begin(), payload.end());
    auto stripped = reader.parse(meta, SnoGroup::Shader, withHeader);
    REQUIRE(stripped.has_value());
    CHECK(bytesOf(*stripped) == std::vector<u8>{1, 2, 3});

    // Without the payload the field says where the bytes are.
    auto marker = reader.parse(meta, SnoGroup::Shader);
    REQUIRE(marker.has_value());
    const SnoValue* m = marker->root.field("pShaderData");
    REQUIRE(m != nullptr);
    REQUIRE(m->isObject());
    REQUIRE(m->field("dataSize") != nullptr);
    CHECK(m->field("dataSize")->asInt() == 3);
}

// base:complextypedescriptorsizes.dat as the game writes it.  v2 (3.3.0):
// {type, 0, size}, then {type, fieldNameHash, offset} per field; v1: {type, size}.
struct GameLayoutFile {
    std::vector<u32> words;
    explicit GameLayoutFile(u32 magic = 0xAABBCCDEu) : words{magic} {}
    void type(u32 hash, u32 size) {
        words.insert(words.end(), {hash, 0u, size});
    }
    void field(u32 type, u32 nameHash, u32 offset) {
        words.insert(words.end(), {type, nameHash, offset});
    }
    std::span<const u8> bytes() const {
        return {reinterpret_cast<const u8*>(words.data()), words.size() * sizeof(u32)};
    }
};

static const SnoTypeDef& texDefinition() {
    const auto& reg = d4::SnoTypeRegistry::instance();
    u32 const fmt = d4::formatHashForGroup(static_cast<i32>(SnoGroup::Texture));
    const SnoTypeDef* tex = reg.findType(reg.typeHashFromKey(fmt));
    REQUIRE(tex != nullptr);
    return *tex;
}

static const SnoFieldDef& fieldNamed(const SnoTypeDef& type, const char* name) {
    const auto& reg = d4::SnoTypeRegistry::instance();
    for (const auto& f : reg.fields(type))
        if (std::strcmp(reg.fieldName(f), name) == 0)
            return f;
    FAIL("no field " << name);
    return reg.fields(type)[0];
}

static u32 numberOf(const SnoFile& file, const char* name) {
    const SnoValue* v = file.root.field(name);
    REQUIRE(v != nullptr);
    return v->isWord() ? v->asWord() : v->isUint() ? v->asUint() : static_cast<u32>(v->asInt());
}

template <typename T>
static void put(std::vector<u8>& sno, size_t payloadOffset, T value) {
    std::memcpy(sno.data() + 16 + payloadOffset, &value, sizeof(T));
}

// A patch that inserts a field moves everything after it.  The game ships the
// new offsets, so a registry one patch behind still reads the moved fields
// where they are, and leaves out a field the game no longer has.
TEST_CASE("D4 SNO game layouts move and drop fields", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& tex = texDefinition();
    i32 const widthAt = fieldNamed(tex, "dwWidth").offset;

    GameLayoutFile layouts;
    layouts.type(tex.hash, tex.size + 8);
    u32 moved = 0;
    for (const auto& f : reg.fields(tex)) {
        if (std::strcmp(reg.fieldName(f), "dwHeight") == 0)
            continue;
        bool const after = f.offset >= widthAt;
        moved += after;
        layouts.field(tex.hash, d4::fieldNameHash(reg.fieldName(f)), f.offset + (after ? 8 : 0));
    }

    auto sno = makeSno(0, tex.size + 8);
    put<u16>(sno, widthAt, 999); // where the registry thinks dwWidth is
    put<u16>(sno, widthAt + 8, 640);

    SnoReader reader;
    auto before = reader.parse(sno, SnoGroup::Texture);
    REQUIRE(before.has_value());
    CHECK(numberOf(*before, "dwWidth") == 999);

    REQUIRE(reader.setTypeLayouts(layouts.bytes()));
    const SnoLayoutReport& report = reader.typeLayoutReport();
    CHECK(report.version == 2);
    CHECK(report.changedTypes == std::vector<std::string>{"TextureDefinition"});
    CHECK(report.movedFields == moved);
    CHECK(report.droppedFields == 1);

    auto after = reader.parse(sno, SnoGroup::Texture);
    REQUIRE(after.has_value());
    CHECK(numberOf(*after, "dwWidth") == 640);
    CHECK(after->root.field("dwHeight") == nullptr);
}

// The game's type size is the array stride: a TexFrame that grew by four bytes
// read with the registry's 36 would run every element after the first askew.
TEST_CASE("D4 SNO game layouts set array strides", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& tex = texDefinition();
    const SnoFieldDef& ptFrame = fieldNamed(tex, "ptFrame");
    const SnoTypeDef* frame = reg.findType(ptFrame.typeHashes[1]);
    REQUIRE(frame != nullptr);
    REQUIRE(std::string(reg.typeName(*frame)) == "TexFrame");
    u32 const stride = frame->size + 4;
    i32 const handleAt = fieldNamed(*frame, "hImageHandle").offset;

    auto sno = makeSno(0, tex.size + 3 * stride);        // room for the misread third frame
    put<u32>(sno, ptFrame.offset + 8, tex.size);         // dwOffset
    put<u32>(sno, ptFrame.offset + 12, 2 * stride);      // dwSizeAndFlags
    put<u32>(sno, tex.size + stride + handleAt, 0xBEEF); // frame 1

    auto frames = [](const SnoFile& file) {
        const SnoValue* v = file.root.field("ptFrame");
        REQUIRE(v != nullptr);
        REQUIRE(v->isArray());
        return v->asArray().asValueData();
    };

    for (u32 const magic : {0xAABBCCDEu, 0xAABBCCDDu}) {
        CAPTURE(magic);
        GameLayoutFile layouts(magic);
        if (magic == 0xAABBCCDEu) {
            layouts.type(frame->hash, stride);
            for (const auto& f : reg.fields(*frame))
                layouts.field(frame->hash, d4::fieldNameHash(reg.fieldName(f)), f.offset);
        } else {
            layouts.words.insert(layouts.words.end(), {frame->hash, stride});
        }

        SnoReader reader;
        REQUIRE(reader.setTypeLayouts(layouts.bytes()));
        CHECK(reader.typeLayoutReport().version == (magic == 0xAABBCCDEu ? 2u : 1u));
        CHECK(reader.typeLayoutReport().changedTypes == std::vector<std::string>{"TexFrame"});
        CHECK(reader.typeLayoutReport().movedFields == 0);

        auto file = reader.parse(sno, SnoGroup::Texture);
        REQUIRE(file.has_value());
        auto list = frames(*file);
        REQUIRE(list.size() == 2);
        const SnoValue* handle = list[1].field("hImageHandle");
        REQUIRE(handle != nullptr);
        CHECK(handle->asUint() == 0xBEEFu);
    }

    SnoReader plain;
    auto file = plain.parse(sno, SnoGroup::Texture);
    REQUIRE(file.has_value());
    CHECK(frames(*file).size() == 3);
}

static const SnoTypeDef& rootOf(SnoGroup group) {
    const auto& reg = d4::SnoTypeRegistry::instance();
    u32 const fmt = d4::formatHashForGroup(static_cast<i32>(group));
    const SnoTypeDef* root = reg.findType(reg.typeHashFromKey(fmt));
    REQUIRE(root != nullptr);
    return *root;
}

static const SnoValue& member(const SnoValue& v, const char* name) {
    INFO("member " << name);
    const SnoValue* m = v.field(name);
    REQUIRE(m != nullptr);
    return *m;
}

// A polymorphic element starts with a vtable slot, so `dwType` sits at +8, and
// each element is its own subtype at that subtype's size.  Read at +0 (always
// 0), every element came back as the 16-byte base and the second one askew.
TEST_CASE("D4 SNO polymorphic elements read as their subtype", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& prt = rootOf(SnoGroup::Particle);
    const SnoFieldDef& ptEmitter = fieldNamed(prt, "ptEmitter");
    constexpr u32 kCylinder = 0x609E718Eu; // EmitterCylinderData
    constexpr u32 kBox = 0x28DFE0DDu;      // EmitterBoxData
    const SnoTypeDef* cyl = reg.findType(kCylinder);
    const SnoTypeDef* box = reg.findType(kBox);
    REQUIRE(cyl != nullptr);
    REQUIRE(box != nullptr);
    REQUIRE(cyl->size != box->size);

    u32 const data = (prt.size + 7) & ~7u;
    u32 const cylAt = data + 2 * 8; // after the dataCount x 8 table
    u32 const boxAt = cylAt + cyl->size;
    auto sno = makeSno(0, boxAt + box->size);
    put<u32>(sno, ptEmitter.offset + 8, data);
    put<u32>(sno, ptEmitter.offset + 12, boxAt + box->size - data);
    put<u32>(sno, ptEmitter.offset + 16, 2);
    put<u32>(sno, cylAt + 8, kCylinder);
    put<i32>(sno, cylAt + fieldNamed(*cyl, "eFacing").offset, 3);
    put<u32>(sno, boxAt + 8, kBox);
    put<i32>(sno, boxAt + fieldNamed(*box, "fEvenDistribution").offset, 1);

    SnoReader reader;
    auto file = reader.parse(sno, SnoGroup::Particle);
    REQUIRE(file.has_value());
    const SnoValue& emitters = member(file->root, "ptEmitter");
    REQUIRE(emitters.isArray());
    auto list = emitters.asArray().asValueData();
    REQUIRE(list.size() == 2);
    CHECK(member(list[0], "dwType").asUint() == kCylinder);
    CHECK(member(list[0], "eFacing").asInt() == 3);
    CHECK(member(list[1], "dwType").asUint() == kBox);
    CHECK(member(list[1], "fEvenDistribution").asInt() == 1);

    // A count whose 8-byte table overruns the block is a misread, not a size:
    // read, it made `dataSize - count * 8` overflow and the element loop run
    // past the buffer, millions of times over in a misread sound bank.
    put<u32>(sno, ptEmitter.offset + 16, 0x20000001u);
    SnoReadDiagnostics diag;
    auto bad = reader.parse(sno, SnoGroup::Particle, {}, &diag);
    REQUIRE(bad.has_value());
    const SnoValue& none = member(bad->root, "ptEmitter");
    REQUIRE(none.isArray());
    CHECK(none.asArray().asValueData().empty());
    CHECK(diag.polyElements == 0);
    CHECK(diag.outOfBounds == 1);
}

// A struct value is its memory image: a path (it holds arrays) aligns to 8, and
// the map's subtype names the keys.  With 4-byte padding every value after a
// path read four bytes early.
TEST_CASE("D4 SNO tag-map values and names", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& wth = rootOf(SnoGroup::Weather);
    const SnoFieldDef& clouds = fieldNamed(wth, "tVolumetricCloudSettings");
    const SnoTypeDef* cloudsType = reg.findType(clouds.typeHashes[0]);
    REQUIRE(cloudsType != nullptr);
    const SnoFieldDef& map = fieldNamed(*cloudsType, "hOptionalVolumetricCloudSettingsFields");
    const SnoTypeDef* keys = reg.findType(map.typeHashes[1]);
    REQUIRE(keys != nullptr);
    const SnoFieldDef& path = fieldNamed(*keys, "pathExtinction");
    const SnoFieldDef& flag = fieldNamed(*keys, "bEnabled");
    const SnoFieldDef& scalar = fieldNamed(*keys, "flCloudIntensity");
    const SnoFieldDef& tex = fieldNamed(*keys, "snoTexWeatherData");
    REQUIRE(tex.group != -1);

    u32 const data = (wth.size + 7) & ~7u;
    auto sno = makeSno(0, data + 112);
    u32 at = data;
    put<i32>(sno, at, 4);
    at += 4;
    for (const SnoFieldDef* f : {&path, &flag, &scalar, &tex}) {
        put<u32>(sno, at, d4::registryFieldHash(reg.fieldName(*f)));
        put<u32>(sno, at + 4, f->typeHashes[0]);
        at += 8;
    }
    at = (at + 7) & ~7u; // the path: header {loop start, loop end, distribution, ...}
    put<f32>(sno, at + 4, 1.0f);
    put<i32>(sno, at + 8, 2);
    put<u32>(sno, at + 32, 0xC);
    at += 56;
    put<i32>(sno, at, 1);
    put<f32>(sno, at + 4, 0.75f);
    put<i32>(sno, at + 8, 4242);
    put<u32>(sno, clouds.offset + map.offset + 8, data);
    put<u32>(sno, clouds.offset + map.offset + 12, at + 12 - data);

    SnoReader reader;
    auto file = reader.parse(sno, SnoGroup::Weather);
    REQUIRE(file.has_value());
    const SnoValue& values = member(member(file->root, "tVolumetricCloudSettings"),
                                    "hOptionalVolumetricCloudSettingsFields");
    REQUIRE(values.isObject());
    CHECK(values.asObject().size() == 4);
    const SnoValue& header = member(member(values, "pathExtinction"), "tHeader");
    CHECK(member(header, "tLoopPointEnd").asFloat() == 1.0f);
    CHECK(member(header, "nDistributionFunction").asInt() == 2);
    CHECK(member(header, "dwFlags").asUint() == 0xCu);
    CHECK(member(values, "bEnabled").asInt() == 1);
    CHECK(member(values, "flCloudIntensity").asFloat() == 0.75f);
    const SnoValue& ref = member(values, "snoTexWeatherData");
    REQUIRE(ref.isRef());
    CHECK(ref.asRef().snoId == 4242);
    CHECK(ref.asRef().group == tex.group);
}

// A bare array in a tag map is written as four u32 words, so it aligns to 4,
// not to the 8 it takes inside a struct.
TEST_CASE("D4 SNO tag-map arrays align to 4", "[sno][d4][diag]") {
    constexpr u32 kDtVariableArray = 3244749660u;
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& wth = rootOf(SnoGroup::Weather);
    const SnoFieldDef& map = fieldNamed(wth, "hOptionalWeatherFields");
    const SnoTypeDef* keys = reg.findType(map.typeHashes[1]);
    REQUIRE(keys != nullptr);
    const SnoFieldDef* list = nullptr;
    for (const auto& f : reg.fields(*keys))
        if (f.typeHashes[0] == kDtVariableArray && !list)
            list = &f;
    REQUIRE(list != nullptr);
    const SnoFieldDef& before = fieldNamed(*keys, "flPlayerLightSourceRadius");
    const SnoFieldDef& after = fieldNamed(*keys, "flMonsterDirectAltitude");

    u32 const data = (wth.size + 7) & ~7u;
    auto sno = makeSno(0, data + 64);
    u32 at = data;
    put<i32>(sno, at, 3);
    at += 4;
    for (const SnoFieldDef* f : {&before, list, &after}) {
        put<u32>(sno, at, d4::registryFieldHash(reg.fieldName(*f)));
        put<u32>(sno, at + 4, f->typeHashes[0]);
        at += 8;
        if (f == list) {
            put<u32>(sno, at, f->typeHashes[1]);
            at += 4;
        }
    }
    REQUIRE(at % 8 == 0); // so the array's 4-byte alignment differs from 8
    put<f32>(sno, at, 1.5f);
    put<u32>(sno, at + 4 + 8, at + 24); // {0, 0, dataOffset, dataSize}
    put<u32>(sno, at + 4 + 12, 4);
    put<f32>(sno, at + 20, 2.5f);
    put<i32>(sno, at + 24, 777);
    put<u32>(sno, map.offset + 8, data);
    put<u32>(sno, map.offset + 12, at + 28 - data);

    SnoReader reader;
    auto file = reader.parse(sno, SnoGroup::Weather);
    REQUIRE(file.has_value());
    const SnoValue& values = member(file->root, "hOptionalWeatherFields");
    CHECK(member(values, reg.fieldName(before)).asFloat() == 1.5f);
    CHECK(member(values, reg.fieldName(after)).asFloat() == 2.5f);
    const SnoValue& refs = member(values, reg.fieldName(*list));
    REQUIRE(refs.isArray());
    REQUIRE(refs.size() == 1);
    REQUIRE(refs.at(0) != nullptr);
    REQUIRE(refs.at(0)->isRef());
    CHECK(refs.at(0)->asRef().snoId == 777);
}

// A field whose registry type would run into the game's next field has been
// retyped; it is left out rather than misread.  A layout that matches the
// registry changes nothing, and a file the reader does not know is refused.
TEST_CASE("D4 SNO game layouts drop retyped fields and refuse unknown files", "[sno][d4][diag]") {
    const auto& reg = d4::SnoTypeRegistry::instance();
    const SnoTypeDef& tex = texDefinition();
    i32 const depthAt = fieldNamed(tex, "dwDepth").offset; // DT_UINT

    GameLayoutFile same;
    same.type(tex.hash, tex.size);
    for (const auto& f : reg.fields(tex))
        same.field(tex.hash, d4::fieldNameHash(reg.fieldName(f)), f.offset);

    SnoReader reader;
    REQUIRE(reader.setTypeLayouts(same.bytes()));
    CHECK(reader.typeLayoutReport().changedTypes.empty());
    CHECK(reader.typeLayoutReport().droppedFields == 0);

    GameLayoutFile squeezed = same;
    squeezed.field(tex.hash, 0x0ABCDEFu, depthAt + 2); // a field the registry cannot name
    REQUIRE(reader.setTypeLayouts(squeezed.bytes()));
    const SnoLayoutReport& report = reader.typeLayoutReport();
    CHECK(report.changedTypes == std::vector<std::string>{"TextureDefinition"});
    CHECK(report.droppedFields == 1);
    CHECK(report.movedFields == 0);
    CHECK(report.unnamedFields == 1);

    auto sno = makeSno(0, tex.size);
    put<u16>(sno, fieldNamed(tex, "dwWidth").offset, 256);
    auto file = reader.parse(sno, SnoGroup::Texture);
    REQUIRE(file.has_value());
    CHECK(file->root.field("dwDepth") == nullptr);
    CHECK(numberOf(*file, "dwWidth") == 256);

    std::vector<u8> const junk = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK_FALSE(reader.setTypeLayouts(junk));
    CHECK(reader.typeLayoutReport().version == 0);
    auto plain = reader.parse(sno, SnoGroup::Texture);
    REQUIRE(plain.has_value());
    CHECK(plain->root.field("dwDepth") != nullptr);
}

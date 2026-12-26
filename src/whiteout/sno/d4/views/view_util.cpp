// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include "../sno_defs.h"

#include <whiteout/sno/d4/game.h>

#include <cctype>

namespace whiteout::sno::d4 {

u32 hashLowerColon(std::string_view name) {
    u32 prefix = 0, part = 0;
    for (char c : name) {
        if (c == ':') {
            prefix = (prefix + part) * 33u + static_cast<u32>(':');
            part = 0;
        } else {
            part = part * 33u + static_cast<u32>(std::tolower(static_cast<unsigned char>(c)));
        }
    }
    return prefix + part;
}

} // namespace whiteout::sno::d4

namespace whiteout::sno::d4::views {

std::optional<i64> integral(const SnoValue& v) {
    switch (v.type()) {
    case SVT_BOOL:
        return v.asBool() ? 1 : 0;
    case SVT_INT:
        return v.asInt();
    case SVT_UINT:
        return v.asUint();
    case SVT_INT64:
        return v.asInt64();
    case SVT_UINT64:
        return static_cast<i64>(v.asUint64());
    case SVT_BYTE:
        return v.asByte();
    case SVT_WORD:
        return v.asWord();
    default:
        return std::nullopt;
    }
}

static f32 toFloat(const SnoValue& v, f32 fallback) {
    if (v.isFloat())
        return v.asFloat();
    if (auto n = integral(v))
        return static_cast<f32>(*n);
    return fallback;
}

Obj::Obj(const SnoValue* value, const char* type, Issues& issues)
    : m_value(value), m_type(type), m_issues(&issues) {}

const SnoValue* Obj::opt(const char* field) const {
    return valid() ? m_value->field(field) : nullptr;
}

const SnoValue* Obj::get(const char* field) const {
    // An absent parent was reported where it went missing.
    if (!m_value)
        return nullptr;
    if (!m_value->isObject()) {
        m_issues->add(std::string(m_type) + " is not a struct");
        return nullptr;
    }
    const SnoValue* v = m_value->field(field);
    if (!v)
        m_issues->add(std::string(m_type) + "." + field + " is missing");
    return v;
}

i64 Obj::i(const char* field, i64 fallback) const {
    const SnoValue* v = get(field);
    if (!v)
        return fallback;
    if (auto n = integral(*v))
        return *n;
    if (v->isFloat())
        return static_cast<i64>(v->asFloat());
    return fallback;
}

f32 Obj::f(const char* field, f32 fallback) const {
    const SnoValue* v = get(field);
    return v ? toFloat(*v, fallback) : fallback;
}

i32 Obj::sno(const char* field) const {
    const SnoValue* v = get(field);
    return v ? refId(*v) : -1;
}

i32 Obj::snoGroup(const char* field) const {
    const SnoValue* v = get(field);
    return v && v->isRef() ? v->asRef().group : -1;
}

u32 Obj::gbid(const char* field) const {
    const SnoValue* v = get(field);
    return v && v->isGbid() ? v->asGbid().raw : 0xFFFFFFFFu;
}

Vector2f Obj::vec2(const char* field) const {
    const SnoValue* v = get(field);
    return v && v->isVec2() ? v->asVec2() : Vector2f{0.f, 0.f};
}

Vector3f Obj::vec3(const char* field) const {
    const SnoValue* v = get(field);
    return v && v->isVec3() ? v->asVec3() : Vector3f{0.f, 0.f, 0.f};
}

Vector4f Obj::vec4(const char* field) const {
    const SnoValue* v = get(field);
    if (v && v->isVec4())
        return v->asVec4();
    if (v && v->isColorF())
        return {v->asColorF().r, v->asColorF().g, v->asColorF().b, v->asColorF().a};
    return {0.f, 0.f, 0.f, 0.f};
}

Quaternion Obj::quat(const char* field) const {
    Obj q(get(field), "bcQuat", *m_issues);
    if (!q.valid())
        return {0.f, 0.f, 0.f, 1.f};
    return {q.f("x"), q.f("y"), q.f("z"), q.f("w", 1.f)};
}

Prs Obj::prs(const char* field) const {
    Obj t(get(field), "PRSTransform", *m_issues);
    Prs out;
    if (!t.valid())
        return out;
    out.q = t.quat("q");
    out.translation = t.vec3("wp");
    // PRTransform has no scale.
    if (const SnoValue* s = t.opt("vScale"); s && s->isVec3())
        out.scale = s->asVec3();
    return out;
}

Range Obj::range(const char* field) const {
    Obj r(get(field), "DT_RANGE", *m_issues);
    if (!r.valid())
        return {};
    return {r.f("rangeValue1"), r.f("rangeValue2")};
}

Aabb Obj::aabb(const char* field) const {
    Obj a(get(field), "AABB", *m_issues);
    if (!a.valid())
        return {};
    return {a.vec3("wp"), a.vec3("wvExt")};
}

Sphere Obj::sphere(const char* field) const {
    Obj s(get(field), "Sphere", *m_issues);
    if (!s.valid())
        return {};
    return {s.vec3("wpCenter"), s.f("wdRadius")};
}

HardpointLink Obj::link(const char* field) const {
    Obj l(get(field), "HardpointLink", *m_issues);
    if (!l.valid())
        return {};
    // HardpointLink wraps a HardpointInfo; some owners hold the info itself.
    Obj info = l.opt("tInfo") ? l.obj("tInfo", "HardpointInfo") : l;
    return {info.u("dwHash"), info.u("dwHashFlag")};
}

Obj Obj::obj(const char* field, const char* type) const {
    return Obj(get(field), type, *m_issues);
}

std::span<const SnoValue> Obj::list(const char* field) const {
    const SnoValue* v = get(field);
    if (!v)
        return {};
    if (v->isObject() && v->field("__external__")) {
        // The reader marks every payload array it did not read, the empty ones too.
        const SnoValue* size = v->field("dataSize");
        if (size && integral(*size).value_or(0) > 0)
            m_issues->add(std::string(m_type) + "." + field + " lies in a payload that was not read");
        return {};
    }
    if (!v->isArray())
        return {};
    const SnoArray& a = v->asArray();
    if (a.kind() != SVT_ARRAY && a.kind() != SVT_OBJECT)
        return {};
    return a.asValueData();
}

std::vector<i32> Obj::ints(const char* field) const {
    return intsOf(get(field));
}

std::array<u8, 4> rgbaOf(const SnoValue* v) {
    if (!v || !v->isColor())
        return {};
    const SnoColor& c = v->asColor();
    return {c.r, c.g, c.b, c.a};
}

std::string textOf(const SnoValue* v) {
    return v && v->isString() ? v->asString() : std::string{};
}

std::vector<i32> intsOf(const SnoValue* v) {
    std::vector<i32> out;
    if (!v || !v->isArray())
        return out;
    const SnoArray& a = v->asArray();
    switch (a.kind()) {
    case SVT_INT:
        return a.asIntData();
    case SVT_UINT:
        return {a.asUintData().begin(), a.asUintData().end()};
    case SVT_BYTE:
        return {a.asByteData().begin(), a.asByteData().end()};
    case SVT_WORD:
        return {a.asWordData().begin(), a.asWordData().end()};
    case SVT_REF:
        for (const SnoRef& r : a.asRefData())
            out.push_back(r.snoId);
        return out;
    case SVT_ARRAY:
    case SVT_OBJECT:
        for (const SnoValue& e : a.asValueData()) {
            if (e.isRef() || e.isNull())
                out.push_back(refId(e));
            else
                out.push_back(static_cast<i32>(integral(e).value_or(0)));
        }
        return out;
    default:
        return out;
    }
}

std::vector<u32> Obj::uints(const char* field) const {
    std::vector<i32> const v = ints(field);
    return {v.begin(), v.end()};
}

std::vector<f32> Obj::floats(const char* field) const {
    const SnoValue* v = get(field);
    if (!v || !v->isArray())
        return {};
    const SnoArray& a = v->asArray();
    if (a.kind() == SVT_FLOAT)
        return a.asFloatData();
    std::vector<f32> out;
    if (a.kind() == SVT_ARRAY || a.kind() == SVT_OBJECT)
        for (const SnoValue& e : a.asValueData())
            out.push_back(toFloat(e, 0.f));
    return out;
}

std::vector<Vector3f> Obj::vec3s(const char* field) const {
    const SnoValue* v = get(field);
    if (!v || !v->isArray() || !v->asArray().isVec3())
        return {};
    return v->asArray().asVec3Data();
}

std::vector<Vector4f> Obj::vec4s(const char* field) const {
    const SnoValue* v = get(field);
    if (!v || !v->isArray() || !v->asArray().isVec4())
        return {};
    return v->asArray().asVec4Data();
}

std::span<const u8> Obj::bytes(const char* field) const {
    const SnoValue* v = get(field);
    if (!v || !v->isArray() || !v->asArray().isByte())
        return {};
    return v->asArray().asByteData();
}

std::span<const u16> Obj::words(const char* field) const {
    const SnoValue* v = get(field);
    if (!v || !v->isArray() || !v->asArray().isWord())
        return {};
    return v->asArray().asWordData();
}

Obj rootOf(const SnoFile* file, const char* typeName, Issues& issues) {
    if (!file)
        return Obj(nullptr, typeName, issues);
    if (file->typeName != typeName) {
        issues.add("SNO " + std::to_string(file->snoId) + " is a " + file->typeName + ", not a " + typeName);
        return Obj(nullptr, typeName, issues);
    }
    return Obj(&file->root, typeName, issues);
}

std::string subtypeName(u32 dwType) {
    const auto& reg = SnoTypeRegistry::instance();
    const SnoTypeDef* def = reg.findType(dwType);
    return def ? reg.typeName(*def) : std::string{};
}

std::string nameOf(const Game& game, i32 snoId) {
    const TocEntry* e = snoId == -1 ? nullptr : game.find(snoId);
    return e ? e->name : std::string{};
}

} // namespace whiteout::sno::d4::views

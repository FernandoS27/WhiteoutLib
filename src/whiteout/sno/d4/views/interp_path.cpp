// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Interpolation paths as stored: `InterpolationPath_<T>` = {tHeader,
// ptArrayNodes}, `VectorPath` = {tPathData}, and the one-element arrays
// particle definitions wrap their paths in.

#include "view_util.h"

namespace whiteout::sno::d4::views {

static bool nodeValue(const SnoValue* v, PathValue& kind, Vector4f& out) {
    if (!v)
        return false;
    switch (v->type()) {
    case SVT_FLOAT:
        kind = PathValue::Float;
        out = {v->asFloat(), 0.f, 0.f, 0.f};
        return true;
    case SVT_INT:
        kind = PathValue::Int;
        out = {static_cast<f32>(v->asInt()), 0.f, 0.f, 0.f};
        return true;
    case SVT_UINT:
        kind = PathValue::Uint;
        out = {static_cast<f32>(v->asUint()), 0.f, 0.f, 0.f};
        return true;
    case SVT_COLOR: {
        const SnoColor& c = v->asColor();
        kind = PathValue::Color;
        out = {static_cast<f32>(c.r), static_cast<f32>(c.g), static_cast<f32>(c.b), static_cast<f32>(c.a)};
        return true;
    }
    case SVT_VEC2:
        kind = PathValue::Vec2;
        out = {v->asVec2().x, v->asVec2().y, 0.f, 0.f};
        return true;
    case SVT_VEC3:
        kind = PathValue::Vec3;
        out = {v->asVec3().x, v->asVec3().y, v->asVec3().z, 0.f};
        return true;
    case SVT_VEC4:
        kind = PathValue::Vec4;
        out = v->asVec4();
        return true;
    default:
        return false;
    }
}

static InterpScalar readScalar(const Obj& s) {
    InterpScalar out;
    if (!s.valid())
        return out;
    out.function = static_cast<i32>(s.i("nScalarFunction"));
    out.flags = s.u("dwFlags");
    out.input = s.range("tInputRange");
    out.remap = s.range("tRemapRange");
    out.easing = static_cast<i32>(s.i("eRemapEasing"));
    out.formulaName = s.u("szFormulaName");
    return out;
}

std::optional<InterpPath> readPath(const SnoValue& v) {
    if (v.isArray()) {
        const SnoArray& a = v.asArray();
        if ((a.kind() != SVT_ARRAY && a.kind() != SVT_OBJECT) || a.size() != 1)
            return std::nullopt;
        return readPath(a.asValueData()[0]);
    }
    if (!v.isObject())
        return std::nullopt;
    if (const SnoValue* data = v.field("tPathData"))
        return readPath(*data);
    const SnoValue* header = v.field("tHeader");
    const SnoValue* nodes = v.field("ptArrayNodes");
    if (!header || !nodes)
        return std::nullopt;

    // The shape was checked above; field misses below would be a format change.
    Issues none(nullptr);
    Obj h(header, "InterpolationPathHeader", none);
    InterpPath out;
    out.loopStart = h.f("tLoopPointStart");
    out.loopEnd = h.f("tLoopPointEnd", 1.f);
    out.distribution = static_cast<i32>(h.i("nDistributionFunction"));
    out.minMaxBehavior = static_cast<i32>(h.i("nMinMaxBehavior"));
    out.flags = h.u("dwFlags");
    for (const SnoValue& s : h.list("arInterpScalar"))
        out.scalars.push_back(readScalar(Obj(&s, "InterpolationScalar", none)));
    if (nodes->isArray() &&
        (nodes->asArray().kind() == SVT_ARRAY || nodes->asArray().kind() == SVT_OBJECT)) {
        for (const SnoValue& n : nodes->asArray().asValueData()) {
            InterpNode node;
            nodeValue(n.field("tValueMin"), out.value, node.min);
            nodeValue(n.field("tValueMax"), out.value, node.max);
            if (const SnoValue* t = n.field("tTime"); t && t->isFloat())
                node.time = t->asFloat();
            out.nodes.push_back(node);
        }
    }
    return out;
}

InterpScalar Obj::scalar(const char* field) const {
    return readScalar(obj(field, "InterpolationScalar"));
}

InterpPath Obj::path(const char* field) const {
    const SnoValue* v = get(field);
    if (!v)
        return {};
    return readPath(*v).value_or(InterpPath{});
}

PathSet Obj::paths() const {
    PathSet out;
    if (!valid())
        return out;
    for (const auto& [name, value] : m_value->asObject()) {
        if (auto p = readPath(value))
            out.paths.emplace(name, std::move(*p));
    }
    return out;
}

} // namespace whiteout::sno::d4::views

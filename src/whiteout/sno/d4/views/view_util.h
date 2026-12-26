// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

// Reading Diablo IV views off SnoReader's tree by field name. A field the
// tree lacks is an issue naming the type and the field, reported once per
// read, and reads as its default: a patch that renames or drops a field shows
// up as an issue instead of a wrong value.

#include <whiteout/sno/d4/common.h>
#include <whiteout/sno/d4/trigger.h>
#include <whiteout/sno/sno_reader.h>
#include <whiteout/sno/sno_value.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace whiteout::sno::d4 {
class Game;
struct NameInfo;
struct CollisionShape;
struct Constraint;
struct ClothData;
}

namespace whiteout::sno::d4::views {

/// The issues of one read, each text once.
class Issues {
public:
    explicit Issues(std::vector<std::string>* out) : m_out(out) {}

    void add(std::string text) {
        if (m_out && m_seen.insert(text).second)
            m_out->push_back(std::move(text));
    }

private:
    std::vector<std::string>* m_out;
    std::unordered_set<std::string> m_seen;
};

/// The id a reference holds, -1 for none.
inline i32 refId(const SnoValue& v) {
    return v.isRef() ? v.asRef().snoId : -1;
}

/// Any integral or bool value as an integer; nullopt for other kinds.
std::optional<i64> integral(const SnoValue& v);

/// A typed or generic array of integers, enums or references (-1 for none) as ints.
std::vector<i32> intsOf(const SnoValue* v);

/// A DT_RGBACOLOR value as RGBA bytes, zero for any other.
std::array<u8, 4> rgbaOf(const SnoValue* v);
/// A string value, "" for any other.
std::string textOf(const SnoValue* v);

/// One object of the tree, read by field name.
class Obj {
public:
    Obj(const SnoValue* value, const char* type, Issues& issues);

    /// The field, or null with an issue (also when this is not an object).
    const SnoValue* get(const char* field) const;
    /// The field, or null: for fields only some builds or subtypes have.
    const SnoValue* opt(const char* field) const;

    i64 i(const char* field, i64 fallback = 0) const;
    u32 u(const char* field, u32 fallback = 0) const {
        return static_cast<u32>(i(field, fallback));
    }
    f32 f(const char* field, f32 fallback = 0.f) const;
    bool b(const char* field) const {
        return i(field) != 0;
    }
    /// A DT_SNO / DT_SNO_NAME field's id, -1 for none.
    i32 sno(const char* field) const;
    /// A DT_SNO_NAME field's group, -1 for none.
    i32 snoGroup(const char* field) const;
    /// A DT_GBID field's hash, 0xFFFFFFFF for none.
    u32 gbid(const char* field) const;
    Vector2f vec2(const char* field) const;
    Vector3f vec3(const char* field) const;
    Vector4f vec4(const char* field) const;
    Quaternion quat(const char* field) const;
    Prs prs(const char* field) const;
    Range range(const char* field) const;
    Aabb aabb(const char* field) const;
    Sphere sphere(const char* field) const;
    HardpointLink link(const char* field) const;
    InterpScalar scalar(const char* field) const;
    /// A path field: empty, with an issue, when it is missing.
    InterpPath path(const char* field) const;
    /// A struct field, read as `type`.
    Obj obj(const char* field, const char* type) const;

    /// A generic array's elements (structs, references, nested arrays); empty when absent.
    std::span<const SnoValue> list(const char* field) const;
    /// A typed or generic array of integers, enums or references (-1 for none).
    std::vector<i32> ints(const char* field) const;
    std::vector<u32> uints(const char* field) const;
    std::vector<f32> floats(const char* field) const;
    std::vector<Vector3f> vec3s(const char* field) const;
    std::vector<Vector4f> vec4s(const char* field) const;
    std::span<const u8> bytes(const char* field) const;
    std::span<const u16> words(const char* field) const;

    /// Every path field of this object (`InterpolationPath_*`, `VectorPath`, or
    /// an array of one of them) by field name.
    PathSet paths() const;

    const SnoValue* value() const {
        return m_value;
    }
    bool valid() const {
        return m_value && m_value->isObject();
    }
    const char* type() const {
        return m_type;
    }
    Issues& issues() const {
        return *m_issues;
    }

private:
    const SnoValue* m_value;
    const char* m_type;
    Issues* m_issues;
};

/// A path value in any of its shapes, or nullopt when `v` is not one.
std::optional<InterpPath> readPath(const SnoValue& v);

/// The root of a file, checked to be `typeName`: an invalid Obj with an
/// issue when the file is missing or of another type.
Obj rootOf(const SnoFile* file, const char* typeName, Issues& issues);

/// A polymorphic element's subtype name, from its `dwType` (empty when unknown).
std::string subtypeName(u32 dwType);

/// The CoreTOC name of an id ("" when the id is unknown).
std::string nameOf(const Game& game, i32 snoId);

/// A `MsgTriggeredEvent` (trigger.cpp).
MsgEvent readMsgEvent(const Obj& msg);

/// A `SubObjectNameInfo` (appearance.cpp).
NameInfo readNameInfo(const Obj& info);

/// `CollisionShape`, `ConstraintParameters` and `ClothData` (physics.cpp).
CollisionShape readCollisionShape(const Obj& shape);
Constraint readConstraint(const Obj& constraint);
ClothData readClothData(const Obj& data);

/// `HardpointOffset` lists, male and female (actor.cpp).
HardpointOffsets readHardpointOffsets(const Obj& offsets);

} // namespace whiteout::sno::d4::views

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/ragdoll.h>

#include <algorithm>
#include <optional>

#include "model_reader.h"
#include "structured_data.h"

namespace whiteout::models::ow {

bool Ragdoll::hasPartial() const {
    return std::any_of(shapes.begin(), shapes.end(),
                       [](const RagdollShape& s) { return s.partial == BodyMotion::Dynamic; });
}

bool Ragdoll::hasWhole() const {
    return std::any_of(shapes.begin(), shapes.end(),
                       [](const RagdollShape& s) { return s.whole == BodyMotion::Dynamic; });
}

bool RagdollCommand::simulates(u32 id) const {
    if (mode == RagdollMode::None) {
        return false;
    }
    return bones.empty() || (std::find(bones.begin(), bones.end(), id) != bones.end()) != allBut;
}

namespace detail {

namespace {

// The game's structured fields, by hash. One a file leaves out has its class's default,
// which is what RagdollShape and RagdollJoint start with.
namespace shape {
constexpr u32 kList = 0xCB4D298D;
constexpr u32 kUse = 0x89AABA94;
constexpr u8 kRagdoll = 4; ///< The others are for hits, for walking into and for cloth.
constexpr u32 kForm = 0xD833F59A;
constexpr u32 kBone = 0x30F925F4;
constexpr u32 kGeometry = 0xB7C8314A;
constexpr u32 kCapsuleA = 0x10EFDE90;
constexpr u32 kCapsuleB = 0xC320C90B;
constexpr u32 kSphereCentre = 0xA8D12F28;
constexpr u32 kRadius = 0xED61D926;
constexpr u32 kPoints = 0x88FCECD7;
constexpr u32 kParts = 0xBD18CD91;
constexpr u32 kBody = 0x9B0424EB;
constexpr u32 kWhole = 0x8C9E3EE1;
constexpr u32 kPartial = 0xDDD741A0;
constexpr u32 kDensity = 0x7ACAB593;
constexpr u32 kFriction = 0xF1C1F010;
constexpr u32 kRestitution = 0x3115DC66;
constexpr u32 kRollingResistance = 0xBA0D381D;
constexpr u32 kGravityScale = 0x7CBA482F;
constexpr u32 kWindSpeed = 0xAD269B65;
constexpr u32 kWindFactor = 0x90BC9161;
constexpr u32 kDragFactor = 0x1F8D5CAF;
constexpr u32 kLiftFactor = 0x9F2D1AC3;
constexpr u32 kContactHertz = 0xB8126548;
constexpr u32 kContactDamping = 0x0AB1D1CD;
constexpr u32 kTouches = 0xCBCB2AB9;    ///< A flag for each kind of thing;
constexpr u32 kTouchesRig = 0xED819119; ///< the kind that bodies of this rig are.
} // namespace shape
namespace joint {
constexpr u32 kList = 0x8289A6C9;
constexpr u32 kKind = 0xEC5AB3D6;
constexpr u32 kData = 0x4E9118C5;
constexpr u32 kParent = 0xDC32CB90;
constexpr u32 kChild = 0x9FF21908;
constexpr u32 kFrame = 0x8136927F;
constexpr u32 kPivot = 0xA615266A;
constexpr u32 kCollide = 0x3A90DFFE;
constexpr u32 kFriction = 0xF1C1F010;
constexpr u32 kMotor = 0x9C86233B;
constexpr u32 kMotorHertz = 0x1796C4CC;
constexpr u32 kMotorDamping = 0xFDA8C2F9;
constexpr u32 kLimited = 0x064974E2;
constexpr u32 kShoulderLimited = 0x3C76D873;
constexpr u32 kShoulderLower = 0x491B3D43;
constexpr u32 kShoulderUpper = 0x14B94E9A;
constexpr u32 kConeAngle = 0x3DF8BFE8;
constexpr u32 kConeAzimuth = 0x03B4B3A3;
constexpr u32 kConeTilt = 0x6803A056;
constexpr u32 kRevoluteLower = 0x36DFA655;
constexpr u32 kRevoluteUpper = 0xD2628E96;
constexpr u32 kPrismaticLower = 0x0DAA7ED3;
constexpr u32 kPrismaticUpper = 0xEFB431DF;
constexpr u32 kAngularHertz = 0x6F9A5C11;
constexpr u32 kAngularDamping = 0x944D7E14;
constexpr u32 kLinearHertz = 0xD4029B7C;
constexpr u32 kLinearDamping = 0x1CE8E427;
constexpr u32 kChildPivot = 0xD96B0F12;
constexpr u32 kMinLength = 0xABC68B33;
constexpr u32 kMaxLength = 0x2AFC083F;
constexpr u32 kDistanceHertz = 0x4BC360F5;
constexpr u32 kDistanceDamping = 0x710845A2;
} // namespace joint

RagdollShape readShape(const Instance& item, const Instance& body, u32 bone) {
    RagdollShape s;
    s.form = static_cast<RagdollShape::Form>(item.u32At(shape::kForm).value_or(0));
    s.bone = bone;
    s.whole = static_cast<BodyMotion>(body.u8At(shape::kWhole).value_or(u8(s.whole)));
    s.partial = static_cast<BodyMotion>(body.u8At(shape::kPartial).value_or(u8(s.partial)));
    s.parts = item.has(shape::kParts) ? item.raw(shape::kParts) : s.parts;
    const Instance geometry = item.embedded(shape::kGeometry);
    s.a = geometry.vector3(s.form == RagdollShape::Form::Sphere ? shape::kSphereCentre
                                                                : shape::kCapsuleA);
    s.b = geometry.vector3(shape::kCapsuleB);
    s.radius = geometry.f32At(shape::kRadius).value_or(s.radius);
    if (s.form == RagdollShape::Form::Hull) {
        s.points = geometry.vector3Array(shape::kPoints);
    }
    s.density = body.f32At(shape::kDensity).value_or(s.density);
    s.friction = body.f32At(shape::kFriction).value_or(s.friction);
    s.restitution = body.f32At(shape::kRestitution).value_or(s.restitution);
    s.rollingResistance = body.f32At(shape::kRollingResistance).value_or(s.rollingResistance);
    s.gravityScale = body.f32At(shape::kGravityScale).value_or(s.gravityScale);
    s.windSpeed = body.f32At(shape::kWindSpeed).value_or(s.windSpeed);
    s.windFactor = body.f32At(shape::kWindFactor).value_or(s.windFactor);
    s.dragFactor = body.f32At(shape::kDragFactor).value_or(s.dragFactor);
    s.liftFactor = body.f32At(shape::kLiftFactor).value_or(s.liftFactor);
    s.contactHertz = body.f32At(shape::kContactHertz).value_or(s.contactHertz);
    s.contactDamping = body.f32At(shape::kContactDamping).value_or(s.contactDamping);
    s.collides = body.object(shape::kTouches).u8At(shape::kTouchesRig).value_or(1) != 0;
    return s;
}

/// A joint as its kind has it: the same field is another thing's default in another class.
RagdollJoint readJoint(RagdollJoint::Kind kind, const Instance& data, u32 parent, u32 child) {
    using Kind = RagdollJoint::Kind;
    RagdollJoint j;
    j.kind = kind;
    j.parent = parent;
    j.child = child;
    j.frame = data.quaternion(joint::kFrame);
    j.pivot = data.vector3(joint::kPivot);
    j.collide = data.u8At(joint::kCollide).value_or(0) != 0;
    j.friction = data.f32At(joint::kFriction).value_or(j.friction);
    j.motor = static_cast<RagdollJoint::Motor>(data.u8At(joint::kMotor).value_or(u8(j.motor)));
    j.motorHertz = data.f32At(joint::kMotorHertz).value_or(j.motorHertz);
    j.motorDamping = data.f32At(joint::kMotorDamping).value_or(j.motorDamping);
    j.limited =
        data.u8At(kind == Kind::Shoulder ? joint::kShoulderLimited : joint::kLimited).value_or(1) != 0;
    switch (kind) {
    case Kind::Shoulder:
        j.lower = data.f32At(joint::kShoulderLower).value_or(-1.571f);
        j.upper = data.f32At(joint::kShoulderUpper).value_or(1.571f);
        j.coneAngle = data.f32At(joint::kConeAngle).value_or(0.7854f);
        j.coneAzimuth = data.f32At(joint::kConeAzimuth).value_or(0.0f);
        j.coneTilt = data.f32At(joint::kConeTilt).value_or(0.0f);
        break;
    case Kind::Revolute:
        j.lower = data.f32At(joint::kRevoluteLower).value_or(0.0f);
        j.upper = data.f32At(joint::kRevoluteUpper).value_or(0.0f);
        break;
    case Kind::Prismatic:
        j.lower = data.f32At(joint::kPrismaticLower).value_or(-1.0f);
        j.upper = data.f32At(joint::kPrismaticUpper).value_or(1.0f);
        break;
    case Kind::Weld:
        j.angularHertz = data.f32At(joint::kAngularHertz).value_or(j.angularHertz);
        j.angularDamping = data.f32At(joint::kAngularDamping).value_or(j.angularDamping);
        j.linearHertz = data.f32At(joint::kLinearHertz).value_or(j.linearHertz);
        // Absent where the weld is rigid, which has no use for it.
        j.linearDamping = data.f32At(joint::kLinearDamping).value_or(0.0f);
        break;
    case Kind::Distance:
        j.childPivot = data.vector3(joint::kChildPivot);
        j.minLength = data.f32At(joint::kMinLength).value_or(j.minLength);
        j.maxLength = data.f32At(joint::kMaxLength).value_or(j.maxLength);
        j.hertz = data.f32At(joint::kDistanceHertz).value_or(j.hertz);
        j.damping = data.f32At(joint::kDistanceDamping).value_or(j.damping);
        break;
    case Kind::Spherical:
    case Kind::Empty:
        break;
    }
    return j;
}

} // namespace

void readRagdoll(const StructuredData& data, Model& model) {
    const Instance root = data.root();
    for (const Instance& item : root.embeddedArray(shape::kList)) {
        const u32 form = item.u32At(shape::kForm).value_or(0);
        const auto bone = model.skeleton.find(item.u32At(shape::kBone).value_or(0));
        if (item.u8At(shape::kUse).value_or(0) != shape::kRagdoll || !bone ||
            (form != u32(RagdollShape::Form::Hull) && form != u32(RagdollShape::Form::Capsule) &&
             form != u32(RagdollShape::Form::Sphere))) {
            continue;
        }
        model.ragdoll.shapes.push_back(readShape(item, item.embedded(shape::kBody), *bone));
    }
    for (const Instance& item : root.embeddedArray(joint::kList)) {
        const Instance joint = item.embedded(joint::kData);
        // A bone's GUID, of which a skeleton keeps the low half.
        const auto parent = model.skeleton.find(static_cast<u32>(joint.raw(joint::kParent)));
        const auto child = model.skeleton.find(static_cast<u32>(joint.raw(joint::kChild)));
        const u32 kind = item.u32At(joint::kKind).value_or(0);
        if (parent && child && kind <= u32(RagdollJoint::Kind::Distance)) {
            model.ragdoll.joints.push_back(
                readJoint(static_cast<RagdollJoint::Kind>(kind), joint, *parent, *child));
        }
    }
}

} // namespace detail
} // namespace whiteout::models::ow

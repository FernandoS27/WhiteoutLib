// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "json_readers.h"

namespace whiteout::models::d2r {
namespace detail {
namespace {

bool fail(std::string* error, std::string why) {
    if (error) {
        *error = std::move(why);
    }
    return false;
}

Vector3f vec3(const json::Value* v, f32 fallback) {
    if (!v || !v->isObject()) {
        return Vector3f(fallback, fallback, fallback);
    }
    return Vector3f(v->f32Of("x", fallback), v->f32Of("y", fallback), v->f32Of("z", fallback));
}

Quaternion quat(const json::Value* v) {
    if (!v || !v->isObject()) {
        return Quaternion(0.0f, 0.0f, 0.0f, 1.0f);
    }
    return Quaternion(v->f32Of("x"), v->f32Of("y"), v->f32Of("z"), v->f32Of("w", 1.0f));
}

/// `{translation, rotation, scale}`; absent for `{}`.
std::optional<AttachTransform> attachTransform(const json::Value* v) {
    if (!v || !v->isObject() || !v->find("translation")) {
        return std::nullopt;
    }
    AttachTransform t;
    t.translation = vec3(v->find("translation"), 0.0f);
    t.rotation = vec3(v->find("rotation"), 0.0f);
    t.scale = vec3(v->find("scale"), 1.0f);
    return t;
}

/// An object keyed by small integers written as strings (`"0"`, `"5"`, ...).
template <class F>
void forEachNumbered(const json::Value* v, F&& f) {
    if (!v || !v->isObject()) {
        return;
    }
    for (std::size_t i = 0; i < v->size(); ++i) {
        const json::Member& m = v->memberAt(i);
        char* end = nullptr;
        const long key = std::strtol(m.key.c_str(), &end, 10);
        if (end && *end == '\0' && !m.key.empty()) {
            f(static_cast<i32>(key), m.value);
        }
    }
}

LayerChange layerChange(const json::Value& v) {
    return {v.u32Of("layersToHide"), v.u32Of("layersToShow")};
}

} // namespace

std::string lowerPath(std::string_view path) {
    std::string out(path);
    for (char& c : out) {
        if (c == '\\') {
            c = '/';
        } else if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

bool readUnit(const json::Value& doc, UnitDefinition& out, std::string* error) {
    if (doc.stringOf("type") != "UnitDefinition") {
        return fail(error, "not a unit file");
    }
    out.name = doc.stringOf("name");
    const json::Value& entities = doc.arrayOf("entities");
    for (std::size_t i = 0; i < entities.size(); ++i) {
        const json::Value& e = entities.at(i);
        Entity entity;
        entity.name = e.stringOf("name");
        if (const json::Value* id = e.find("id")) {
            entity.id = static_cast<u64>(id->asI64());
        }
        const json::Value& components = e.arrayOf("components");
        for (std::size_t k = 0; k < components.size(); ++k) {
            const json::Value& c = components.at(k);
            const std::string& type = c.stringOf("type");
            if (type == "UnitRootComponent") {
                out.stateMachinePath = c.stringOf("state_machine_filename");
                out.rotationOverride = quat(c.find("rotationOverride"));
            } else if (type == "SkeletonDefinitionComponent") {
                out.skeletonPath = c.stringOf("filename");
            } else if (type == "VariantDefinitionComponent") {
                out.variantPath = c.stringOf("filename");
            } else if (type == "UnitPartComponent") {
                entity.slot = c.stringOf("part");
                entity.variant = c.stringOf("variant");
            } else if (type == "ModelDefinitionComponent") {
                ModelReference model;
                model.path = c.stringOf("filename");
                model.visibleLayers = c.u32Of("visibleLayers");
                model.lightMask = c.u32Of("lightMask");
                model.shadowMask = c.u32Of("shadowMask");
                entity.model = std::move(model);
            } else if (type == "UnitAttachmentComponent") {
                Attachment a;
                a.itemPath = c.stringOf("filename");
                a.bone = c.stringOf("overrideBoneName");
                a.orientTowardBone = c.stringOf("orientTowardBoneName");
                a.transform = attachTransform(c.find("attachmentTransform"));
                a.stateMachinePath = c.stringOf("attachmentStateMachineFilename");
                if (entity.slot.empty()) {
                    entity.slot = c.stringOf("part");
                    entity.variant = c.stringOf("variant");
                }
                entity.attachment = std::move(a);
            } else if (type == "TransformDefinitionComponent") {
                EntityTransform t;
                t.position = vec3(c.find("position"), 0.0f);
                t.orientation = quat(c.find("orientation"));
                t.scale = vec3(c.find("scale"), 1.0f);
                t.inheritOnlyPosition = c.boolOf("inheritOnlyPosition");
                entity.transform = t;
            } else if (type == "EntityAttachmentDefinitionComponent") {
                entity.targetBone = c.stringOf("targetbone");
            } else if (type == "VfxDefinitionComponent") {
                // Two shipped ones name no file: nothing to play.
                if (!c.stringOf("filename").empty())
                    entity.vfx = EffectReference{c.stringOf("filename"), c.boolOf("hardKillOnDestroy"), false};
            } else if (type == "ObjectEffectDefinitionComponent") {
                if (!c.stringOf("filename").empty())
                    entity.objectEffect = EffectReference{c.stringOf("filename"), false, c.boolOf("isWarlockWeaponVfx")};
            } else if (type == "DefaultAttachmentTransformComponent") {
                forEachNumbered(c.find("defaultTransforms"), [&](i32 location, const json::Value& v) {
                    if (auto t = attachTransform(&v)) {
                        out.defaultAttachTransforms[location] = *t;
                    }
                });
            } else if (type == "OverrideAttachmentTransformComponent") {
                forEachNumbered(c.find("playerClassTransforms"), [&](i32 playerClass, const json::Value& v) {
                    if (auto t = attachTransform(&v)) {
                        out.classAttachTransforms[playerClass] = *t;
                    }
                });
            } else if (type == "ChangeMeshLayersOnAttachComponent") {
                if (const json::Value* d = c.find("defaultLayerChange"); d && d->isObject()) {
                    out.layerChange = layerChange(*d);
                }
                forEachNumbered(c.find("playerClassOverrides"), [&](i32 playerClass, const json::Value& v) {
                    out.classLayerChanges[playerClass] = layerChange(v);
                });
            } else if (type == "PlayerAttachedItemAnimationComponent") {
                const json::Value& table = c.arrayOf("stateMachineTable");
                for (std::size_t t = 0; t < table.size(); ++t) {
                    const json::Value& row = table.at(t);
                    out.classStateMachines.push_back({static_cast<i32>(row.numberOf("playerClass")),
                                                      static_cast<i32>(row.numberOf("attachLocation")),
                                                      row.stringOf("stateMachineFilename")});
                }
            } else if (type == "AimLayersComponent" || type == "EquipmentAnimationLayersComponent") {
                // Only the states they name are kept; the type is still listed.
                const bool aim = type == "AimLayersComponent";
                const json::Value& layers = c.arrayOf(aim ? "aimLayers" : "equipmentLayers");
                for (std::size_t l = 0; l < layers.size(); ++l) {
                    const json::Value& layer = layers.at(l);
                    for (const char* key : {"yawAnimationState", "pitchAnimationState", "animationStateName"}) {
                        const std::string& state = layer.stringOf(key);
                        if (!state.empty() &&
                            std::find(out.layerStates.begin(), out.layerStates.end(), state) == out.layerStates.end()) {
                            out.layerStates.push_back(state);
                        }
                    }
                }
                entity.otherComponents.push_back(type);
            } else {
                entity.otherComponents.push_back(type);
            }
        }
        out.entities.push_back(std::move(entity));
    }
    return true;
}

bool readMonsterAliases(const json::Value& doc, MonsterAliases& out, std::string* error) {
    if (!doc.isObject()) {
        return fail(error, "not a monster alias map");
    }
    for (std::size_t i = 0; i < doc.size(); ++i) {
        const json::Member& m = doc.memberAt(i);
        if (m.value.isString()) {
            out.units[m.key] = m.value.asString();
        }
    }
    return true;
}

bool readLodTable(const json::Value& doc, LodTable& out, std::string* error) {
    if (!doc.isObject()) {
        return fail(error, "not a LOD table");
    }
    for (std::size_t i = 0; i < doc.size(); ++i) {
        const json::Member& m = doc.memberAt(i);
        out.masks[lowerPath(m.key)] = m.value.u32Of("lods");
    }
    return true;
}

} // namespace detail

const EntityTransform* UnitDefinition::rootTransform() const {
    return !entities.empty() && entities.front().transform ? &*entities.front().transform : nullptr;
}

std::vector<const Entity*> UnitDefinition::baseModels() const {
    std::vector<const Entity*> out;
    for (const Entity& e : entities) {
        if (e.model && e.slot.empty()) {
            out.push_back(&e);
        }
    }
    return out;
}

std::vector<std::string> UnitDefinition::slots() const {
    std::vector<std::string> out;
    for (const Entity& e : entities) {
        if (!e.slot.empty() && (e.model || e.attachment) && std::find(out.begin(), out.end(), e.slot) == out.end()) {
            out.push_back(e.slot);
        }
    }
    return out;
}

std::vector<const Entity*> UnitDefinition::slotEntities(std::string_view slot) const {
    std::vector<const Entity*> out;
    for (const Entity& e : entities) {
        if (e.slot == slot && (e.model || e.attachment)) {
            out.push_back(&e);
        }
    }
    return out;
}

std::optional<LayerChange> UnitDefinition::layerChangeFor(i32 playerClass) const {
    if (auto it = classLayerChanges.find(playerClass); it != classLayerChanges.end()) {
        return it->second;
    }
    return layerChange;
}

std::optional<std::string> MonsterAliases::unitFor(std::string_view monster) const {
    if (auto it = units.find(std::string(monster)); it != units.end()) {
        return it->second;
    }
    const std::string lower = detail::lowerPath(monster);
    if (auto it = units.find(lower); it != units.end()) {
        return it->second;
    }
    return std::nullopt;
}

std::optional<u32> LodTable::mask(std::string_view modelPath) const {
    if (auto it = masks.find(detail::lowerPath(modelPath)); it != masks.end()) {
        return it->second;
    }
    return std::nullopt;
}

bool LodTable::hasLod(std::string_view modelPath, u32 lod) const {
    const auto m = mask(modelPath);
    return m && lod < 31 && (*m & (1u << (lod + 1))) != 0;
}

std::optional<i32> slotLocation(std::string_view slot) {
    static constexpr std::string_view kSlots[] = {"head", "torso", "legs", "rarm", "larm", "rhand", "lhand", "shield"};
    for (i32 i = 0; i < 8; ++i) {
        if (slot == kSlots[i]) {
            return i;
        }
    }
    constexpr std::string_view kSpecial = "special";
    if (slot.size() == kSpecial.size() + 1 && slot.substr(0, kSpecial.size()) == kSpecial && slot.back() >= '1' &&
        slot.back() <= '8') {
        return 7 + (slot.back() - '0');
    }
    return std::nullopt;
}

std::string_view defaultAttachBone(i32 location) {
    // D2R.exe's table at 0x141728940.
    switch (location) {
    case 0:
        return "helmet";
    case 5:
        return "R_weapon_attach";
    case 6:
        return "L_weapon_attach";
    case 7:
        return "shield_attach";
    default:
        return {};
    }
}

Quaternion attachRotation(const AttachTransform& transform) {
    // sub_14051FC70: half angles in radians, (qY * qX) * qZ as Hamilton products.
    constexpr f32 kHalfDegree = 3.1415927f / 180.0f * 0.5f;
    const f32 x = transform.rotation.x * kHalfDegree;
    const f32 y = transform.rotation.y * kHalfDegree;
    const f32 z = transform.rotation.z * kHalfDegree;
    const Quaternion qx(std::sin(x), 0.0f, 0.0f, std::cos(x));
    const Quaternion qy(0.0f, std::sin(y), 0.0f, std::cos(y));
    const Quaternion qz(0.0f, 0.0f, std::sin(z), std::cos(z));
    return (qy * qx) * qz;
}

std::string lodPath(std::string_view modelPath, u32 lod) {
    constexpr std::string_view kExt = ".model";
    std::string_view stem = modelPath;
    if (stem.size() >= kExt.size() && detail::lowerPath(stem.substr(stem.size() - kExt.size())) == kExt) {
        stem.remove_suffix(kExt.size());
    }
    return std::string(stem) + "_lod" + std::to_string(lod) + ".model";
}

} // namespace whiteout::models::d2r

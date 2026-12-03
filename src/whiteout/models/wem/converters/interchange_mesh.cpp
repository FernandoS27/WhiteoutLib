// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "interchange_mesh.h"

#include <cmath>

#include "whiteout/models/wem/anim/pose.h"
#include "whiteout/models/wem/geometry/topology.h"
#include "whiteout/models/wem/geometry/triangulation.h"
#include "whiteout/models/wem/skinning/deform.h"

#include "export_sections.h"

namespace whiteout {
namespace models {
namespace wem {

std::vector<u32> SurvivingInputFaces(u32 inputFaceCount, const geom::RepairLog& log) {
    std::vector<u32> survivors;
    survivors.reserve(inputFaceCount);
    std::size_t dropped = 0;
    for (u32 f = 0; f < inputFaceCount; ++f) {
        if (dropped < log.droppedFaces.size() && log.droppedFaces[dropped].index == f) {
            ++dropped;
            continue;
        }
        survivors.push_back(f);
    }
    return survivors;
}

PolygonWalk::PolygonWalk(const Mesh& mesh) {
    // Halfedge layers index the cached connectivity, or the deterministic local
    // build that reproduces its numbering when there is none.
    geom::Topology local;
    const geom::Topology* topology = nullptr;
    if (mesh.hasConnectivity()) {
        topology = &mesh.topology();
    } else {
        if (!local.build(mesh.faceSet()).ok()) {
            return;
        }
        topology = &local;
    }
    const u32 faceCount = topology->faceCount();
    faceOfSlot_.assign(faceCount, kInvalidIndex);
    first_.push_back(0);
    for (u32 f = 0; f < faceCount; ++f) {
        const geom::FaceId face(f);
        if (topology->isDeleted(face)) {
            continue;
        }
        faceOfSlot_[f] = static_cast<u32>(slots_.size());
        slots_.push_back(f);
        for (geom::HalfedgeId h : topology->fh(face)) {
            halfedges_.push_back(h.value());
            vertices_.push_back(topology->from(h).value());
        }
        first_.push_back(static_cast<u32>(halfedges_.size()));
    }
    ok_ = true;
}

u32 PolygonWalk::cornerOf(u32 face, u32 vertex) const {
    const std::span<const u32> corners = vertices(face);
    for (u32 k = 0; k < corners.size(); ++k) {
        if (corners[k] == vertex) {
            return k;
        }
    }
    return kInvalidIndex;
}

std::vector<Matrix44f> SkinningAt(const Document& document, u32 model,
                                  const std::optional<PoseAt>& pose, Diagnostics& diagnostics) {
    std::vector<Matrix44f> skin;
    if (!pose.has_value()) {
        return skin;
    }
    if (pose->clip >= document.clips.size()) {
        diagnostics.warn(DiagCode::ClipTargetMissing,
                         "the requested pose names clip " + std::to_string(pose->clip) +
                             ", which the document does not have; exported at bind");
        return skin;
    }
    if (document.clips[pose->clip].model != model) {
        return skin;
    }
    const ClipPose clip(document, model, pose->clip, pose->worldSeconds, pose->silencedGlobals);
    if (!clip.empty()) {
        clip.skinningAt(pose->seconds, skin);
    }
    return skin;
}

Matrix44f NodeFrame(const Document& document, u32 model, u32 node,
                    const std::optional<PoseAt>& pose) {
    const Model& owner = document.models[model];
    if (pose.has_value() && pose->clip < document.clips.size() &&
        document.clips[pose->clip].model == model) {
        const ClipPose clip(document, model, pose->clip, pose->worldSeconds, pose->silencedGlobals);
        if (!clip.empty()) {
            return clip.frame(node, pose->seconds);
        }
    }
    return ToMatrix(owner.nodes.worldBind(node));
}

std::vector<bool> ClaimedChildModels(const Document& document) {
    std::vector<bool> claimed(document.models.size(), false);
    for (std::size_t m = 0; m < document.models.size(); ++m) {
        for (const Node& node : document.models[m].nodes.nodes) {
            const AttachmentPayload* attachment = std::get_if<AttachmentPayload>(&node.payload);
            if (attachment != nullptr && attachment->model != kInvalidIndex &&
                attachment->model < document.models.size() && attachment->model != m) {
                claimed[attachment->model] = true;
            }
        }
    }
    return claimed;
}

Vector3f PlacePoint(const Matrix44f& m, const Vector3f& p) {
    return {p.x * m.data[0][0] + p.y * m.data[1][0] + p.z * m.data[2][0] + m.data[3][0],
            p.x * m.data[0][1] + p.y * m.data[1][1] + p.z * m.data[2][1] + m.data[3][1],
            p.x * m.data[0][2] + p.y * m.data[1][2] + p.z * m.data[2][2] + m.data[3][2]};
}

Vector3f PlaceDirection(const Matrix44f& m, const Vector3f& d) {
    Vector3f out{d.x * m.data[0][0] + d.y * m.data[1][0] + d.z * m.data[2][0],
                 d.x * m.data[0][1] + d.y * m.data[1][1] + d.z * m.data[2][1],
                 d.x * m.data[0][2] + d.y * m.data[1][2] + d.z * m.data[2][2]};
    const f32 length = std::sqrt(out.x * out.x + out.y * out.y + out.z * out.z);
    return length > 1e-12f ? out * (1.0f / length) : d;
}

namespace {

static_assert(static_cast<u8>(PosedSkip::RestHidden) == static_cast<u8>(SectionSkip::RestHidden),
              "PosedSkip mirrors SectionSkip value for value");

void VisitModel(const Document& document, ProfileId profile, const PosedMeshOptions& options,
                Diagnostics& diagnostics, const std::function<void(const PosedMesh&)>& visit,
                u32 modelIndex, const Matrix44f* placement, u32 depth) {
    // A placed child model plays its own clip, when the caller names one.
    const std::optional<PoseAt> pose =
        placement == nullptr ? options.pose : options.childPose ? options.childPose(modelIndex) : std::nullopt;
    const Model& model = document.models[modelIndex];
    const ProfileMaterialSet* set = model.setFor(profile);
    const u32 look = set != nullptr ? set->defaultLook : 0;

    std::vector<std::optional<FlatSurface>> surfaces(model.materialSlots.size());
    std::vector<SlotDrawState> drawStates(model.materialSlots.size());
    for (u32 slot = 0; slot < model.materialSlots.size(); ++slot) {
        const Material* resolved = Resolve(model, slot, profile, look);
        if (resolved == nullptr) {
            continue;
        }
        surfaces[slot] = FlattenSurface(document, *resolved);
        drawStates[slot] = SlotDrawState{surfaces[slot]->invisible, surfaces[slot]->gameComposited};
    }
    // A posed walk hides what the pose's moment hides, not the default look.
    const bool posedHere = pose.has_value() && pose->clip < document.clips.size() &&
                           document.clips[pose->clip].model == modelIndex;
    std::vector<std::vector<u8>> channelValues;
    if (posedHere) {
        ClipPose(document, modelIndex, pose->clip, pose->worldSeconds, pose->silencedGlobals)
            .channelsAt(pose->seconds, channelValues);
    }
    const DefaultLookAlpha defaultLook =
        !channelValues.empty() ? DefaultLookAlpha::AtPose(model, profile, look, channelValues)
                               : DefaultLookAlpha(document, model, modelIndex, profile, look);
    const std::vector<Matrix44f> skin = SkinningAt(document, modelIndex, pose, diagnostics);

    for (u32 meshIndex = 0; meshIndex < model.meshes.size(); ++meshIndex) {
        const Mesh& mesh = model.meshes[meshIndex];
        const PolygonWalk walk(mesh);
        if (!walk.ok() || walk.faceCount() == 0) {
            continue;
        }
        PosedMesh posed;
        posed.model = modelIndex;
        posed.mesh = meshIndex;
        posed.source = &mesh;
        posed.surfaces = &surfaces;
        if (skin.empty()) {
            const std::span<const Vector3f> rest =
                mesh.attributes.get<Vector3f>(geom::names::kPosition, geom::Domain::Vertex);
            posed.positions.assign(rest.begin(), rest.end());
        } else {
            posed.positions = skinning::DeformMesh(mesh, skin);
        }
        if (placement != nullptr) {
            for (Vector3f& p : posed.positions) {
                p = PlacePoint(*placement, p);
            }
        }
        std::vector<Vector3f> cornerNormals;
        if (options.normals) {
            if (skin.empty()) {
                const std::span<const Vector3f> rest =
                    mesh.attributes.get<Vector3f>(geom::names::kNormal, geom::Domain::Halfedge);
                cornerNormals.assign(rest.begin(), rest.end());
            } else {
                cornerNormals = skinning::DeformNormals(mesh, skin);
            }
            if (placement != nullptr) {
                for (Vector3f& n : cornerNormals) {
                    n = PlaceDirection(*placement, n);
                }
            }
        }

        std::vector<u32> triangles;
        std::vector<u32> triangleFace;
        geom::TriangulateMesh(mesh, triangles, &triangleFace);
        std::vector<std::vector<u32>> trianglesOfFace(walk.faceCount());
        for (std::size_t t = 0; t < triangleFace.size(); ++t) {
            const u32 face = walk.faceOfSlot(triangleFace[t]);
            if (face != kInvalidIndex) {
                trianglesOfFace[face].push_back(static_cast<u32>(t));
            }
        }

        const std::span<const u32> sectionOf = mesh.faceSections();
        SectionSkipCounts skipped;
        for (u32 f = 0; f < walk.faceCount(); ++f) {
            const u32 slot = walk.slot(f);
            const u32 section = slot < sectionOf.size() ? sectionOf[slot] : 0;
            const u32 materialSlot =
                section < mesh.sections.size() ? mesh.sections[section].materialSlot : kInvalidIndex;
            const bool bound = materialSlot < surfaces.size() && surfaces[materialSlot].has_value();
            const SectionSkip skip =
                SkipSection(mesh, meshIndex, section, materialSlot, profile,
                            bound ? &drawStates[materialSlot] : nullptr, &defaultLook);
            if (skip == SectionSkip::NotInProfile) {
                skipped.count(skip);
                continue;
            }
            if (options.keepSection) {
                const PosedSection asked{modelIndex, meshIndex, section, materialSlot,
                                         static_cast<PosedSkip>(skip)};
                if (!options.keepSection(asked)) {
                    continue;
                }
            } else if (skip != SectionSkip::None) {
                skipped.count(skip);
                continue;
            }
            // A front-culled face draws its back: the same surface wound the
            // other way round.
            const bool reverse = bound && surfaces[materialSlot]->cull == CullMode::Front;
            const std::span<const u32> hs = walk.halfedges(f);
            const std::span<const u32> vs = walk.vertices(f);
            const auto emit = [&](u32 a, u32 b, u32 c) {
                const u32 ks[3] = {a, reverse ? c : b, reverse ? b : c};
                for (const u32 k : ks) {
                    posed.triangles.push_back(vs[k]);
                    posed.corners.push_back(hs[k]);
                    if (!cornerNormals.empty()) {
                        posed.normals.push_back(hs[k] < cornerNormals.size() ? cornerNormals[hs[k]]
                                                                              : Vector3f{0.0f, 0.0f, 0.0f});
                    }
                }
                posed.faceSlot.push_back(slot);
                posed.section.push_back(section);
            };
            if (hs.size() == 3) {
                emit(0, 1, 2);
            } else {
                for (const u32 t : trianglesOfFace[f]) {
                    u32 ks[3];
                    bool whole = true;
                    for (u32 c = 0; c < 3; ++c) {
                        ks[c] = walk.cornerOf(f, triangles[t * 3 + c]);
                        whole = whole && ks[c] != kInvalidIndex;
                    }
                    if (whole) {
                        emit(ks[0], ks[1], ks[2]);
                    }
                }
            }
        }
        skipped.report(diagnostics, mesh.name, meshIndex, profile);
        if (!posed.triangles.empty()) {
            visit(posed);
        }
    }

    if (!options.bakeChildModels || depth > 8) {
        return;
    }
    for (u32 i = 0; i < model.nodes.size(); ++i) {
        const AttachmentPayload* attachment =
            std::get_if<AttachmentPayload>(&model.nodes.nodes[i].payload);
        if (attachment == nullptr || attachment->model == kInvalidIndex ||
            attachment->model >= document.models.size() || attachment->model == modelIndex) {
            continue;
        }
        Matrix44f frame = NodeFrame(document, modelIndex, i, pose);
        if (placement != nullptr) {
            frame = frame * *placement;
        }
        VisitModel(document, profile, options, diagnostics, visit, attachment->model, &frame, depth + 1);
    }
}

} // namespace

void ForEachPosedMesh(const Document& document, ProfileId profile, const PosedMeshOptions& options,
                      Diagnostics& diagnostics, const std::function<void(const PosedMesh&)>& visit) {
    const std::vector<bool> claimed = ClaimedChildModels(document);
    for (u32 m = 0; m < document.models.size(); ++m) {
        if (options.bakeChildModels && claimed[m]) {
            continue;
        }
        VisitModel(document, profile, options, diagnostics, visit, m, nullptr, 0);
    }
}

void ForEachPosedMesh(const Document& document, ProfileId profile,
                      const std::optional<PoseAt>& pose, bool bakeChildModels,
                      Diagnostics& diagnostics, const std::function<void(const PosedMesh&)>& visit) {
    PosedMeshOptions options;
    options.pose = pose;
    options.bakeChildModels = bakeChildModels;
    ForEachPosedMesh(document, profile, options, diagnostics, visit);
}

} // namespace wem
} // namespace models
} // namespace whiteout

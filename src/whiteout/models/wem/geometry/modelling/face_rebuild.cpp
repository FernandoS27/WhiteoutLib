// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "face_rebuild.h"

#include <algorithm>
#include <cstddef>
#include <utility>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

FaceRebuild::FaceRebuild(const Mesh& mesh, Start start)
    : snapshot_(detail::snapshotCornersBuilt(mesh)) {
    if (!snapshot_.empty()) {
        const u32 highest = *std::max_element(snapshot_.begin(), snapshot_.end());
        ordinalOf_.assign(static_cast<std::size_t>(highest) + 1, kInvalidId);
        for (u32 c = 0; c < snapshot_.size(); ++c) {
            ordinalOf_[snapshot_[c]] = c;
        }
    }
    if (start == Start::Identity) {
        mapping_ = detail::identityMapping(mesh);
        bases_.assign(mapping_.faces.faceCount() + 1, 0);
        for (std::size_t f = 0; f < mapping_.faces.faceCount(); ++f) {
            bases_[f + 1] = bases_[f] + mapping_.faces.faceValence[f];
        }
    }
}

u32 FaceRebuild::ordinal(HalfedgeId h) const {
    const std::size_t at = static_cast<std::size_t>(h.index());
    return at < ordinalOf_.size() ? ordinalOf_[at] : kInvalidId;
}

u32 FaceRebuild::addVertex(u32 source) {
    mapping_.vertexSource.push_back(source);
    return static_cast<u32>(mapping_.vertexSource.size() - 1);
}

std::vector<u32> FaceRebuild::addVertices(std::span<const u8> keep) {
    std::vector<u32> newId(keep.size(), kInvalidId);
    for (u32 v = 0; v < keep.size(); ++v) {
        if (keep[v] != 0) {
            newId[v] = addVertex(v);
        }
    }
    return newId;
}

u32 FaceRebuild::addFace(std::span<const Corner> corners, u32 sourceFace) {
    const u32 slot = faceCount();
    mapping_.faces.faceValence.push_back(static_cast<u32>(corners.size()));
    for (const Corner& corner : corners) {
        mapping_.faces.cornerVertex.push_back(corner.vertex);
        mapping_.cornerSource.push_back(corner.source);
    }
    mapping_.faceSource.push_back(sourceFace);
    return slot;
}

void FaceRebuild::reverseFace(u32 face) {
    const auto first = static_cast<std::ptrdiff_t>(bases_[face]);
    const auto last = static_cast<std::ptrdiff_t>(bases_[face + 1]);
    const auto corners = mapping_.faces.cornerVertex.write();
    std::reverse(corners.begin() + first, corners.begin() + last);
    std::reverse(mapping_.cornerSource.begin() + first, mapping_.cornerSource.begin() + last);
}

void FaceRebuild::setFace(u32 face, std::span<const Corner> corners) {
    for (u32 k = 0; k < corners.size(); ++k) {
        mapping_.faces.cornerVertex.set(bases_[face] + k, corners[k].vertex);
        mapping_.cornerSource[bases_[face] + k] = corners[k].source;
    }
}

std::vector<FaceRebuild::Loop> FaceRebuild::unpack() const {
    std::vector<Loop> loops(faceCount());
    std::size_t at = 0;
    for (std::size_t f = 0; f < loops.size(); ++f) {
        for (u32 k = 0; k < mapping_.faces.faceValence[f]; ++k, ++at) {
            loops[f].push_back({mapping_.faces.cornerVertex[at], mapping_.cornerSource[at]});
        }
    }
    return loops;
}

void FaceRebuild::repack(const std::vector<Loop>& loops, std::span<const u32> sources) {
    mapping_.faces.faceValence.clear();
    mapping_.faces.cornerVertex.clear();
    mapping_.cornerSource.clear();
    for (const Loop& loop : loops) {
        mapping_.faces.faceValence.push_back(static_cast<u32>(loop.size()));
        for (const Corner& corner : loop) {
            mapping_.faces.cornerVertex.push_back(corner.vertex);
            mapping_.cornerSource.push_back(corner.source);
        }
    }
    mapping_.faceSource.insert(mapping_.faceSource.end(), sources.begin(), sources.end());
}

u32 FaceRebuild::addWall(const u32 (&loop)[4], const HalfedgeId (&sources)[4], u32 sourceFace) {
    Corner corners[4] = {};
    u32 n = 0;
    for (u32 i = 0; i < 4; ++i) {
        if (n != 0 && corners[n - 1].vertex == loop[i]) {
            continue;
        }
        corners[n] = {loop[i], ordinal(sources[i])};
        ++n;
    }
    if (n > 1 && corners[n - 1].vertex == corners[0].vertex) {
        --n;
    }
    if (n < 3) {
        return kInvalidId;
    }
    return addFace(std::span<const Corner>(corners, n), sourceFace);
}

bool FaceRebuild::commit(Mesh& into) {
    mapping_.faces.vertexCount = static_cast<u32>(mapping_.vertexSource.size());
    result_ = detail::rebuild(into, std::move(mapping_), snapshot_);
    return result_.ok && (acceptRepair_ || !result_.repair.changed);
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout

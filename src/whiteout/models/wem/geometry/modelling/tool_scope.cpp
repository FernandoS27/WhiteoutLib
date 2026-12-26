// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "tool_scope.h"

#include <cassert>
#include <span>
#include <utility>
#include <vector>

#include "../modelling_common.h"
#include "kit.h"

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

ToolScope::ToolScope(Mesh& mesh) : mesh_(mesh) {
#ifndef NDEBUG
    handed_ = fingerprintOf(mesh_);
#endif
}

ToolScope::~ToolScope() {
    if (before_ && plan_.refused()) {
        mesh_ = *before_;
    }
}

bool ToolScope::connect() {
    if (refused()) {
        return false;
    }
    if (mesh_.hasConnectivity()) {
        return true;
    }
    if (!mesh_.ensureConnectivity().ok()) {
        refuse(ModelRefusal::NoConnectivity);
        return false;
    }
#ifndef NDEBUG
    handed_ = fingerprintOf(mesh_); // the build adds connectivity, nothing else
#endif
    return true;
}

std::vector<u32> ToolScope::faces(std::vector<u32> ids) {
    if (!connect()) {
        return {};
    }
    ids = liveFaces(topology(), std::move(ids));
    if (ids.empty()) {
        refuse(ModelRefusal::EmptySelection);
    }
    return ids;
}

std::vector<u32> ToolScope::edges(std::vector<u32> ids) {
    if (!connect()) {
        return {};
    }
    ids = liveEdges(topology(), std::move(ids));
    if (ids.empty()) {
        refuse(ModelRefusal::EmptySelection);
    }
    return ids;
}

std::vector<u32> ToolScope::vertices(std::vector<u32> ids) {
    if (!connect()) {
        return {};
    }
    ids = liveVertices(topology(), std::move(ids));
    if (ids.empty()) {
        refuse(ModelRefusal::EmptySelection);
    }
    return ids;
}

Mesh& ToolScope::arm() {
    if (!before_) {
        assert(!committed_ && "armed after commit()");
        assert(fingerprintOf(mesh_) == handed_ && "the mesh was written before arm()");
        before_ = std::make_shared<const Mesh>(mesh_);
    }
    return mesh_;
}

Mesh& ToolScope::commit() {
    if (!before_ && !committed_) {
        assert(fingerprintOf(mesh_) == handed_ && "the mesh was written before commit()");
    }
    committed_ = true;
    return mesh_;
}

ModelPlan ToolScope::refuse(ModelRefusal why) {
    assert((before_ || !committed_) && "refused after commit()");
    plan_ = ModelPlan{};
    plan_.refusal = why;
    ModelPlan out;
    out.refusal = why;
    return out;
}

ModelPlan ToolScope::done() {
    if (plan_.refused()) {
        return refuse(plan_.refusal);
    }
    return std::exchange(plan_, ModelPlan{});
}

ToolScope::Fingerprint ToolScope::fingerprintOf(const Mesh& mesh) {
    Fingerprint out;
    out.vertices = mesh.vertexCount();
    out.faces = mesh.faceCount();
    out.corners = mesh.hasConnectivity() ? mesh.topology().halfedgeCount() : 0u;
    // FNV-1a over the positions' bytes.
    out.places = 14695981039346656037ull;
    const std::span<const Vector3f> places = positionsOf(mesh);
    const auto* bytes = reinterpret_cast<const unsigned char*>(places.data());
    for (std::size_t i = 0; i < places.size_bytes(); ++i) {
        out.places = (out.places ^ bytes[i]) * 1099511628211ull;
    }
    return out;
}

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout

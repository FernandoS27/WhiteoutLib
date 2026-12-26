// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <memory>
#include <vector>

#include <whiteout/models/wem/geometry/modelling/plan.h>

namespace whiteout {
namespace models {
namespace wem {
namespace geom {

namespace modellingdetail {

/// One tool's run (§3.1): the plan it makes and, once armed, the mesh as it
/// came in, put back when the run ends refused. A refused run hands out its
/// refusal and nothing else (Q2).
///
/// `arm` and `commit` are the one way to a writable mesh. `arm` takes the
/// snapshot first: a tool reads through `mesh` and arms where it first writes,
/// so a check that refuses before then costs no copy. A tool that writes only
/// once nothing can refuse any more commits instead, and takes no copy at all.
class ToolScope {
public:
    explicit ToolScope(Mesh& mesh);
    ~ToolScope();
    ToolScope(const ToolScope&) = delete;
    ToolScope& operator=(const ToolScope&) = delete;

    ModelPlan& plan() {
        return plan_;
    }
    bool refused() const {
        return plan_.refused();
    }
    const Mesh& mesh() const {
        return mesh_;
    }
    /// Valid once `connect` holds.
    const Topology& topology() const {
        return static_cast<const Mesh&>(mesh_).topology();
    }

    /// Whether the mesh has its connectivity, built here when it has none;
    /// refuses NoConnectivity when it cannot be built.
    bool connect();
    /// The faces of @p ids that exist, ascending and each once, once `connect`
    /// holds; refuses EmptySelection when none does.
    std::vector<u32> faces(std::vector<u32> ids);
    std::vector<u32> edges(std::vector<u32> ids);
    std::vector<u32> vertices(std::vector<u32> ids);

    /// The mesh to write. The first call takes the snapshot.
    Mesh& arm();
    /// The mesh to write once the run cannot refuse: no snapshot. A refusal
    /// after it is a bug.
    Mesh& commit();
    /// The snapshot, the mesh as it came in (Chamfer keeps it, Q3); null
    /// before `arm`.
    const std::shared_ptr<const Mesh>& before() const {
        return before_;
    }

    /// One part left as it was, for @p why; the result line names the first
    /// part's reason.
    void keep(ModelRefusal why) {
        ++plan_.kept;
        if (plan_.keptBecause == ModelRefusal::None) {
            plan_.keptBecause = why;
        }
    }
    /// Refuses for @p why: the plan cleared, @p why alone kept.
    ModelPlan refuse(ModelRefusal why);
    /// The plan to return; refused, its refusal alone.
    ModelPlan done();

private:
    /// What `arm` checks has not changed since the mesh was handed over. Kept
    /// in every build, so the layout does not depend on NDEBUG.
    struct Fingerprint {
        u32 vertices = 0;
        u32 faces = 0;
        u32 corners = 0;
        u64 places = 0;
        bool operator==(const Fingerprint&) const = default;
    };
    static Fingerprint fingerprintOf(const Mesh& mesh);

    Mesh& mesh_;
    ModelPlan plan_;
    std::shared_ptr<const Mesh> before_;
    bool committed_ = false;
    Fingerprint handed_;
};

} // namespace modellingdetail

} // namespace geom
} // namespace wem
} // namespace models
} // namespace whiteout

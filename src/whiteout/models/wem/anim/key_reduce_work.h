// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file key_reduce_work.h
 * @brief What tier 2 of the key reducer (`key_reduce_tolerance.cpp`) shares
 *        with the curve fit (`curve_fit.cpp`): one clip's tracks as their rule
 *        reads them, the skeleton's bound on a span's error, and the final
 *        check against the skinned mesh (EDIT_MODE_KEY_OPTIMIZE_DESIGN.md §4,
 *        SC2_CURVE_LIFT_DESIGN.md §1.4). Internal.
 */

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <set>
#include <span>
#include <thread>
#include <vector>

#include <whiteout/models/wem/anim/animator.h>
#include <whiteout/models/wem/anim/key_reduce.h>
#include <whiteout/models/wem/anim/stages.h>

#include "key_reduce_common.h"

namespace whiteout {
namespace models {
namespace wem {
namespace keys {

constexpr f64 kInfeasible = std::numeric_limits<f64>::infinity();

// ---- One key of any value type -------------------------------------------------------

using FValue = std::array<f32, 4>;

struct FKey {
    i32 ms = 0;
    FValue value{};
    FValue in{};
    FValue out{};
    i32 source = -1;
};

/// Floats in one element of @p type; none for an integer.
inline std::size_t kFloatsOf(geom::AttrType type) {
    return type == geom::AttrType::U32 ? 0 : geom::AttrTypeSize(type) / sizeof(f32);
}

template <class T>
FValue ToF(const T& v) {
    FValue out{};
    std::memcpy(out.data(), &v, sizeof(T));
    return out;
}

template <class T>
T FromF(const FValue& v) {
    T out{};
    std::memcpy(&out, v.data(), sizeof(T));
    return out;
}

template <class T>
Key<T> ToKey(const FKey& k) {
    Key<T> out;
    out.ms = k.ms;
    out.value = FromF<T>(k.value);
    out.in = FromF<T>(k.in);
    out.out = FromF<T>(k.out);
    out.source = k.source;
    return out;
}

/// How a track's error is measured (§4.1, §4.2).
enum class Kind : u8 {
    Node,     ///< A transform of a node of a single-layer clip: the skeleton.
    Colour,   ///< Alpha, colour, a blend weight: absolute, 0 and 1 exact.
    Uv,       ///< UV translation and scale.
    UvTurn,   ///< UV rotation.
    Relative, ///< Scalars in units of their own: of the clip's peak.
    Exact,    ///< Discrete, or a transform the layers blend: float noise only.
};

Kind KindOf(const AnimChannel& channel, bool layered);

/// One sub-track of the clip being reduced, as its rule reads it.
struct Track {
    u32 container = 0;
    u32 index = 0;
    const AnimChannel* channel = nullptr;
    geom::AttrType type = geom::AttrType::F32;
    bool quat = false;
    ReadRule rule = ReadRule::Wc3;
    Interpolation interp = Interpolation::Linear;     ///< Between two keys of `cur`, as the rule reads them.
    Interpolation origInterp = Interpolation::Linear; ///< Between two keys of `orig`.
    Interpolation stored = Interpolation::Linear;     ///< The sub-track's own.
    Kind kind = Kind::Exact;
    u32 node = kInvalidNode;
    bool reducible = false; ///< In scope, and on a channel whose clips agree.
    /// A rotation read as a unit turn, both its keys' spans and the original:
    /// a curve fit's comparison sets aside the sag of a raw lerp
    /// (SC2_CURVE_LIFT_DESIGN.md §4.1, D8a).
    bool turns = false;
    std::vector<FKey> orig; ///< The keys as they were.
    std::vector<FKey> cur;  ///< With any refitted tangents.
    std::vector<u8> fixed;
    std::vector<u8> kept;
    std::vector<u32> prev;
    std::vector<u32> next;
    std::vector<u32> version;
    f64 noise = 0.0;
    f64 scale = 1.0; ///< A non-node kind's tolerance, in its units.
    bool curved = false;
    bool refit = false; ///< Smooth, so the tangents facing a span may be refit.
};

/// @p t read between @p a and @p b at @p ms, as @p interp.
FValue PairF(const Track& t, Interpolation interp, const FKey& a, const FKey& b, i32 ms);
/// The same as the track's `interp`.
FValue PairF(const Track& t, const FKey& a, const FKey& b, i32 ms);

/// The original track's read at @p ms, inside its key range.
FValue OrigAt(const Track& t, i32 ms);

/// The two tangents facing a span refit to the original curve at @p samples by
/// least squares; left as they are where the fit is singular.
void Refit(const Track& t, FKey& a, FKey& c, const std::vector<i32>& samples);

// ---- The skeleton (§4.2) --------------------------------------------------------------

struct Rep {
    Vector3f position;
    std::vector<geom::Influence> influences; ///< Normalised, as the renderer divides.
};

struct Skeleton {
    Animator::Composition order;
    std::vector<std::vector<u32>> subtree; ///< Each node and its descendants, parents first.
    /// Every descendant takes the node's frame whole (no don't-inherit flag,
    /// no camera), so a change of it moves them all by one matrix.
    std::vector<u8> carries;
    std::vector<f64> reach;
    std::vector<f64> share; ///< The node's share of ε.
    std::vector<u8> floored; ///< Carries what the file does not describe.
    std::vector<Vector3f> centre;
    std::vector<std::vector<Rep>> reps; ///< The Mesh measure's extreme vertices.
};

Skeleton SkeletonOf(const Document& document, u32 model, const Animator& animator, f64 height,
                    const KeyReduceOptions& options);

/// How far anything @p node carries can have moved, from the skinning matrix
/// it had to the one it has now.
f64 BoundError(const Skeleton& sk, u32 node, const Matrix44f& was, const Matrix44f& now);

// ---- One clip ------------------------------------------------------------------------

class Crew;

struct Context {
    const Skeleton* sk = nullptr;
    const Animator* animator = nullptr;
    f64 epsilon = 0.0;
    KeyReduceOptions::Measure measure = KeyReduceOptions::Measure::Skeleton;
    const std::function<bool()>* cancelled = nullptr;
    Crew* crew = nullptr; ///< Who else may take part of the clip; null: no one.
};

/// Where one node stands at one check time: enough to bound how far a change
/// above it moves what it carries, for less than composing it (`NodeCost`).
struct Standing {
    Vector3f centre;  ///< The middle of what it carries, as `cur` places it.
    f32 reach = 0.0f; ///< How far from there anything it carries can be.
    f32 error = 0.0f; ///< `BoundError` from where it was, with room for rounding.
};

struct ClipWork {
    u32 clip = 0;
    i32 origin = 0;
    std::vector<Track> tracks;
    std::vector<i32> checkMs; ///< Clip-local.
    std::vector<std::vector<Matrix44f>> origSkin;
    std::vector<Pose> cur;
    std::vector<std::vector<Standing>> standing; ///< Of `cur`, per check time and node; empty until `Stand`.
    bool cancelled = false; ///< Stopped part way: the clip stays as it was.
};

/// How `BuildClip` reads a clip for a caller other than the reducer.
struct BuildFlags {
    /// The 120 Hz grid between keys whatever the tracks: a fit's spans are
    /// cubics of its own making (SC2_CURVE_LIFT_DESIGN.md §4.1).
    bool denseChecks = false;
    /// `Track::turns` on every `Sc2` rotation (D8a); the animator given then
    /// normalises its rotations too.
    bool turns = false;
};

/// True once the run is to stop. Asked ahead of every span: one can take
/// longer to judge than a stopped run may go on.
bool Cancelled(const Context& ctx);

void SetLocal(Transform& local, const Track& t, const FValue& v);

/// The check times inside `[from, to)` on the track's own clock.
std::pair<std::size_t, std::size_t> CheckRange(const ClipWork& w, i32 from, i32 to);

/// Finds @p w's `standing`, which `NodeCost` then keeps up. Without it every
/// node under a changed one is composed and measured.
void Stand(ClipWork& w, const Skeleton& sk);

/// The worst share of its ε any node under @p t's node uses at the check
/// times in `[a, c)`, with @p t read as @p a then @p c; on a `Stand`ing clip,
/// one that uses under a hundredth may be passed over. With @p commit the
/// poses keep the change. Two nodes neither of which carries the other may be
/// costed at once: each writes what is under it and no more.
f64 NodeCost(ClipWork& w, const Context& ctx, const Track& t, const FKey& a, const FKey& c, bool commit);

/// @p knots and, between each two, samples at 120 Hz, at most 16 of them.
std::vector<i32> Between(std::vector<i32> knots);

/// The samples a non-node track is judged at in `[from, to)`.
std::vector<i32> ChannelSamples(const Track& t, i32 from, i32 to);

/// The cost of a non-node track read with @p a and @p c adjacent.
f64 ChannelCost(const Track& t, const FKey& a, const FKey& c);

// ---- Building --------------------------------------------------------------------------

Pose PoseAt(const Animator& animator, u32 clip, i32 ms);

bool InList(const std::vector<u32>& list, u32 value);

/// The channels @p clip reduces: its own list, else every clip's.
const std::vector<u32>& ChannelsFor(const KeyReduceOptions& options, u32 clip);

ClipWork BuildClip(const Document& document, u32 model, u32 clip, const Animator& animator,
                   const std::set<u32>& agreeing, const KeyReduceOptions& options, const BuildFlags& flags = {});

// ---- The mesh measure (§4.3) ------------------------------------------------------------

/// Every mesh of the model with what the measure needs of it, found once.
struct MeshData {
    const Mesh* mesh = nullptr;
    std::vector<std::vector<geom::Influence>> bindings;
    std::vector<f32> area;     ///< Each vertex's share of face area.
    std::vector<u32> dominant; ///< The node weighing most on each vertex.
    std::vector<u32> bones;    ///< Every node its deform can read: its skin's, its sections' rigid ones.
    bool bounded = false;      ///< Every position small enough that no deform of it overflows.
};

std::vector<MeshData> MeshesOf(const Model& model);

/// The grid a clip is measured on: its keys, and 120 Hz between them.
std::vector<i32> DenseTimes(const Clip& clip);

struct Measured {
    f32 maxError = 0.0f;
    f64 squared = 0.0; ///< Area-weighted sum of squares.
    f64 weight = 0.0;
    std::vector<f32> nodeMax;
    std::vector<f64> nodeSquared;
    std::vector<f64> nodeWeight;
    std::vector<std::vector<f32>> vertexMax; ///< Per mesh.
};

/// Palettes of @p clip at @p times; with @p runner, posed through the
/// constraint and IK stages too (SC2_CURVE_LIFT_DESIGN.md §4.5).
std::vector<std::vector<Matrix44f>> Palettes(const Animator& animator, u32 clip, const std::vector<i32>& times,
                                             const StageRunner* runner = nullptr);

Measured Compare(const std::vector<MeshData>& meshes, u32 nodes, const std::vector<std::vector<Matrix44f>>& was,
                 const std::vector<std::vector<Matrix44f>>& now);

/// Keys per clip and per node of a document's clips.
struct KeyCounts {
    std::vector<u64> clips;
    std::vector<u64> nodes;
};

KeyCounts CountsOf(const Document& document, u32 model, const std::vector<u32>& clips);

void Rows(const KeyCounts& before, const KeyCounts& after, const std::vector<u32>& clips,
          const std::vector<Measured>& measured, KeyReduceReport& report);

std::vector<u32> ClipsOf(const Document& document, u32 model, const std::vector<u32>& wanted);

/// The threads @p asked for: 0 is as many as the hardware runs.
inline u32 HandsFor(u32 asked) {
    return asked != 0 ? asked : std::max(1u, std::thread::hardware_concurrency());
}

template <class F>
void Parallel(std::size_t count, u32 threads, F&& work) {
    const u32 used = static_cast<u32>(std::min<std::size_t>(HandsFor(threads), count));
    std::atomic<std::size_t> nextItem{0};
    const auto run = [&] {
        for (std::size_t i = nextItem++; i < count; i = nextItem++) {
            work(i);
        }
    };
    if (used <= 1) {
        run();
        return;
    }
    std::vector<std::thread> pool;
    for (u32 t = 0; t < used; ++t) {
        pool.emplace_back(run);
    }
    for (std::thread& thread : pool) {
        thread.join();
    }
}

/// `Parallel` whose items may themselves be split: a thread with nothing left
/// to begin takes part in what the others are still at, so the longest clip is
/// not the work of one thread while the rest stand by.
class Crew {
public:
    using Work = std::function<void(std::size_t)>;

    /// @p threads in all, the one that calls `Run` among them.
    explicit Crew(u32 threads) {
        for (u32 t = 1; t < threads; ++t) {
            hands_.emplace_back([this] { Serve(); });
        }
    }
    ~Crew() {
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            closing_ = true;
        }
        posted_.notify_all();
        for (std::thread& hand : hands_) {
            hand.join();
        }
    }
    Crew(const Crew&) = delete;
    Crew& operator=(const Crew&) = delete;

    /// @p work on 0 to @p count, back once all are done. Callable from @p work.
    void Run(std::size_t count, const Work& work) {
        if (count < 2 || hands_.empty()) {
            for (std::size_t i = 0; i < count; ++i) {
                work(i);
            }
            return;
        }
        Job job{&work, count, 0, count};
        std::unique_lock<std::mutex> lock(mutex_);
        jobs_.push_back(&job);
        posted_.notify_all();
        while (job.next < job.count) {
            Take(job, lock);
        }
        finished_.wait(lock, [&job] { return job.left == 0; });
    }

private:
    struct Job {
        const Work* work;
        std::size_t count;
        std::size_t next;
        std::size_t left;
    };

    /// One item of @p job, which has one, with the lock down meanwhile. The
    /// job is off the list once its last item is begun, and gone once done.
    void Take(Job& job, std::unique_lock<std::mutex>& lock) {
        const std::size_t item = job.next++;
        if (job.next == job.count) {
            std::erase(jobs_, &job);
        }
        lock.unlock();
        (*job.work)(item);
        lock.lock();
        if (--job.left == 0) {
            finished_.notify_all();
        }
    }

    void Serve() {
        std::unique_lock<std::mutex> lock(mutex_);
        while (true) {
            posted_.wait(lock, [this] { return closing_ || !jobs_.empty(); });
            if (jobs_.empty()) {
                return;
            }
            Take(*jobs_.back(), lock); // The newest: part of what is under way.
        }
    }

    std::mutex mutex_;
    std::condition_variable posted_;
    std::condition_variable finished_;
    std::vector<Job*> jobs_;
    bool closing_ = false;
    std::vector<std::thread> hands_;
};

} // namespace keys
} // namespace wem
} // namespace models
} // namespace whiteout

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/wem/rigging/limbs.h"

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <string>

namespace whiteout {
namespace models {
namespace wem {

namespace {

constexpr u32 kNone = kInvalidNode;

bool Contains(const std::vector<u32>& list, u32 value) {
    return std::find(list.begin(), list.end(), value) != list.end();
}

Vector3f PointOf(const NodeTree& tree, u32 node) {
    return tree.rig == RigConvention::PivotRelative ? tree.nodes[node].pivot : tree.worldBind(node).translation;
}

std::string LowerName(const NodeTree& tree, u32 node) {
    std::string out = tree.nodes[node].name;
    for (char& c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool NameHas(const std::string& name, std::initializer_list<const char*> parts) {
    for (const char* part : parts)
        if (name.find(part) != std::string::npos)
            return true;
    return false;
}

/// The digits under @p end, roles read through @p roleOf: by the `Digit`
/// role when @p byRecord, else by shape (`DigitsByShape`).
template <class RoleAt>
HandDigits DigitsUnder(const NodeTree& tree, u32 end, const RoleAt& roleOf, bool byRecord) {
    HandDigits out;
    if (!IsJoint(tree, end))
        return out;
    // A prop or a pad rides a hand without being part of it, nor is anything
    // that hangs from one.
    const auto inHand = [&](u32 n) {
        const RigRole role = roleOf(n);
        return IsJoint(tree, n) && role != RigRole::Prop && role != RigRole::Pad;
    };
    const auto part = [&](u32 n) { return inHand(n) && (!byRecord || roleOf(n) == RigRole::Digit); };
    // The hand's parts, and how many of each one's children are parts.
    std::vector<u32> parts;
    std::vector<u32> kids(tree.size(), 0);
    std::vector<u32> stack{end};
    for (std::size_t steps = 0; !stack.empty() && steps <= tree.size(); ++steps) {
        const u32 node = stack.back();
        stack.pop_back();
        for (const u32 child : tree.children(node)) {
            if (!inHand(child))
                continue;
            stack.push_back(child);
            if (part(child)) {
                ++kids[node];
                parts.push_back(child);
            }
        }
    }
    const auto palmNamed = [&](u32 node) { return NameHas(LowerName(tree, node), {"meta", "palm", "carpal"}); };
    for (const u32 leaf : parts) {
        if (kids[leaf] != 0)
            continue;
        Digit digit;
        digit.joints.push_back(leaf);
        u32 up = ParentOf(tree, leaf);
        while (up != end && up != kNone && part(up) && kids[up] == 1) {
            digit.joints.push_back(up);
            up = ParentOf(tree, up);
        }
        if (up == kNone)
            continue;
        std::reverse(digit.joints.begin(), digit.joints.end());
        digit.base = up;
        if (!byRecord) {
            // The palm's joints above the knuckle: named so, or a stub of its
            // own bone off the joint it hangs from.
            while (digit.joints.size() >= 2 && palmNamed(digit.joints.front())) {
                digit.base = digit.joints.front();
                digit.joints.erase(digit.joints.begin());
            }
            if (digit.joints.size() >= 2) {
                const f32 stub = (PointOf(tree, digit.joints[0]) - PointOf(tree, digit.base)).length();
                const f32 own = (PointOf(tree, digit.joints[1]) - PointOf(tree, digit.joints[0])).length();
                if (stub < kDigitStubShare * own) {
                    digit.base = digit.joints.front();
                    digit.joints.erase(digit.joints.begin());
                }
            }
        }
        if (digit.joints.size() >= 2)
            out.digits.push_back(std::move(digit));
    }
    // The thumb, as named. The shape's reading — the knuckle standing well
    // nearer the wrist — agrees with the names on 86% of named hands, under the
    // 95% it needed to be believed (EDIT_MODE_TPOSE_NEXT_PLAN.md N0): it is
    // measured, and decides nothing.
    for (std::size_t i = 0; i < out.digits.size() && out.thumbByName < 0; ++i)
        for (const u32 joint : out.digits[i].joints)
            if (NameHas(LowerName(tree, joint), {"thumb", "tmb"}))
                out.thumbByName = static_cast<i32>(i);
    if (out.digits.size() >= 2) {
        const Vector3f wrist = PointOf(tree, end);
        std::vector<f32> reach;
        for (const Digit& digit : out.digits)
            reach.push_back((PointOf(tree, digit.joints[0]) - wrist).length());
        const std::size_t nearest =
            static_cast<std::size_t>(std::min_element(reach.begin(), reach.end()) - reach.begin());
        std::vector<f32> others;
        for (std::size_t i = 0; i < reach.size(); ++i)
            if (i != nearest)
                others.push_back(reach[i]);
        std::nth_element(others.begin(), others.begin() + others.size() / 2, others.end());
        if (reach[nearest] < 0.6f * others[others.size() / 2])
            out.thumbByShape = static_cast<i32>(nearest);
    }
    out.thumb = out.thumbByName;
    return out;
}

} // namespace

u32 ParentOf(const NodeTree& tree, u32 node) {
    if (node >= tree.size())
        return kNone;
    const u32 parent = tree.nodes[node].parent;
    return parent < tree.size() && parent != node ? parent : kNone;
}

RigRole RoleOf(const NodeTree& tree, u32 node) {
    return node < tree.size() ? tree.nodes[node].rig.role : RigRole::None;
}

bool IsJoint(const NodeTree& tree, u32 node) {
    return node < tree.size() && (tree.nodes[node].kind == NodeKind::Bone ||
                                  tree.nodes[node].kind == NodeKind::Helper);
}

bool IsRoot(const NodeTree& tree, u32 node) {
    return IsJoint(tree, node) && ParentOf(tree, node) == kNone;
}

std::optional<Limb> LimbOf(const NodeTree& tree, u32 node) {
    if (!IsJoint(tree, node))
        return std::nullopt;
    const RigRole role = RoleOf(tree, node);
    u32 end = kNone;
    if (role == RigRole::End) {
        end = node;
    } else if (role == RigRole::Upper || role == RigRole::Lower || role == RigRole::Hock) {
        // Down to the End through nothing but the limb's own joints.
        for (const u32 below : tree.subtree(node)) {
            if (below == node || RoleOf(tree, below) != RigRole::End)
                continue;
            bool through = true;
            for (u32 at = ParentOf(tree, below); at != node && at != kNone && through;
                 at = ParentOf(tree, at)) {
                const RigRole r = RoleOf(tree, at);
                through = r == RigRole::Lower || r == RigRole::Hock || r == RigRole::Twist;
            }
            if (through) {
                end = below;
                break;
            }
        }
    }
    if (end == kNone)
        return std::nullopt;

    // Up from the End: Twist bones and Hocks ride, then the Lower and the Upper.
    Limb limb;
    limb.end = end;
    std::vector<u32> hocks;
    // A parent cycle of riders is a malformed tree, not a limb: no walk up
    // takes more steps than there are nodes.
    std::size_t steps = 0;
    u32 at = ParentOf(tree, end);
    while (at != kNone && (RoleOf(tree, at) == RigRole::Twist || RoleOf(tree, at) == RigRole::Hock)) {
        if (++steps > tree.size())
            return std::nullopt;
        if (RoleOf(tree, at) == RigRole::Hock)
            hocks.push_back(at);
        else
            limb.riders.push_back(at);
        at = ParentOf(tree, at);
    }
    if (RoleOf(tree, at) != RigRole::Lower)
        return std::nullopt;
    limb.lower = at;
    at = ParentOf(tree, at);
    while (at != kNone && RoleOf(tree, at) == RigRole::Twist) {
        if (++steps > tree.size())
            return std::nullopt;
        limb.riders.push_back(at);
        at = ParentOf(tree, at);
    }
    if (RoleOf(tree, at) != RigRole::Upper)
        return std::nullopt;
    limb.upper = at;
    if (!hocks.empty()) {
        limb.hock = hocks.back(); // the one nearest the Lower
        hocks.pop_back();
        limb.riders.insert(limb.riders.end(), hocks.begin(), hocks.end());
    }
    if (node != limb.upper && node != limb.lower && node != limb.end && node != limb.hock &&
        !Contains(limb.riders, node))
        return std::nullopt;
    return limb;
}

std::vector<u32> ChainAbove(const NodeTree& tree, u32 tip, u32 length) {
    std::vector<u32> chain;
    std::size_t steps = 0;
    for (u32 at = ParentOf(tree, tip); at != kNone && chain.size() < length && steps++ < tree.size();
         at = ParentOf(tree, at)) {
        // A root turned would swing everything under it: that is the Body's
        // move, or the stage's, never a reach.
        if (!IsJoint(tree, at) || RoleOf(tree, at) == RigRole::Body || IsRoot(tree, at))
            break;
        if (RoleOf(tree, at) == RigRole::Twist)
            continue;
        chain.push_back(at);
    }
    std::reverse(chain.begin(), chain.end());
    return chain;
}

HandDigits DigitsOf(const NodeTree& tree, u32 end) {
    // By the record where it names a digit under this hand.
    for (const u32 n : tree.subtree(end))
        if (n != end && RoleOf(tree, n) == RigRole::Digit)
            return DigitsUnder(tree, end, [&](u32 node) { return RoleOf(tree, node); }, true);
    return DigitsUnder(tree, end, [&](u32 node) { return RoleOf(tree, node); }, false);
}

HandDigits DigitsByShape(const NodeTree& tree, u32 end, std::span<const NodeRig> rig) {
    return DigitsUnder(
        tree, end, [&](u32 node) { return node < rig.size() ? rig[node].role : RigRole::None; }, false);
}

u32 HeadOf(const NodeTree& tree) {
    u32 best = kNone;
    int bestRank = -1;
    for (u32 n = 0; n < tree.size(); ++n) {
        if (!IsJoint(tree, n) || RoleOf(tree, n) != RigRole::Head)
            continue;
        bool carried = false;
        bool trunk = false;
        std::size_t steps = 0;
        for (u32 up = ParentOf(tree, n); up != kNone && steps++ < tree.size(); up = ParentOf(tree, up)) {
            const RigRole role = RoleOf(tree, up);
            carried = carried || role == RigRole::Head;
            trunk = trunk || role == RigRole::Neck || role == RigRole::Spine;
        }
        if (carried)
            continue;
        const int rank = (tree.nodes[n].rig.side == RigSide::Centre ? 2 : 0) + (trunk ? 1 : 0);
        if (rank > bestRank) {
            best = n;
            bestRank = rank;
        }
    }
    return best;
}

} // namespace wem
} // namespace models
} // namespace whiteout

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/blend_tree.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>

#include "blend_tree_reader.h"

namespace whiteout::models::ow {

f32 TreeTest::Operand::number(const std::vector<f32>& items) const {
    return TreeValue<f32>{std::bit_cast<f32>(value.value), value.own}.of(items);
}

const BlendTreeItem* BlendTreeSet::find(u32 alias) const {
    const auto it = std::find_if(items.begin(), items.end(),
                                 [&](const BlendTreeItem& item) { return item.alias == alias; });
    return alias != 0 && it != items.end() ? &*it : nullptr;
}

namespace detail {

namespace {

// The game's structured fields, by hash.
namespace set {
constexpr u32 kItems = 0x6AFCD1A5;
constexpr u32 kAliases = 0x0F898B40; ///< One for each item.
constexpr u32 kRoot = 0x1C7DF2B9;
constexpr u32 kSkeleton = 0x8610C654;
constexpr u32 kReferences = 0xE1FA44F9; ///< Every file the set needs.
constexpr u32 kItemTree = 0xC0214513;
constexpr u32 kItemSkeleton = 0x95877FC5;
constexpr u32 kItemValues = 0xF6E6D4B1;
constexpr u32 kClips = 0x5AD927D3;
constexpr u32 kNumbers = 0xC486B05D;
constexpr u32 kAliasValues = 0x69D5B5ED;
constexpr u32 kCategories = 0xB4975FA6;
constexpr u32 kVariables = 0x12FC4EE4;
constexpr u32 kSwitches = 0xC76F0FE9;
} // namespace set
namespace tree {
constexpr u32 kTests = 0xBCAD245E; ///< Of a set too.
constexpr u32 kRoot = 0xD6497916;
constexpr u32 kChild = 0x436BEFE6;    ///< Of the root and of nodes with one.
constexpr u32 kChildren = 0x134EE5BB; ///< Of nodes with a list of them.
constexpr u32 kTransitions = 0x4E86E083;
constexpr u32 kLayers = 0x0DE1BA16;
constexpr u32 kNode = 0xAF632ACD; ///< Of whatever a node holds a child by.
/// The children of nodes that have a field for each: ahead first, then all the way
/// round, of a walk in eight directions and of one in four; and the legs of a body
/// whose upper half has a list.
constexpr u32 kOwnChildren[] = {0xFAE5598F, 0x1D00626C, 0x4E5FE824, 0x2140364D, 0x3387490B,
                                0x1A1666A5, 0xB2704A67, 0xB6B5D7AB, 0x09FE31A5, 0x7A2F0A64,
                                0xCDA1FD6A, 0xE15BD392, 0x826E408F};
constexpr u32 kUpperBody = 0x3C82DF27;

// A value: its own, and which of the item's.
constexpr u32 kValue = 0x07DD813E;
constexpr u32 kAliasValue = 0x76158B9E;
constexpr u32 kOwn = 0x63DEDAC0;

constexpr u32 kEnterCondition = 0xEF947AB4;
constexpr u32 kUpperBodyCondition = 0x3E5D1B1D;
constexpr u32 kSharedCondition = 0xBAA74493; ///< A condition that only holds another.
constexpr u32 kTest = 0x5953467C;
constexpr u32 kCategory = 0x2C54AEAF;
constexpr u32 kExact = 0x425DCDA1;
constexpr u32 kPlace = 0xADFE2B69; ///< Among those blended by two numbers;
constexpr u32 kPlaceOnLine = 0xBA66025F; ///< and by one.
constexpr u32 kCategoryVariable = 0xD32FA452;
constexpr u32 kAlias = 0xB4FF0E2F;
constexpr u32 kAliasVariable = 0x4CDEA586;
constexpr u32 kClip = 0x3F5B86A4;
constexpr u32 kPlayback = 0x881F239A;
constexpr u32 kPlainPlayback = 0xAFE10726; ///< By the clock, not by a variable.
constexpr u32 kLoopMode = 0xAD995C09;
constexpr u32 kAlwaysLoops = 1, kLoopsWhile = 3;
} // namespace tree

/// Each class of node has a second one, for those a script asks about too.
BlendNode::Kind kindOf(u32 type) {
    using Kind = BlendNode::Kind;
    switch (type) {
    case 0xCB6035BA:
    case 0xA31C5C63:
        return Kind::Clip;
    case 0xC8B1D2D7:
    case 0xB391A063:
        return Kind::Poses;
    case 0xBB7A7240:
    case 0x2E322F89:
        return Kind::StateMachine;
    case 0xEEC7A51C:
    case 0xD2CD8F5A:
        return Kind::ByCategory;
    case 0xEAF06763:
    case 0xD5A67786:
        return Kind::Alias;
    case 0xF7384072:
        return Kind::Sequence;
    default:
        return Kind::Other;
    }
}

constexpr u32 low(u64 guid) {
    return static_cast<u32>(guid);
}

TreeValue<Guid> referenceIn(const Instance& holder, u32 field) {
    const Instance value = holder.object(field);
    return {value.reference(tree::kValue), value.u32At(tree::kOwn).value_or(0)};
}

std::vector<TreeTest> readTests(const Instance& holder) {
    constexpr size_t kWords = 4, kOperands = 3;
    constexpr u32 kKindBits = 0x3F, kNegated = 1, kExact = 2;
    constexpr u32 kCountBits = 0x3F, kAny = 0x1000, kNegatedParts = 0x4000, kPartBits = 0x3FFF;
    constexpr f32 kToleranceUnit = 1.0f / 8192.0f;
    constexpr size_t kMostParts = 14;
    const std::vector<u64> words = holder.rawArray(tree::kTests);
    std::vector<TreeTest> tests(words.size() / kWords);
    for (size_t t = 0; t < tests.size(); ++t) {
        const u64* word = &words[t * kWords];
        const auto half = [&](size_t i) { return static_cast<u16>(word[i / 4] >> (i % 4 * 16)); };
        TreeTest& test = tests[t];
        const u32 flags = half(1);
        test.kind = static_cast<TreeTest::Kind>(half(0) & kKindBits);
        if (test.kind == TreeTest::Kind::Combine) {
            test.any = (flags & kAny) != 0;
            test.negated = (flags & kNegatedParts) != 0;
            for (size_t p = 0; p < std::min<size_t>(flags & kCountBits, kMostParts); ++p) {
                const u16 part = half(2 + p);
                test.parts.push_back(
                    {static_cast<u16>(part & kPartBits), (part & kNegatedParts) != 0});
            }
            continue;
        }
        test.negated = (flags & kNegated) != 0;
        test.exact = (flags & kExact) != 0;
        test.tolerance = static_cast<f32>(half(2)) * kToleranceUnit;
        test.compare = static_cast<TreeTest::Compare>(half(3) & 0xFF);
        for (size_t o = 0; o < kOperands; ++o) {
            test.operands[o].value = {static_cast<u32>(word[1 + o] >> 32),
                                      static_cast<u32>(word[1 + o] >> 16) & 0xFFF};
        }
    }
    return tests;
}

class TreeReader {
public:
    explicit TreeReader(BlendTree& out) : out_(out) {}

    /// The node @p instance is, read with all that is below it.
    u32 node(const Instance& instance) {
        const auto [at, fresh] = read_.try_emplace(instance.id(), u32(out_.nodes.size()));
        const u32 index = at->second;
        if (!fresh) {
            return index;
        }
        out_.nodes.emplace_back();
        BlendNode node;
        node.kind = kindOf(instance.type());
        node.clip = referenceIn(instance, tree::kClip);
        const Instance alias = instance.object(tree::kAlias);
        node.alias = {low(alias.raw(tree::kAliasValue)), alias.u32At(tree::kOwn).value_or(0)};
        node.variable = referenceIn(instance, node.kind == BlendNode::Kind::ByCategory
                                                  ? tree::kCategoryVariable
                                                  : tree::kAliasVariable);
        if (const Instance playback = instance.embedded(tree::kPlayback);
            playback.type() == tree::kPlainPlayback) {
            const u32 mode = playback.u32At(tree::kLoopMode).value_or(0);
            node.loops = mode == tree::kAlwaysLoops || mode == tree::kLoopsWhile;
        }
        child(node.children, instance.embedded(tree::kChild));
        for (const u32 field : tree::kOwnChildren) {
            child(node.children, instance.embedded(field));
        }
        for (const u32 field : {tree::kChildren, tree::kUpperBody}) {
            for (const Instance& holder : instance.embeddedArray(field)) {
                child(node.children, holder);
            }
        }
        for (const Instance& holder : instance.embeddedArray(tree::kTransitions)) {
            child(node.transitions, holder);
        }
        for (const Instance& holder : instance.embeddedArray(tree::kLayers)) {
            child(node.layers, holder);
        }
        out_.nodes[index] = std::move(node);
        return index;
    }

private:
    void child(std::vector<BlendNode::Child>& to, const Instance& holder) {
        const Instance instance = holder.embedded(tree::kNode);
        if (instance.type() == 0) {
            return;
        }
        BlendNode::Child child;
        for (const u32 field : {tree::kEnterCondition, tree::kUpperBodyCondition}) {
            Instance condition = holder.embedded(field);
            if (condition.has(tree::kSharedCondition)) {
                condition = condition.embedded(tree::kSharedCondition);
            }
            if (condition.type() != 0) {
                child.condition = static_cast<i32>(condition.u32At(tree::kTest).value_or(0));
            }
        }
        child.category = referenceIn(holder, tree::kCategory);
        child.exact = holder.object(tree::kExact).u8At(tree::kValue).value_or(0) != 0;
        const Vector2f place = holder.vector2(tree::kPlace);
        child.away = std::hypot(place.x, place.y, holder.f32At(tree::kPlaceOnLine).value_or(0.0f));
        child.node = node(instance);
        to.push_back(child);
    }

    BlendTree& out_;
    std::map<u64, u32> read_; ///< By instance.
};

} // namespace

void readBlendTree(const StructuredData& data, BlendTree& out) {
    const Instance root =
        data.root().embedded(tree::kRoot).embedded(tree::kChild).embedded(tree::kNode);
    if (root.type() != 0) {
        TreeReader(out).node(root);
    }
    out.tests = readTests(data.root());
}

void readBlendTreeSet(const StructuredData& data, BlendTreeSet& out) {
    const Instance root = data.root();
    for (const Guid guid : root.rawArray(set::kReferences)) {
        if (assetType(guid) == AssetType::Animation &&
            std::find(out.clips.begin(), out.clips.end(), guid) == out.clips.end()) {
            out.clips.push_back(guid);
        }
    }
    out.skeleton = root.reference(set::kSkeleton);
    out.root = root.u32At(set::kRoot).value_or(0);
    out.tests = readTests(root);
    const std::vector<Instance> items = root.inlineArray(set::kItems);
    const std::vector<u32> aliases = root.u32Array(set::kAliases);
    for (size_t i = 0; i < std::min(items.size(), aliases.size()); ++i) {
        BlendTreeItem item;
        item.alias = aliases[i];
        item.tree = items[i].reference(set::kItemTree);
        item.skeleton = items[i].reference(set::kItemSkeleton);
        const Instance values = items[i].embedded(set::kItemValues);
        item.clips = values.references(set::kClips);
        for (const u32 bits : values.u32Array(set::kNumbers)) {
            item.numbers.push_back(std::bit_cast<f32>(bits));
        }
        for (const u64 alias : values.rawArray(set::kAliasValues)) {
            item.aliases.push_back(low(alias));
        }
        item.categories = values.references(set::kCategories);
        item.variables = values.references(set::kVariables);
        item.switches = values.u8Array(set::kSwitches);
        out.items.push_back(std::move(item));
    }
}

} // namespace detail
} // namespace whiteout::models::ow

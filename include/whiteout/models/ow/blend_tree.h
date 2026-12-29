// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file blend_tree.h
 * @brief How an entity's clips go together: the trees that choose, blend and layer them.
 *
 * A set has items, each of which answers to an alias ("reload", say) with a tree. The
 * tree of its root item is the one that runs, and its Alias nodes play those of the
 * others. Many entities share a tree: what an item has values of its own for, the tree
 * only counts.
 *
 * Which child a node plays depends on variables, numbers and names that the game keeps
 * for the entity: how it moves, how fast, what a script has it do.
 */

#include <array>
#include <optional>
#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>

namespace whiteout::models::ow {

/// A value of a tree, for which an item may have one of its own.
template <typename T>
struct TreeValue {
    T value{};
    u32 own = 0; ///< Which of the item's values of the kind, counted from 1; 0 for none.

    template <typename Own>
    T of(const std::vector<Own>& items) const {
        return own != 0 && own <= items.size() ? static_cast<T>(items[own - 1]) : value;
    }
};

/// Something a condition asks. Those of a tree or a set are in one list.
struct TreeTest {
    /// The others ask what only a running tree knows.
    enum class Kind : u8 {
        Number = 5,   ///< Variable operands[0] compared with number operands[1].
        Alias = 8,    ///< Alias variable operands[0] is alias operands[1].
        Category = 9, ///< Category variable operands[0] is operands[1], or one below it.
        Combine = 14, ///< All of the parts, or any.
        Switch = 15,  ///< operands[0], of the item's switches.
    };
    enum class Compare : u8 { Equal, Unequal, Less, Greater, AtMost, AtLeast };
    struct Operand {
        TreeValue<u32> value; ///< The low half of a GUID, or a number's bits.
        f32 number(const std::vector<f32>& items) const;
    };
    struct Part {
        u16 test = 0; ///< Into the same list.
        bool negated = false;
    };

    Kind kind = Kind::Number;
    bool negated = false;
    bool exact = false; ///< Category: not one below it.
    bool any = false;   ///< Combine: any part will do.
    Compare compare = Compare::Equal;
    f32 tolerance = 0.0f;
    std::array<Operand, 3> operands;
    std::vector<Part> parts;
};

struct BlendNode {
    enum class Kind : u8 {
        Clip,
        Poses,        ///< A clip that is a table of poses, picked by where the entity aims.
        StateMachine, ///< The first child whose condition holds; the last to begin with.
        ByCategory,   ///< The first child whose category @ref variable is, or is below.
        Alias,        ///< The tree of the set's item that answers to it.
        Sequence,     ///< Its children one after another, each until it is over.
        Other,        ///< All of its children, each by a weight, or one of them at a time.
    };
    struct Child {
        u32 node = 0; ///< Of the tree.
        /// StateMachine: n > 0 is test n-1 of the tree, n < 0 test -n-1 of the set, and 0
        /// never holds. Absent, it always does.
        std::optional<i32> condition;
        TreeValue<Guid> category; ///< ByCategory; 0 for any.
        bool exact = false;       ///< And none below it.
        f32 away = 0.0f; ///< Other: how far from 0 the numbers are that it is blended by.
    };

    Kind kind = Kind::Other;
    TreeValue<Guid> clip;     ///< Clip, Poses; 0 where something else puts one.
    bool loops = true;        ///< Clip: else it is played once.
    TreeValue<u32> alias;     ///< Alias; 0 where @ref variable has it.
    TreeValue<Guid> variable; ///< ByCategory, Alias; type `013`.
    std::vector<Child> children;
    std::vector<Child> transitions; ///< Played on the way from one child to another.
    /// Played over all that, in order; each by a weight and on some of the bones.
    std::vector<Child> layers;
};

struct BlendTree {
    std::vector<BlendNode> nodes; ///< The first is the root; none in an empty tree.
    std::vector<TreeTest> tests;
};

struct BlendTreeItem {
    u32 alias = 0;
    Guid tree = 0;     ///< Type `020`; 0 for none.
    Guid skeleton = 0; ///< Type `007`: what its clips are made for.
    // Its own values, for TreeValue::of.
    std::vector<Guid> clips;
    std::vector<f32> numbers;
    std::vector<u32> aliases;
    std::vector<Guid> categories;
    std::vector<Guid> variables;
    std::vector<u8> switches;
};

struct BlendTreeSet {
    std::vector<Guid> clips; ///< Each once, in stored order.
    Guid skeleton = 0;       ///< Of an item that has none.
    u32 root = 0;            ///< An alias; 0 when no tree of its runs by itself.
    std::vector<BlendTreeItem> items;
    std::vector<TreeTest> tests;

    const BlendTreeItem* find(u32 alias) const; ///< Null for none.
};

} // namespace whiteout::models::ow

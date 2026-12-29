// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file entity.h
 * @brief What ties Overwatch's files together: heroes, entities and what they
 *        carry and wear.
 */

#include <vector>

#include <whiteout/common_types.h>
#include <whiteout/models/ow/guid.h>
#include <whiteout/models/ow/ragdoll.h>

namespace whiteout::models::ow {

/// An entity carried by another, such as a hero's weapon.
struct ChildEntity {
    Guid entity = 0;
    Guid hardpoint = 0;  ///< A Hardpoint::id of the parent's model; 0 on its root.
    Guid identifier = 0; ///< What a clip's commands call it by; type `01C`.
    /// Not to be seen until something shows it. In a match that is every one, and
    /// a script shows them; in the gallery the weapons of the usual loadout are not.
    bool startsHidden = false;
};

struct Entity {
    /// Types `00C` and `01A`, or `118` and `119` on an entity that has no such
    /// pair. 0 on one that draws nothing.
    Guid model = 0;
    Guid look = 0;
    Guid blendTreeSet = 0;
    Guid animation = 0; ///< A single clip, on entities without a set.
    /// What a clip that is played without a set was made for; 0 for this model.
    Guid clipSkeleton = 0;
    RagdollSettings ragdoll;
    std::vector<ChildEntity> children;
};

struct Hero {
    Guid name = 0;   ///< A `07C` text.
    Guid entity = 0; ///< The one played in a match.
    /// The same hero in the gallery, menus and so on: the same model and look,
    /// each with clips of its own.
    std::vector<Guid> otherEntities;
    // Two of those, 0 for none.
    Guid galleryEntity = 0; ///< Only looked at: the root of its set is the hero's idle.
    /// Does the emotes. The same model on every hero but D.Va, whose mech does hers.
    Guid emoteEntity = 0;
    Guid unlocks = 0; ///< Type `058`, for Parser::parseHeroUnlocks; 0 on one not playable.
    /// Has unlocks and levels, which only the playable roster does; the other
    /// heroes are bosses and test files.
    bool playable = false;
};

/// What a hero can be dressed in. The file says whose it is and not what it changes:
/// that is in the install's resource graph, by this file's GUID (casc::parseOwSkins).
/// Nothing of the hero's changes but which files its entities' references stand for.
struct Skin {
    Guid hero = 0;
    Guid base = 0; ///< The skin this is a variant of; 0 on most.
    Guid team = 0; ///< Of a variant, the team it is for: a TeamColors file.
};

/// What a league team dyes its clothes with. Type `0CE`.
struct TeamColors {
    /// A MaterialData whose constants stand before those of what the team wears.
    Guid constants = 0;
};

/// Something a player can unlock: to put on, or to have a hero do. Type `0A5`.
struct Unlock {
    Guid name = 0;     ///< A `07C` text.
    Guid theme = 0;    ///< Of a skin, its Skin file: casc::OwSkin::theme.
    Guid charm = 0;    ///< The entity a weapon charm is.
    Guid souvenir = 0; ///< The entity a souvenir is.
    Guid emote = 0;    ///< The blend tree set of an emote.
    Guid intro = 0;    ///< The clip of a highlight intro.
    Guid pose = 0;     ///< Of a victory pose, type `0BF`, for Parser::parseHeroPose.
};

/// What a place is called, and the maps made for it: one for each mode and time of
/// day. Type `09F`.
struct MapHeader {
    Guid name = 0;          ///< A `07C` text.
    std::vector<Guid> maps; ///< Type `002`, in stored order, each once.
};

} // namespace whiteout::models::ow

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// What an AnimationSet shares: the decoded file, its clip index and, per clip,
/// the `root` group's transform tracks, whose curves unpack on first use.

#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <whiteout/models/d2r/animation.h>

#include "curves.h"
#include "granny_file.h"

namespace whiteout::models::d2r {

class AnimationData {
public:
    struct Track {
        std::string bone;
        u64 at = 0; ///< The transform track in the arena.
    };
    struct ClipTracks {
        u64 animation = 0;
        u64 rootGroup = detail::GrannyFile::kNull;
        std::vector<Track> tracks;
    };
    /// A clip's curves, unpacked once by whichever thread samples it first.
    struct Unpacked {
        std::once_flag once;
        bool ok = false;
        std::string error;
        std::vector<detail::TrackCurves> tracks; ///< Parallel to ClipTracks::tracks.
    };

    detail::GrannyFile file;
    std::vector<Clip> clips;
    std::vector<ClipTracks> tracks;
    std::unique_ptr<Unpacked[]> unpacked; ///< One per clip, made with the clip index.

    /// The clip's curves, unpacking them on first use.
    const Unpacked& unpack(u32 clip) const;
};

} // namespace whiteout::models::d2r

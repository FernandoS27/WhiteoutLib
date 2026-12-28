// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/animation.h>

#include <algorithm>
#include <bit>
#include <cmath>

#include "animation_reader.h"
#include "bytes.h"
#include "chunk_file.h"

namespace whiteout::models::ow {

namespace {

/// The index of the key at or before @p frame.
size_t keyBefore(const std::vector<u16>& frames, f32 frame) {
    const auto after = std::upper_bound(frames.begin(), frames.end(), frame,
                                        [](f32 at, u16 key) { return at < static_cast<f32>(key); });
    return after == frames.begin() ? 0 : static_cast<size_t>(after - frames.begin()) - 1;
}

template <typename T, typename Blend>
std::optional<T> sampleKeys(const Keys<T>& keys, f32 frame, Blend&& blend) {
    if (keys.empty()) {
        return std::nullopt;
    }
    const size_t from = keyBefore(keys.frames, frame);
    const f32 start = static_cast<f32>(keys.frames[from]);
    if (from + 1 >= keys.values.size() || frame <= start) {
        return keys.values[from];
    }
    const f32 end = static_cast<f32>(keys.frames[from + 1]);
    return blend(keys.values[from], keys.values[from + 1], (frame - start) / (end - start));
}

Vector3f lerp(const Vector3f& a, const Vector3f& b, f32 t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}

Quaternion nlerp(const Quaternion& a, const Quaternion& b, f32 t) {
    const f32 toward = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w < 0.0f ? -t : t;
    const f32 stay = 1.0f - t;
    Quaternion q{a.x * stay + b.x * toward, a.y * stay + b.y * toward, a.z * stay + b.z * toward,
                 a.w * stay + b.w * toward};
    const f32 length = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    return length > 0.0f ? Quaternion{q.x / length, q.y / length, q.z / length, q.w / length} : a;
}

} // namespace

TrackSample sample(const Track& track, f32 frame) {
    return {sampleKeys(track.scale, frame, lerp), sampleKeys(track.rotation, frame, nlerp),
            sampleKeys(track.translation, frame, lerp)};
}

namespace detail {

namespace {

constexpr u64 kHeaderSize = 0x78;
constexpr u64 kStreamAt = 0x78; ///< Of the second encoding alone.
constexpr u64 kTrackSize = 32;
constexpr u8 kAdditive = 0x04;
constexpr u8 kFullBody = 0x20;
constexpr u8 kSecondEncoding = 0x80;

enum TrackFlags : u16 {
    kWideScales = 0x100,
    kFloatPositions = 0x200,
    kWideRotations = 0x400,
};

/// A unit quaternion from its three smaller components, the largest being the
/// positive one at @p axis.
Quaternion smallestThree(u32 axis, f32 a, f32 b, f32 c) {
    const f32 largest = std::sqrt(std::max(0.0f, 1.0f - (a * a + b * b + c * c)));
    switch (axis) {
    case 0:
        return {largest, a, b, c};
    case 1:
        return {a, largest, b, c};
    case 2:
        return {a, b, largest, c};
    default:
        return {a, b, c, largest};
    }
}

/// 15, 15 and 16 bits, the axis in the two bits left over.
Quaternion rotation6(const Bytes& in, u64 at) {
    const u32 a = in.at<u16>(at), b = in.at<u16>(at + 2), c = in.at<u16>(at + 4);
    constexpr f32 kRoot2 = 1.41421356f;
    const auto part = [](u32 v) {
        return kRoot2 * (static_cast<f32>(v & 0x7FFF) - 0x4000) / 0x8000;
    };
    return smallestThree(((b >> 15) << 1) | (a >> 15), part(a), part(b),
                         kRoot2 * (static_cast<f32>(c) - 0x8000) / 0x10000);
}

/// 21, 20 and 21 bits: the high ones in three words, the low ones in the fourth
/// under the axis.
Quaternion rotation8(const Bytes& in, u64 at) {
    const u32 a = in.at<u16>(at), b = in.at<u16>(at + 2), c = in.at<u16>(at + 4),
              low = in.at<u16>(at + 6);
    constexpr f32 kHalfRoot2 = 0.70710678f;
    const auto part = [](u32 v, f32 half) {
        return kHalfRoot2 * (static_cast<f32>(v) - half) / half;
    };
    return smallestThree(low >> 14, part((a << 5) | (low & 31), 0x100000),
                         part((b << 4) | ((low >> 5) & 15), 0x80000),
                         part((c << 5) | ((low >> 9) & 31), 0x100000));
}

/// Three halves, then two words with 11, 10 and 11 more bits of their mantissas,
/// Y's in two parts. Measured, not read in the client: laid out so, positions
/// held through a clip meet the rest pose and moving ones move evenly.
Vector3f position10(const Bytes& in, u64 at) {
    const u32 a = in.at<u16>(at + 6), b = in.at<u16>(at + 8);
    const auto part = [&](u32 axis, u32 extra, u32 bits) {
        return halfToFloat(in.at<u16>(at + axis * 2), extra, bits) / 32.0f;
    };
    return {part(0, a >> 5, 11), part(1, ((a & 31) << 5) | (b & 31), 10), part(2, b >> 5, 11)};
}

Vector3f position12(const Bytes& in, u64 at) {
    return in.vector3(at);
}

Vector3f scale6(const Bytes& in, u64 at) {
    const auto part = [&](u32 axis) {
        return static_cast<f32>(in.at<u16>(at + axis * 2)) / 1024.0f;
    };
    return {part(0), part(1), part(2)};
}

/// 21 bits an axis: the high ones in three words, the low ones in the fourth, Z's
/// at the bottom. X and Y may be the other way about: both are near zero in the
/// few clips that tell them apart.
Vector3f scale8(const Bytes& in, u64 at) {
    const u32 low = in.at<u16>(at + 6);
    const auto part = [&](u32 axis) {
        const u32 bits = (low >> (5 * (2 - axis))) & 31;
        return static_cast<f32>((u32(in.at<u16>(at + axis * 2)) << 5) | bits) / 32768.0f;
    };
    return {part(0), part(1), part(2)};
}

/// The second encoding is one stream of u16 words for the whole clip, in time
/// order: blocks `{frame, word count, operations}` up to one of no words. An
/// operation is `code << 11 | bone` and then what it takes.
///
/// Codes 1 to 3 leave a bone's scale, rotation or position as it was, 4 to 6 set
/// it to none, and 7 to 12 give it a value, each in an encoding of its own. That
/// is at the block's frame, or with 16 added at a later one, whose number comes
/// first; between two keys the way is straight. Code 0 is one more value for what
/// the operation before it was about, as many frames ahead as its low bits say.
class StreamReader {
public:
    StreamReader(const Bytes& in, Clip& clip) : in_(in), clip_(clip) {}

    bool read(u64 at) {
        for (i32 last = -1; in_.has(at, 4);) {
            const u32 frame = in_.at<u16>(at), words = in_.at<u16>(at + 2);
            if (words == 0) {
                break;
            }
            at += 4;
            if (static_cast<i32>(frame) <= last || !in_.has(at, words, 2) ||
                !readBlock(frame, at, at + u64(words) * 2)) {
                return false;
            }
            last = static_cast<i32>(frame);
            at += u64(words) * 2;
        }
        return true;
    }

private:
    enum Code : u32 {
        Again = 0,
        StillScale = 1,
        StillRotation = 2,
        StillPosition = 3,
        NoScale = 4,
        NoRotation = 5,
        NoPosition = 6,
        Scale6 = 7,
        Rotation6 = 8,
        Position10 = 9,
        Scale8 = 10,
        Rotation8 = 11,
        Position12 = 12,
        Later = 16,
    };

    bool readBlock(u32 frame, u64 at, u64 end) {
        while (at < end) {
            const u32 word = in_.at<u16>(at);
            u32 code = word >> 11;
            u32 key = frame;
            at += 2;
            if (code == Again) {
                key += word & 0x7FF;
                code = valueCode_;
            } else {
                bone_ = word & 0x7FF;
                if ((code & Later) != 0) {
                    code &= ~u32{Later};
                    key = in_.at<u16>(at);
                    at += 2;
                }
                valueCode_ = code >= Scale6 ? code : u32{Again};
            }
            if (bone_ >= clip_.tracks.size() || key > clip_.info.frameCount ||
                !apply(code, key, at, end)) {
                return false;
            }
        }
        return at == end;
    }

    bool apply(u32 code, u32 frame, u64& at, u64 end) {
        Track& track = clip_.tracks[bone_];
        switch (code) {
        case StillScale:
            return still(track.scale, frame);
        case StillRotation:
            return still(track.rotation, frame);
        case StillPosition:
            return still(track.translation, frame);
        case NoScale:
            return add(track.scale, frame, Vector3f{1.0f, 1.0f, 1.0f});
        case NoRotation:
            return add(track.rotation, frame, Quaternion{0.0f, 0.0f, 0.0f, 1.0f});
        case NoPosition:
            return add(track.translation, frame, Vector3f{0.0f, 0.0f, 0.0f});
        case Scale6:
            return value(track.scale, frame, at, end, 6, scale6);
        case Rotation6:
            return value(track.rotation, frame, at, end, 6, rotation6);
        case Position10:
            return value(track.translation, frame, at, end, 10, position10);
        case Scale8:
            return value(track.scale, frame, at, end, 8, scale8);
        case Rotation8:
            return value(track.rotation, frame, at, end, 8, rotation8);
        case Position12:
            // Each float has its high word first here.
            return value(track.translation, frame, at, end, 12, [](const Bytes& in, u64 from) {
                const auto part = [&](u64 word) {
                    return std::bit_cast<f32>((u32(in.at<u16>(from + word)) << 16) |
                                              in.at<u16>(from + word + 2));
                };
                return Vector3f{part(0), part(4), part(8)};
            });
        default:
            return false;
        }
    }

    template <typename T>
    static bool add(Keys<T>& keys, u32 frame, const T& value) {
        if (!keys.empty() && frame <= keys.frames.back()) {
            return false;
        }
        keys.frames.push_back(static_cast<u16>(frame));
        keys.values.push_back(value);
        return true;
    }

    template <typename T>
    static bool still(Keys<T>& keys, u32 frame) {
        return !keys.empty() && add(keys, frame, T(keys.values.back()));
    }

    template <typename T, typename Decode>
    bool value(Keys<T>& keys, u32 frame, u64& at, u64 end, u64 size, Decode&& decode) {
        if (at + size > end) {
            return false;
        }
        at += size;
        return add(keys, frame, decode(in_, at - size));
    }

    const Bytes& in_;
    Clip& clip_;
    u32 bone_ = 0;
    u32 valueCode_ = Again; ///< What Again repeats; itself when that is nothing.
};

} // namespace

bool readClipInfo(std::span<const u8> bytes, ClipInfo& info, std::string* why) {
    const Bytes in(bytes);
    if (!in.has(0, kHeaderSize)) {
        *why = "clip: no header";
        return false;
    }
    const u8 flags = in.at<u8>(0), group = in.at<u8>(1);
    info.additive = (flags & kAdditive) != 0;
    info.fullBody = (group & kFullBody) != 0;
    info.boneCount = in.at<u16>(2);
    info.frameCount = in.at<u16>(0x0C);
    info.duration = in.at<f32>(0x14);
    info.framesPerSecond = in.at<f32>(0x1C);
    info.effect = in.at<u64>(0x28);
    if (!(info.framesPerSecond > 0.0f) || !(info.duration >= 0.0f)) {
        *why = "clip: no frame rate";
        return false;
    }
    return true;
}

bool readClip(std::span<const u8> bytes, Clip& clip, std::string* why) {
    if (!readClipInfo(bytes, clip.info, why)) {
        return false;
    }
    const Bytes in(bytes);
    const bool stream = (in.at<u8>(1) & kSecondEncoding) != 0;
    const u64 ids = in.at<u64>(0x38), tracks = in.at<u64>(0x70);
    const u32 count = clip.info.boneCount;
    if (!in.has(ids, count, 4) || (!stream && !in.has(tracks, count, kTrackSize))) {
        *why = "clip: a table is outside the file";
        return false;
    }
    clip.tracks.resize(count);
    for (u32 i = 0; i < count; ++i) {
        clip.tracks[i].boneId = in.at<u32>(ids + u64(i) * 4);
    }
    if (stream) {
        // What the other encoding has for its tracks is here a copy of the root
        // bone's, which the stream has as well.
        if (!StreamReader(in, clip).read(in.at<u64>(kStreamAt))) {
            *why = "clip: its stream is broken";
            return false;
        }
        return true;
    }

    const u64 frameSize = clip.info.frameCount <= 0xFF ? 1 : 2;
    for (u32 i = 0; i < count; ++i) {
        const u64 at = tracks + u64(i) * kTrackSize;
        const u16 flags = in.at<u16>(at + 6);
        Track& track = clip.tracks[i];

        // Part 0 is scale, 1 position and 2 rotation, in the counts and in both
        // halves of the offsets.
        const auto readKeys = [&](u32 part, u64 valueSize, auto& keys, auto&& decode) {
            const u32 keyCount = in.at<u16>(at + part * 2);
            const u64 frames = at + 4 * static_cast<i64>(in.at<i32>(at + 8 + part * 4));
            const u64 values = at + 4 * static_cast<i64>(in.at<i32>(at + 20 + part * 4));
            if (!in.has(frames, keyCount, frameSize) || !in.has(values, keyCount, valueSize)) {
                return false;
            }
            keys.frames.reserve(keyCount);
            keys.values.reserve(keyCount);
            for (u32 k = 0; k < keyCount; ++k) {
                const u16 frame =
                    frameSize == 1 ? in.at<u8>(frames + k) : in.at<u16>(frames + u64(k) * 2);
                if (k > 0 && frame <= keys.frames.back()) {
                    return false;
                }
                keys.frames.push_back(frame);
                keys.values.push_back(decode(in, values + k * valueSize));
            }
            return true;
        };
        const bool read = ((flags & kWideScales) != 0 ? readKeys(0, 8, track.scale, scale8)
                                                      : readKeys(0, 6, track.scale, scale6)) &&
                          ((flags & kFloatPositions) != 0
                               ? readKeys(1, 12, track.translation, position12)
                               : readKeys(1, 10, track.translation, position10)) &&
                          ((flags & kWideRotations) != 0
                               ? readKeys(2, 8, track.rotation, rotation8)
                               : readKeys(2, 6, track.rotation, rotation6));
        if (!read) {
            *why = "clip: the keys of track " + std::to_string(i) + " are broken";
            return false;
        }
    }
    return true;
}

namespace {

RagdollCommand readRagdollCommand(const Bytes& in) {
    RagdollCommand command;
    command.mode = static_cast<RagdollMode>(in.at<u32>(0x10));
    command.allBut = in.at<u8>(0x1F) != 0;
    const u64 bones = in.at<u64>(0x08);
    const u32 count = in.at<u16>(0x1C);
    if (in.has(bones, count, sizeof(u32))) {
        for (u32 i = 0; i < count; ++i) {
            command.bones.push_back(in.at<u32>(bones + i * sizeof(u32)));
        }
    }
    return command;
}

} // namespace

void readClipEffect(const ChunkFile& file, ClipEffect& result) {
    for (const ChunkFile::Chunk& effect : file.chunks()) {
        for (const ChunkFile::Chunk& part : ChunkFile::inside(effect)) {
            for (const ChunkFile::Chunk& what : ChunkFile::inside(part)) {
                if (what.tag != kChildCommandChunk && what.tag != kRagdollCommandChunk) {
                    continue;
                }
                // The part around it has when: without a time it waits for the game.
                const Bytes when(part.data), in(what.data);
                const u64 starts = when.at<u64>(0x00), durations = when.at<u64>(0x08);
                const u32 count = when.at<u8>(0x66);
                if (!when.has(starts, count, 4)) {
                    continue;
                }
                for (u32 i = 0; i < count; ++i) {
                    const f32 start = when.at<f32>(starts + i * 4);
                    if (what.tag == kRagdollCommandChunk) {
                        RagdollCommand& command =
                            result.ragdoll.emplace_back(readRagdollCommand(in));
                        command.start = start;
                        command.duration = durations != 0 ? when.at<f32>(durations + i * 4) : 0.0f;
                        continue;
                    }
                    // The bytes above the action are its options.
                    result.children.push_back(
                        {in.at<u64>(0x00), in.at<u64>(0x10), in.at<u8>(0x20), start});
                }
            }
        }
    }
}

} // namespace detail
} // namespace whiteout::models::ow

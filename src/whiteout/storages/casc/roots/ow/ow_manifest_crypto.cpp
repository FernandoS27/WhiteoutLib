// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/// @file ow_manifest_crypto.cpp
/// @brief Driving the per-build CMF key/IV generators.

#include "ow_manifest_crypto.h"

#include "../../../common/byte_order.h"
#include "../../../common/sha1.h"
#include "../../codec/crypto.h"

#include <algorithm>
#include <array>

namespace whiteout::storages::casc::ow {

namespace {

using storages::common::readLE32;
using storages::common::readLE64;

constexpr size_t kBlockSize = 16;

/// Whether a decrypted CMF body is one the client would take.
///
/// Three things have to hold, and no one of them is enough. The client decrypts
/// with BCRYPT_BLOCK_PADDING, so a body ends in PKCS#7 padding; that catches a
/// wrong key whatever the manifest holds, but a single pad byte still passes by
/// luck once in 256. The records are sorted by GUID, which a wrong key cannot
/// imitate. And the first entry's index is always 1, which is what notices a
/// wrong name: that spoils the IV, and so the first block alone. Most locale
/// manifests have no entries, so the last test cannot stand in for the others.
///
/// @param ivValid false when the IV schedule faulted, which leaves the first
///                block known-bad and the rest sound.
bool isPlausibleCmfBody(std::span<const u8> body, const CmfCryptoHeader& header, bool ivValid) {
    if (header.entryCount < 0 || header.dataCount < 0)
        return false;

    size_t const recordSize = cmfRecordSize(header.buildVersion);
    size_t const recordStart = size_t(header.entryCount) * kCmfEntrySize;
    size_t const used = recordStart + size_t(header.dataCount) * recordSize;
    if (body.size() <= used || body.size() - used > kBlockSize)
        return false;
    auto const padding = body.subspan(used);
    if (!std::all_of(padding.begin(), padding.end(),
                     [&](u8 b) { return size_t(b) == padding.size(); }))
        return false;

    if (ivValid && header.entryCount > 0 && readLE32(body.data()) != 1)
        return false;

    u64 previous = 0;
    for (size_t at = recordStart; at < used; at += recordSize) {
        if (!ivValid && at < kBlockSize)
            continue;
        u64 const guid = readLE64(body.data() + at);
        if (guid < previous)
            return false;
        previous = guid;
    }
    return true;
}

} // namespace

bool decryptCmfBody(std::span<u8> body, const CmfCryptoHeader& header, std::string_view name) {
    const auto* provider = findCmfProvider(header.buildVersion);
    if (provider == nullptr)
        return false;

    auto const digest =
        storages::common::sha1Hash({reinterpret_cast<const u8*>(name.data()), name.size()});

    std::array<u8, 32> key{};
    if (!provider->key(header, key))
        return false;

    // TACTLib substitutes zeros when the IV schedule faults and carries on,
    // because that costs only the first block rather than the whole manifest.
    std::array<u8, kBlockSize> iv{};
    bool const ivValid = provider->iv(header, digest, iv);

    if (body.empty() || body.size() % kBlockSize != 0)
        return false;
    aes256CbcDecrypt(body, std::span<const u8, 32>(key), std::span<const u8, kBlockSize>(iv));

    // TACTLib only warns when its one check fails. Ours is fatal because the
    // provider lookup deliberately falls back to the closest build below, and a
    // guess that cannot be rejected is worse than no manifest at all.
    return isPlausibleCmfBody(body, header, ivValid);
}

bool decryptTrgBody(std::span<u8> body, const TrgCryptoHeader& header, std::string_view name) {
    const auto* provider = findTrgProvider(header.buildVersion);
    if (provider == nullptr)
        return false;

    auto const digest =
        storages::common::sha1Hash({reinterpret_cast<const u8*>(name.data()), name.size()});

    std::array<u8, 32> key{};
    if (!provider->key(header, key))
        return false;

    std::array<u8, kBlockSize> iv{};
    provider->iv(header, digest, iv);

    size_t const whole = (body.size() / kBlockSize) * kBlockSize;
    if (whole == 0)
        return false;
    aes256CbcDecrypt(body.first(whole), std::span<const u8, 32>(key),
                     std::span<const u8, kBlockSize>(iv));
    return true;
}

} // namespace whiteout::storages::casc::ow

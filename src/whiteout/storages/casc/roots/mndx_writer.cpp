// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "mndx_writer.h"

#include "mar_builder.h"
#include "mndx_root.h"

#include <cstring>

namespace whiteout::storages::casc {

namespace {

constexpr u32 kMarEntrySize = 20;
constexpr u32 kRecordSize = 24;
constexpr u32 kLastInGroup = 0x80000000u;
constexpr u32 kPackageMask = 0x00FFFFFFu;

void put32(std::vector<u8>& out, size_t pos, u32 v) {
    std::memcpy(out.data() + pos, &v, 4);
}

size_t alignTo(size_t v, size_t a) {
    return (v + a - 1) / a * a;
}

} // namespace

bool buildMndxRoot(const MndxBuildInput& in, std::vector<u8>& out) {
    out.clear();
    if (in.headerVersion > 2 || in.formatVersion == 0)
        return false;
    if (in.packages.size() > kPackageMask)
        return false;

    // Lookups normalize the query, so a name stored in any other form can never be found. This is
    // the writer's own rule; the client loads such names but cannot reach them. MAR2 keeps the
    // original case and is not checked.
    for (const auto& p : in.packages) {
        if (p != MndxRoot::normalizeGamePath(p))
            return false;
    }
    for (const auto& f : in.files) {
        if (f.path != MndxRoot::normalizeGamePath(f.path))
            return false;
    }

    // The three tries; their item ids fix the numbering of packages and groups.
    MarDatabase mar0, mar1, mar2;
    std::vector<u32> packageItem, fileItem;
    std::vector<std::string> filePaths;
    filePaths.reserve(in.files.size());
    for (const auto& f : in.files)
        filePaths.push_back(f.path);
    if (!buildMar(in.packages, mar0, &packageItem) || !buildMar(filePaths, mar1, &fileItem) ||
        !buildMar(in.fullNames, mar2, nullptr))
        return false;

    // Records, grouped by MAR1 item id (group i = item i), package bits = MAR0 item ids.
    std::vector<const MndxBuildFile*> byItem(in.files.size(), nullptr);
    for (size_t i = 0; i < in.files.size(); ++i)
        byItem[fileItem[i]] = &in.files[i];
    size_t recordCount = 0;
    for (const auto& f : in.files) {
        if (f.records.empty())
            return false;
        // Package lookups only ever return a package's first record; a repeat is unreachable.
        for (size_t a = 0; a < f.records.size(); ++a) {
            for (size_t b = a + 1; b < f.records.size(); ++b) {
                if (f.records[a].package == f.records[b].package)
                    return false;
            }
        }
        recordCount += f.records.size();
    }
    std::vector<u8> records(recordCount * kRecordSize, 0);
    size_t at = 0;
    for (const MndxBuildFile* f : byItem) {
        for (size_t r = 0; r < f->records.size(); ++r) {
            const auto& rec = f->records[r];
            if (rec.package >= in.packages.size() || rec.tier > 63)
                return false;
            u32 flags = packageItem[rec.package] | (rec.tier << 24);
            if (r + 1 == f->records.size())
                flags |= kLastInGroup;
            put32(records, at, flags);
            std::memcpy(records.data() + at + 4, rec.cKey.data(), 16);
            put32(records, at + 20, rec.size);
            at += kRecordSize;
        }
    }

    std::vector<u8> mars[3];
    if (!serializeMar(mar0, mars[0]) || !serializeMar(mar1, mars[1]) ||
        !serializeMar(mar2, mars[2]))
        return false;

    // Layout: header, MAR table, records, then the MARs. A MAR starts so that its first block
    // (4 bytes of signature + 8 of length later) lands on an 8-byte boundary in the file. The
    // client reads each MAR into its own 16-byte-aligned buffer and uses its blocks in place
    // there, so their alignment in the root file doesn't matter to it. We align them anyway, as
    // Blizzard's roots do.
    size_t const headerSize = in.headerVersion == 2 ? 48 : 40;
    size_t const marTableOff = headerSize;
    size_t const recordsOff = alignTo(marTableOff + 3 * kMarEntrySize, 8);
    size_t cursor = recordsOff + records.size();
    size_t marOff[3];
    for (int i = 0; i < 3; ++i) {
        cursor = alignTo(cursor + 4, 8) - 4;
        marOff[i] = cursor;
        cursor += mars[i].size();
    }
    out.assign(cursor, 0);

    std::memcpy(out.data(), "MNDX", 4);
    put32(out, 4, in.headerVersion);
    put32(out, 8, in.formatVersion);
    size_t f = 12;
    if (in.headerVersion == 2) {
        put32(out, 12, in.buildId);
        put32(out, 16, in.buildId2);
        f = 20;
    }
    put32(out, f + 0x00, static_cast<u32>(marTableOff));
    put32(out, f + 0x04, 3);
    put32(out, f + 0x08, kMarEntrySize);
    put32(out, f + 0x0C, static_cast<u32>(recordsOff));
    put32(out, f + 0x10, static_cast<u32>(recordCount));
    put32(out, f + 0x14, static_cast<u32>(in.files.size()));
    put32(out, f + 0x18, kRecordSize);

    for (u32 k = 0; k < 3; ++k) {
        size_t const e = marTableOff + k * kMarEntrySize;
        u64 const size = mars[k].size();
        u64 const off = marOff[k];
        put32(out, e, k);
        put32(out, e + 4, static_cast<u32>(size));
        put32(out, e + 8, static_cast<u32>(size >> 32));
        put32(out, e + 12, static_cast<u32>(off));
        put32(out, e + 16, static_cast<u32>(off >> 32));
    }
    std::memcpy(out.data() + recordsOff, records.data(), records.size());
    for (int i = 0; i < 3; ++i)
        std::memcpy(out.data() + marOff[i], mars[i].data(), mars[i].size());
    return true;
}

} // namespace whiteout::storages::casc

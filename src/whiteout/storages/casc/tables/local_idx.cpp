// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "local_idx.h"

#include "../../common/byte_order.h"
#include "../../common/hex.h"
#include "../../common/jenkins.h"
#include "../../common/md5.h"
#include "../storage/constants.h"
#include "index.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>

namespace whiteout::storages::casc {

using storages::common::readBE32;
using storages::common::readLE32;
using storages::common::writeBE32;
using storages::common::writeLE32;

namespace {

using Kind = StoreProblemKind;

// A header, 18-byte records, and from the next 4 KiB boundary a journal of 512-byte pages with 21
// slots each.
constexpr size_t kEntries = 0x28;
constexpr size_t kRecordSize = 18;
constexpr size_t kJournalAlign = 0x1000;
constexpr size_t kJournalMinSize = 0x7800;
constexpr size_t kPageSize = 512;
constexpr size_t kSlotSize = 24;
constexpr size_t kSlotsPerPage = 21;
constexpr size_t kFileAlign = 0x10000;

constexpr size_t kStemSize = 10; ///< Bucket and generation in hex, in front of ".idx".

constexpr size_t alignUp(size_t size, size_t to) {
    return (size + to - 1) / to * to;
}

u32 hashLittle(std::span<const u8> data) {
    u32 pc = 0;
    u32 pb = 0;
    storages::common::jenkinsHashlittle2(data.data(), data.size(), pc, pb);
    return pc;
}

/// Chained over the records.
u32 hashRecords(std::span<const u8> entries) {
    u32 pc = 0;
    u32 pb = 0;
    for (size_t at = 0; at < entries.size(); at += kRecordSize) {
        storages::common::jenkinsHashlittle2(entries.data() + at, kRecordSize, pc, pb);
    }
    return pc;
}

/// Version 7, the bucket, no extra byte, 4 size bytes, 5 offset bytes, 9 key bytes and 30 offset
/// bits.
std::array<u8, 8> headerFields(u32 bucket) {
    return {7, 0, static_cast<u8>(bucket), 0, 4, 5, kLocalIdxKeySize, 30};
}

/// Key, position and size: the 18 bytes that records and slots share.
void readRecord(const u8* p, LocalIdxRecord& record) {
    std::copy_n(p, kLocalIdxKeySize, record.key.begin());
    u64 const position = (u64{p[9]} << 32) | readBE32(p + 10);
    record.archive = static_cast<u32>(position >> 30);
    record.offset = static_cast<u32>(position & 0x3FFFFFFF);
    record.size = readLE32(p + 14);
}

LocalKeyState::Span spanOf(const LocalIdxRecord& record) {
    return {record.position(), record.position() + record.size};
}

/// Slot by slot up to the first unused one.
void parseJournal(std::span<const u8> journal, LocalIdx& out) {
    size_t used = 0;
    for (size_t at = 0; at + kSlotSize <= journal.size();) {
        size_t const page = at / kPageSize;
        size_t const slot = at % kPageSize / kSlotSize;
        const u8* p = journal.data() + at;
        u32 const hash = readLE32(p);
        if (hash == 0) {
            break;
        }
        if (hash == (hashLittle({p + 4, 19}) | 0x80000000)) {
            LocalIdxSlot entry;
            readRecord(p + 4, entry);
            entry.type = p[22];
            out.slots.push_back(entry);
        } else {
            out.problems.emplace_back(Kind::Journal, "slot " + std::to_string(slot) + " of page " +
                                                         std::to_string(page) +
                                                         " does not match its hash");
        }
        used = (page + 1) * kPageSize;
        at = slot + 1 < kSlotsPerPage ? at + kSlotSize : used;
    }
    auto const pages = journal.first(std::min(used, journal.size()));
    out.journal.assign(pages.begin(), pages.end());
}

} // namespace

LocalKeyState::LocalKeyState(std::span<const LocalIdxRecord> records) {
    if (records.empty()) {
        return;
    }
    m_whole = spanOf(records.front());
    for (auto const& part : records.size() > 1 ? records.subspan(1) : records) {
        m_present.push_back(spanOf(part));
    }
}

void LocalKeyState::apply(const LocalIdxSlot& slot) {
    auto const span = spanOf(slot);
    switch (static_cast<LocalIdxSlotType>(slot.type)) {
    case LocalIdxSlotType::Complete:
        m_whole = span;
        m_present = {span};
        break;
    case LocalIdxSlotType::Allocated:
        m_whole = span;
        m_present.clear();
        break;
    case LocalIdxSlotType::Removed:
        m_whole.reset();
        m_present.clear();
        m_removed = true;
        return;
    case LocalIdxSlotType::Present:
        m_present.push_back(span);
        break;
    case LocalIdxSlotType::Absent:
        takeAway(span);
        break;
    default:
        return;
    }
    m_removed = false;
}

std::vector<LocalKeyState::Span> LocalKeyState::present() const {
    auto spans = m_present;
    std::erase_if(spans, [](const Span& span) { return span.start >= span.end; });
    std::sort(spans.begin(), spans.end(),
              [](const Span& a, const Span& b) { return a.start < b.start; });
    std::vector<Span> merged;
    for (auto const& span : spans) {
        if (!merged.empty() && span.start <= merged.back().end) {
            merged.back().end = std::max(merged.back().end, span.end);
        } else {
            merged.push_back(span);
        }
    }
    return merged;
}

LocalHolding LocalKeyState::holding() const {
    if (m_removed) {
        return LocalHolding::Removed;
    }
    if (!m_whole) {
        return LocalHolding::Part;
    }
    if (m_whole->start == m_whole->end) {
        return LocalHolding::Whole;
    }
    auto const parts = present();
    bool const isWhole = std::any_of(parts.begin(), parts.end(), [this](const Span& part) {
        return part.start <= m_whole->start && part.end >= m_whole->end;
    });
    return isWhole ? LocalHolding::Whole : LocalHolding::Part;
}

void LocalKeyState::takeAway(const Span& gone) {
    std::vector<Span> left;
    for (auto const& span : m_present) {
        if (span.start < std::min(span.end, gone.start)) {
            left.push_back({span.start, std::min(span.end, gone.start)});
        }
        if (std::max(span.start, gone.end) < span.end) {
            left.push_back({std::max(span.start, gone.end), span.end});
        }
    }
    m_present = std::move(left);
}

std::map<std::array<u8, kLocalIdxKeySize>, LocalKeyState> replayLocalIdx(
    std::span<const LocalIdxRecord> records, std::span<const LocalIdxSlot> slots) {
    std::map<std::array<u8, kLocalIdxKeySize>, LocalKeyState> states;
    for (size_t first = 0; first < records.size();) {
        size_t next = first + 1;
        while (next < records.size() && records[next].key == records[first].key) {
            ++next;
        }
        states.insert_or_assign(states.end(), records[first].key,
                                LocalKeyState(records.subspan(first, next - first)));
        first = next;
    }
    for (auto const& slot : slots) {
        states[slot.key].apply(slot);
    }
    return states;
}

LocalIdx parseLocalIdx(std::span<const u8> file, u32 bucket) {
    LocalIdx out;
    auto fail = [&out](Kind kind, std::string text) {
        out.problems.emplace_back(kind, std::move(text));
        return std::move(out);
    };
    if (file.size() < kEntries) {
        return fail(Kind::IdxDamaged, "the file is shorter than its header");
    }

    auto const fields = headerFields(bucket);
    if (readLE32(file.data()) != 16 ||
        readLE32(file.data() + 4) != hashLittle(file.subspan(8, 16))) {
        return fail(Kind::IdxDamaged, "the header does not match its hash");
    }
    if (std::memcmp(file.data() + 8, fields.data(), fields.size()) != 0) {
        return fail(Kind::IdxDamaged, "the header is not that of this bucket");
    }

    size_t const length = readLE32(file.data() + 0x20);
    if (length % kRecordSize != 0 || length > file.size() - kEntries) {
        return fail(Kind::IdxDamaged, "the entries have an impossible length");
    }
    auto const entries = file.subspan(kEntries, length);
    if (readLE32(file.data() + 0x24) != hashRecords(entries)) {
        return fail(Kind::IdxDamaged, "the entries do not match their hash");
    }

    bool sorted = true;
    out.records.resize(length / kRecordSize);
    for (size_t i = 0; i < out.records.size(); ++i) {
        auto& record = out.records[i];
        readRecord(entries.data() + i * kRecordSize, record);
        if (i != 0 && out.records[i - 1].key > record.key) {
            sorted = false;
        }

        // The client files its own headers at the start of a segment one bucket further.
        bool const reserved =
            record.offset < kSegmentReserved && record.size == kArchiveEntryHeaderSize;
        u32 const expected = (idxBucketOf(record.key) + (reserved ? 1 : 0)) % kLocalIdxBuckets;
        if (expected != bucket) {
            out.problems.emplace_back(
                Kind::WrongBucket,
                storages::common::hexEncode(record.key.data(), record.key.size()) + " at " +
                    std::to_string(record.offset) + " belongs in another bucket");
        }
    }
    if (!sorted) {
        out.problems.emplace_back(Kind::IdxLayout, "the records are not sorted by key");
    }

    size_t const end = kEntries + length;
    size_t const journal = alignUp(end, kJournalAlign);
    if (file.size() % kFileAlign != 0 || file.size() < journal + kJournalMinSize) {
        return fail(Kind::IdxLayout, "the file has no room for the journal");
    }
    if (std::any_of(file.begin() + end, file.begin() + journal, [](u8 b) { return b != 0; })) {
        out.problems.emplace_back(Kind::IdxLayout, "the bytes before the journal are not zero");
    }
    parseJournal(file.subspan(journal), out);
    return out;
}

std::vector<u8> makeLocalIdx(RootFormat format, u32 bucket, std::vector<LocalIdxRecord> records,
                             std::span<const u8> journal) {
    // Stable, for the records of a blob that is held in part.
    std::stable_sort(records.begin(), records.end(),
                     [](const auto& a, const auto& b) { return a.key < b.key; });
    size_t const length = records.size() * kRecordSize;
    size_t const journalStart = alignUp(kEntries + length, kJournalAlign);
    bool const mndx = format == RootFormat::Mndx;
    constexpr size_t kFooterSize = 16;
    constexpr size_t kDefaultAlignment = 4096;
    size_t const fileSize =
        mndx ? alignUp(journalStart + std::max(kJournalMinSize, journal.size()), kFileAlign)
             : alignUp(kEntries + length + kFooterSize, kDefaultAlignment);
    std::vector<u8> file(fileSize);

    writeLE32(file.data(), 16);
    auto const fields = headerFields(bucket);
    std::copy(fields.begin(), fields.end(), file.begin() + 8);
    if (mndx) {
        file[0x14] = 0x40; // The span of the store, 0x4000000000 bytes.
    }
    writeLE32(file.data() + 4, hashLittle(std::span<const u8>(file).subspan(8, 16)));

    for (size_t i = 0; i < records.size(); ++i) {
        u8* p = file.data() + kEntries + i * kRecordSize;
        std::copy(records[i].key.begin(), records[i].key.end(), p);
        p[9] = static_cast<u8>(records[i].position() >> 32);
        writeBE32(p + 10, static_cast<u32>(records[i].position()));
        writeLE32(p + 14, records[i].size);
    }
    // CascLib does not take a block of length zero.
    writeLE32(file.data() + 0x20, records.empty() ? 1 : static_cast<u32>(length));
    auto const entries = std::span<const u8>(file).subspan(kEntries, length);
    writeLE32(file.data() + 0x24, hashRecords(entries));
    if (mndx) {
        std::copy(journal.begin(), journal.end(), file.begin() + std::ptrdiff_t(journalStart));
    } else {
        auto const hash = storages::common::md5Hash(entries);
        std::copy(hash.begin(), hash.end(), file.end() - kFooterSize);
    }
    return file;
}

std::string localIdxName(u32 bucket, u32 generation) {
    char name[24];
    std::snprintf(name, sizeof(name), "%02x%08x.idx", bucket, generation);
    return name;
}

u32 localIdxGeneration(const std::string& name) {
    std::array<u8, 5> id{}; // Bucket, then generation.
    storages::common::hexDecode(name.substr(0, kStemSize), id.data(), id.size());
    return readBE32(id.data() + 1);
}

std::string localSegmentName(u32 number) {
    char name[16];
    std::snprintf(name, sizeof(name), "data.%03u", number);
    return name;
}

bool LocalDataFiles::blocksClient(u32 bucket) const {
    auto const& file = temporary[bucket];
    return !file.empty() && file.substr(0, kStemSize) >= newest[bucket].substr(0, kStemSize);
}

LocalDataFiles sortLocalDataFiles(std::vector<std::string> names) {
    LocalDataFiles files;
    // Sorted, the last of a bucket is its newest generation.
    std::sort(names.begin(), names.end());
    for (auto& name : names) {
        std::array<u8, 5> id{};
        auto const type = name.substr(std::min(name.size(), kStemSize));
        u32 number = 0;
        auto const* const end = name.data() + name.size();
        if ((type == ".idx" || type == "._idx") &&
            storages::common::hexDecode(name.substr(0, kStemSize), id.data(), id.size()) &&
            id[0] < kLocalIdxBuckets) {
            (type == ".idx" ? files.newest : files.temporary)[id[0]] = std::move(name);
        } else if (name.size() == 8 && name.starts_with("data.") &&
                   std::from_chars(name.data() + 5, end, number).ptr == end) {
            files.segments[number] = std::move(name);
        } else if (name == "CASCRepair.mrk") {
            files.repairMarker = std::move(name);
        }
    }
    return files;
}

} // namespace whiteout::storages::casc

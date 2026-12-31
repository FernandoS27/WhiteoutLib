// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/storages/casc/encoding_editor.h>

#include "../common/byte_order.h"
#include "../common/md5.h"
#include "../common/zlib.h"

#include <algorithm>
#include <cstring>
#include <string_view>

namespace whiteout::storages::casc {

using storages::common::md5Hash;
using storages::common::readBE16;
using storages::common::readBE32;
using storages::common::readBE40;
using storages::common::writeBE16;
using storages::common::writeBE32;
using storages::common::writeBE40;

namespace {

using Key = std::array<u8, 16>;

constexpr size_t kHeaderSize = 22;
constexpr size_t kTocEntrySize = 16 + 16;     ///< First key, page MD5.
constexpr size_t kCKeyEntrySize = 1 + 5 + 16; ///< Without its EKeys.
constexpr size_t kEKeyEntrySize = 16 + 4 + 5; ///< EKey, ESpec index, encoded size.
constexpr u32 kEndMarker = 0xFFFFFFFF;        ///< ESpec index of the slot that ends a page.
constexpr u64 kMaxSize = (u64(1) << 40) - 1;  ///< Sizes are 40-bit.
constexpr size_t kSections = 7;               ///< Header, ESpec, CKey TOC and pages, EKey TOC
                                              ///< and pages, trailing ESpec.
constexpr size_t kBlteHeaderSize = 12 + 24 * kSections;

// Entries are kept close to their size on disk (alignment 1): a real table has 700,000.
struct CKeyRow {
    Key cKey;
    Key eKey; ///< The first; any others are in Impl::extras.
    std::array<u8, 5> size;
};

struct EKeyRow {
    Key eKey;
    std::array<u8, 4> eSpec;
    std::array<u8, 5> size;
};

struct ExtraEKeys {
    Key cKey;
    std::vector<Key> eKeys; ///< Second and later.
};

struct ByCKey {
    template <class A, class B>
    bool operator()(const A& a, const B& b) const {
        return key(a) < key(b);
    }
    static const Key& key(const Key& k) {
        return k;
    }
    template <class T>
    static const Key& key(const T& row) {
        return row.cKey;
    }
};

struct ByEKey {
    bool operator()(const EKeyRow& a, const EKeyRow& b) const {
        return a.eKey < b.eKey;
    }
    bool operator()(const EKeyRow& a, const Key& b) const {
        return a.eKey < b;
    }
};

Key readKey(const u8* p) {
    Key k;
    std::memcpy(k.data(), p, k.size());
    return k;
}

bool allZero(std::span<const u8> bytes) {
    return std::all_of(bytes.begin(), bytes.end(), [](u8 b) { return b == 0; });
}

void append(std::vector<u8>& out, std::span<const u8> bytes) {
    out.insert(out.end(), bytes.begin(), bytes.end());
}

/// The n / z choice of each part of `b:{22=n,<size>=z,...,*=z}`.
std::optional<std::array<char, kSections>> parseModes(std::string_view spec) {
    if (!spec.starts_with("b:{") || !spec.ends_with('}')) {
        return std::nullopt;
    }
    spec = spec.substr(3, spec.size() - 4);
    std::array<char, kSections> modes{};
    for (size_t i = 0; i < kSections; ++i) {
        size_t const comma = spec.find(',');
        bool const last = i + 1 == kSections;
        if (last != (comma == std::string_view::npos)) {
            return std::nullopt;
        }
        std::string_view const part = spec.substr(0, comma);
        if (part.size() < 3 || part[part.size() - 2] != '=' ||
            (part.back() != 'n' && part.back() != 'z')) {
            return std::nullopt;
        }
        std::string_view const size = part.substr(0, part.size() - 2);
        if (last ? size != "*" : size.find_first_not_of("0123456789") != std::string_view::npos) {
            return std::nullopt;
        }
        modes[i] = part.back();
        if (!last) {
            spec.remove_prefix(comma + 1);
        }
    }
    return modes;
}

} // namespace

struct EncodingEditor::Impl {
    u16 cPageKB = 0;
    u16 ePageKB = 0;
    std::vector<u8> pool;           ///< ESpec block, verbatim.
    std::vector<u32> eSpecs;        ///< Offset of each string in pool.
    std::vector<CKeyRow> files;     ///< Sorted by CKey.
    std::vector<ExtraEKeys> extras; ///< Sorted by CKey.
    std::vector<EKeyRow> blobs;     ///< Sorted by EKey.
    std::string trailer;
    std::optional<std::array<char, kSections>> modes;
    size_t cPagesAtOpen = 0;
    size_t ePagesAtOpen = 0;
    bool endMarker = false; ///< Whether a partial last EKey page ends in a marker slot.
    bool edited = false;

    /// Index of each page's first row, then the row count.
    struct Layout {
        std::vector<size_t> c;
        std::vector<size_t> e;
        std::string trailer;
        std::array<size_t, kSections> sizes{};
        size_t total = 0;
    };

    size_t cPageSize() const {
        return size_t(cPageKB) * 1024;
    }
    size_t ePageSize() const {
        return size_t(ePageKB) * 1024;
    }
    const char* spec(u32 index) const {
        return reinterpret_cast<const char*>(pool.data() + eSpecs[index]);
    }

    bool parse(std::span<const u8> data);
    bool parseCKeyPage(std::span<const u8> page);
    bool parseEKeyPage(std::span<const u8> page, bool last);

    const CKeyRow* findCKey(const Key& cKey) const;
    const EKeyRow* findEKey(const Key& eKey) const;
    const ExtraEKeys* findExtras(const Key& cKey) const;

    Layout layout() const;
    void writeCKeyPage(u8* page, const Layout& l, size_t index) const;
    void writeEKeyPage(u8* page, const Layout& l, size_t index) const;
    void appendSection(std::vector<u8>& out, size_t section, const Layout& l) const;
};

bool EncodingEditor::Impl::parse(std::span<const u8> data) {
    // Magic "EN", version 1, 16-byte keys, reserved byte 0.
    if (data.size() < kHeaderSize || data[0] != 'E' || data[1] != 'N' || data[2] != 1 ||
        data[3] != 16 || data[4] != 16 || data[17] != 0) {
        return false;
    }
    cPageKB = readBE16(data.data() + 5);
    ePageKB = readBE16(data.data() + 7);
    u32 const cCount = readBE32(data.data() + 9);
    u32 const eCount = readBE32(data.data() + 13);
    u32 const poolSize = readBE32(data.data() + 18);
    if (cPageKB == 0 || ePageKB == 0 || cCount == 0 || eCount == 0 || poolSize == 0) {
        return false;
    }

    // Below 2^60, so the sum cannot wrap. Nothing is allocated before this check.
    u64 const end = u64(kHeaderSize) + poolSize + u64(cCount) * (kTocEntrySize + cPageSize()) +
                    u64(eCount) * (kTocEntrySize + ePageSize());
    if (end > data.size()) {
        return false;
    }

    size_t pos = kHeaderSize;
    auto take = [&](size_t length) {
        auto const part = data.subspan(pos, length);
        pos += length;
        return part;
    };

    auto const block = take(poolSize);
    if (block.back() != 0) {
        return false;
    }
    pool.assign(block.begin(), block.end());
    // The block ends in NUL, so every string does.
    for (size_t at = 0; at < pool.size(); at += std::strlen(spec(u32(eSpecs.size() - 1))) + 1) {
        if (pool[at] == 0) {
            return false; // Empty string.
        }
        eSpecs.push_back(u32(at));
    }

    // Each page adds its entries to rows; the index names the key of the first.
    auto readPages = [&](u32 count, size_t pageSize, auto& rows, auto rowKey, auto parsePage) {
        auto const toc = take(size_t(count) * kTocEntrySize);
        for (u32 i = 0; i < count; ++i) {
            auto const page = take(pageSize);
            const u8* const entry = toc.data() + size_t(i) * kTocEntrySize;
            size_t const before = rows.size();
            if (md5Hash(page) != readKey(entry + 16) || !parsePage(page, i + 1 == count) ||
                rows.size() == before || rows[before].*rowKey != readKey(entry)) {
                return false;
            }
        }
        return true;
    };

    files.reserve(size_t(cCount) * (cPageSize() / (kCKeyEntrySize + 16)));
    if (!readPages(cCount, cPageSize(), files, &CKeyRow::cKey,
                   [&](std::span<const u8> page, bool) { return parseCKeyPage(page); })) {
        return false;
    }
    blobs.reserve(size_t(eCount) * (ePageSize() / kEKeyEntrySize));
    if (!readPages(
            eCount, ePageSize(), blobs, &EKeyRow::eKey,
            [&](std::span<const u8> page, bool last) { return parseEKeyPage(page, last); })) {
        return false;
    }

    trailer.assign(data.begin() + pos, data.end());
    modes = parseModes(trailer);
    cPagesAtOpen = cCount;
    ePagesAtOpen = eCount;
    return true;
}

bool EncodingEditor::Impl::parseCKeyPage(std::span<const u8> page) {
    size_t pos = 0;
    // A key count of 0 ends the page.
    while (pos + kCKeyEntrySize + 16 <= page.size() && page[pos] != 0) {
        size_t const count = page[pos];
        size_t const length = kCKeyEntrySize + count * 16;
        if (length > page.size() - pos) {
            return false;
        }
        const u8* const p = page.data() + pos;
        CKeyRow row;
        std::memcpy(row.size.data(), p + 1, row.size.size());
        row.cKey = readKey(p + 6);
        row.eKey = readKey(p + kCKeyEntrySize);
        if (!files.empty() && !(files.back().cKey < row.cKey)) {
            return false;
        }
        if (count > 1) {
            ExtraEKeys extra{row.cKey, {}};
            for (size_t i = 1; i < count; ++i) {
                extra.eKeys.push_back(readKey(p + kCKeyEntrySize + i * 16));
            }
            extras.push_back(std::move(extra));
        }
        files.push_back(row);
        pos += length;
    }
    return allZero(page.subspan(pos));
}

bool EncodingEditor::Impl::parseEKeyPage(std::span<const u8> page, bool last) {
    size_t pos = 0;
    bool marked = false;
    while (!marked && pos + kEKeyEntrySize <= page.size()) {
        auto const slot = page.subspan(pos, kEKeyEntrySize);
        u32 const eSpec = readBE32(slot.data() + 16);
        if (eSpec == kEndMarker) {
            if (!allZero(slot.first(16)) || !allZero(slot.last(5))) {
                return false;
            }
            marked = true;
        } else if (allZero(slot)) {
            break; // Padding without a marker.
        } else {
            EKeyRow row;
            row.eKey = readKey(slot.data());
            std::memcpy(row.eSpec.data(), slot.data() + 16, row.eSpec.size());
            std::memcpy(row.size.data(), slot.data() + 20, row.size.size());
            if (eSpec >= eSpecs.size() || (!blobs.empty() && !(blobs.back().eKey < row.eKey))) {
                return false;
            }
            blobs.push_back(row);
        }
        pos += kEKeyEntrySize;
    }
    // A page with no free slot has no room for a marker, so says nothing about them.
    if (last) {
        endMarker = marked || pos + kEKeyEntrySize > page.size();
    }
    return allZero(page.subspan(pos));
}

const CKeyRow* EncodingEditor::Impl::findCKey(const Key& cKey) const {
    auto const it = std::lower_bound(files.begin(), files.end(), cKey, ByCKey{});
    return it != files.end() && it->cKey == cKey ? &*it : nullptr;
}

const EKeyRow* EncodingEditor::Impl::findEKey(const Key& eKey) const {
    auto const it = std::lower_bound(blobs.begin(), blobs.end(), eKey, ByEKey{});
    return it != blobs.end() && it->eKey == eKey ? &*it : nullptr;
}

const ExtraEKeys* EncodingEditor::Impl::findExtras(const Key& cKey) const {
    auto const it = std::lower_bound(extras.begin(), extras.end(), cKey, ByCKey{});
    return it != extras.end() && it->cKey == cKey ? &*it : nullptr;
}

EncodingEditor::Impl::Layout EncodingEditor::Impl::layout() const {
    Layout l;
    size_t used = 0;
    auto extra = extras.begin();
    for (size_t i = 0; i < files.size(); ++i) {
        size_t length = kCKeyEntrySize + 16;
        if (extra != extras.end() && extra->cKey == files[i].cKey) {
            length += (extra++)->eKeys.size() * 16;
        }
        if (i == 0 || used + length > cPageSize()) {
            l.c.push_back(i);
            used = 0;
        }
        used += length;
    }
    l.c.push_back(files.size());
    for (size_t i = 0; i < blobs.size(); i += ePageSize() / kEKeyEntrySize) {
        l.e.push_back(i);
    }
    l.e.push_back(blobs.size());

    size_t const cPages = l.c.size() - 1;
    size_t const ePages = l.e.size() - 1;
    l.sizes = {kHeaderSize,
               pool.size(),
               cPages * kTocEntrySize,
               cPages * cPageSize(),
               ePages * kTocEntrySize,
               ePages * ePageSize(),
               0};
    l.trailer = trailer;
    if (modes && (edited || cPages != cPagesAtOpen || ePages != ePagesAtOpen)) {
        l.trailer = "b:{";
        for (size_t i = 0; i + 1 < kSections; ++i) {
            l.trailer += std::to_string(l.sizes[i]);
            l.trailer += '=';
            l.trailer += (*modes)[i];
            l.trailer += ',';
        }
        l.trailer += "*=";
        l.trailer += (*modes)[kSections - 1];
        l.trailer += '}';
    }
    l.sizes[kSections - 1] = l.trailer.size();
    for (size_t const size : l.sizes) {
        l.total += size;
    }
    return l;
}

/// @p page is zeroed and one page long.
void EncodingEditor::Impl::writeCKeyPage(u8* page, const Layout& l, size_t index) const {
    auto extra = std::lower_bound(extras.begin(), extras.end(), files[l.c[index]].cKey, ByCKey{});
    for (size_t i = l.c[index]; i < l.c[index + 1]; ++i) {
        const CKeyRow& row = files[i];
        const ExtraEKeys* more = nullptr;
        if (extra != extras.end() && extra->cKey == row.cKey) {
            more = &*extra++;
        }
        size_t const count = more ? more->eKeys.size() + 1 : 1;
        page[0] = u8(count);
        std::memcpy(page + 1, row.size.data(), row.size.size());
        std::memcpy(page + 6, row.cKey.data(), 16);
        std::memcpy(page + kCKeyEntrySize, row.eKey.data(), 16);
        if (more) {
            std::memcpy(page + kCKeyEntrySize + 16, more->eKeys.data(), more->eKeys.size() * 16);
        }
        page += kCKeyEntrySize + count * 16;
    }
}

void EncodingEditor::Impl::writeEKeyPage(u8* page, const Layout& l, size_t index) const {
    size_t const count = l.e[index + 1] - l.e[index];
    for (size_t i = l.e[index]; i < l.e[index + 1]; ++i) {
        const EKeyRow& row = blobs[i];
        std::memcpy(page, row.eKey.data(), 16);
        std::memcpy(page + 16, row.eSpec.data(), row.eSpec.size());
        std::memcpy(page + 20, row.size.data(), row.size.size());
        page += kEKeyEntrySize;
    }
    bool const last = index + 2 == l.e.size();
    if (last && (endMarker || edited) && (count + 1) * kEKeyEntrySize <= ePageSize()) {
        writeBE32(page + 16, kEndMarker);
    }
}

void EncodingEditor::Impl::appendSection(std::vector<u8>& out, size_t section,
                                         const Layout& l) const {
    auto appendToc = [&](const std::vector<size_t>& starts, size_t pageSize, auto&& write,
                         auto&& firstKey) {
        std::vector<u8> page;
        for (size_t i = 0; i + 1 < starts.size(); ++i) {
            page.assign(pageSize, 0);
            write(page.data(), i);
            append(out, firstKey(starts[i]));
            append(out, md5Hash(page));
        }
    };
    auto appendPages = [&](const std::vector<size_t>& starts, size_t pageSize, auto&& write) {
        for (size_t i = 0; i + 1 < starts.size(); ++i) {
            out.resize(out.size() + pageSize);
            write(out.data() + out.size() - pageSize, i);
        }
    };
    auto writeC = [&](u8* page, size_t i) { writeCKeyPage(page, l, i); };
    auto writeE = [&](u8* page, size_t i) { writeEKeyPage(page, l, i); };

    switch (section) {
    case 0: {
        std::array<u8, kHeaderSize> header{'E', 'N', 1, 16, 16};
        writeBE16(header.data() + 5, cPageKB);
        writeBE16(header.data() + 7, ePageKB);
        writeBE32(header.data() + 9, u32(l.c.size() - 1));
        writeBE32(header.data() + 13, u32(l.e.size() - 1));
        writeBE32(header.data() + 18, u32(pool.size()));
        append(out, header);
        break;
    }
    case 1:
        append(out, pool);
        break;
    case 2:
        appendToc(l.c, cPageSize(), writeC,
                  [&](size_t row) -> const Key& { return files[row].cKey; });
        break;
    case 3:
        appendPages(l.c, cPageSize(), writeC);
        break;
    case 4:
        appendToc(l.e, ePageSize(), writeE,
                  [&](size_t row) -> const Key& { return blobs[row].eKey; });
        break;
    case 5:
        appendPages(l.e, ePageSize(), writeE);
        break;
    default:
        out.insert(out.end(), l.trailer.begin(), l.trailer.end());
        break;
    }
}

EncodingEditor::EncodingEditor(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
EncodingEditor::~EncodingEditor() = default;
EncodingEditor::EncodingEditor(EncodingEditor&&) noexcept = default;
EncodingEditor& EncodingEditor::operator=(EncodingEditor&&) noexcept = default;

std::optional<EncodingEditor> EncodingEditor::open(std::span<const u8> decoded) {
    auto impl = std::make_unique<Impl>();
    if (!impl->parse(decoded)) {
        return std::nullopt;
    }
    return EncodingEditor(std::move(impl));
}

size_t EncodingEditor::fileCount() const {
    return m_impl ? m_impl->files.size() : 0;
}

size_t EncodingEditor::blobCount() const {
    return m_impl ? m_impl->blobs.size() : 0;
}

u32 EncodingEditor::eSpecCount() const {
    return m_impl ? u32(m_impl->eSpecs.size()) : 0;
}

std::string EncodingEditor::eSpec(u32 index) const {
    return index < eSpecCount() ? std::string(m_impl->spec(index)) : std::string();
}

std::optional<u32> EncodingEditor::findESpec(const std::string& spec) const {
    for (u32 i = 0; i < eSpecCount(); ++i) {
        if (spec == m_impl->spec(i)) {
            return i;
        }
    }
    return std::nullopt;
}

std::optional<EncodingFile> EncodingEditor::findFile(std::span<const u8> cKey) const {
    if (!m_impl || cKey.size() != 16) {
        return std::nullopt;
    }
    const CKeyRow* const row = m_impl->findCKey(readKey(cKey.data()));
    if (!row) {
        return std::nullopt;
    }
    EncodingFile out{row->cKey, readBE40(row->size.data()), {}};
    auto addBlob = [&](const Key& eKey) {
        out.blobs.push_back(findBlob(eKey).value_or(EncodingBlob{eKey, 0, kNoESpec}));
    };
    addBlob(row->eKey);
    if (const ExtraEKeys* const more = m_impl->findExtras(row->cKey)) {
        for (const Key& eKey : more->eKeys) {
            addBlob(eKey);
        }
    }
    return out;
}

std::optional<EncodingBlob> EncodingEditor::findBlob(std::span<const u8> eKey) const {
    if (!m_impl || eKey.size() != 16) {
        return std::nullopt;
    }
    const EKeyRow* const row = m_impl->findEKey(readKey(eKey.data()));
    if (!row) {
        return std::nullopt;
    }
    return EncodingBlob{row->eKey, readBE40(row->size.data()), readBE32(row->eSpec.data())};
}

bool EncodingEditor::add(std::span<const EncodingFile> files, EncodingRefusal* refusal) {
    using Reason = EncodingRefusal::Reason;
    auto refuse = [&](Reason reason, const Key& key) {
        if (refusal) {
            *refusal = {reason, key};
        }
        return false;
    };
    if (files.empty()) {
        return true;
    }
    if (!m_impl || !m_impl->modes) {
        return refuse(Reason::NotEditable, files.front().cKey);
    }
    Impl& m = *m_impl;

    // Every check comes before the first change.
    std::vector<Key> cKeys;
    std::vector<Key> eKeys;
    for (const EncodingFile& file : files) {
        size_t const count = file.blobs.size();
        if (count == 0 || count > 255 || kCKeyEntrySize + count * 16 > m.cPageSize()) {
            return refuse(Reason::BadBlobCount, file.cKey);
        }
        if (file.fileSize > kMaxSize) {
            return refuse(Reason::SizeTooLarge, file.cKey);
        }
        if (m.findCKey(file.cKey)) {
            return refuse(Reason::DuplicateCKey, file.cKey);
        }
        cKeys.push_back(file.cKey);
        for (const EncodingBlob& blob : file.blobs) {
            if (blob.eKey == Key{}) {
                return refuse(Reason::ZeroEKey, blob.eKey);
            }
            if (blob.eSpec >= eSpecCount()) {
                return refuse(Reason::BadESpec, blob.eKey);
            }
            if (blob.encodedSize > kMaxSize) {
                return refuse(Reason::SizeTooLarge, blob.eKey);
            }
            if (m.findEKey(blob.eKey)) {
                return refuse(Reason::DuplicateEKey, blob.eKey);
            }
            eKeys.push_back(blob.eKey);
        }
    }
    std::sort(cKeys.begin(), cKeys.end());
    if (auto const it = std::adjacent_find(cKeys.begin(), cKeys.end()); it != cKeys.end()) {
        return refuse(Reason::DuplicateCKey, *it);
    }
    std::sort(eKeys.begin(), eKeys.end());
    if (auto const it = std::adjacent_find(eKeys.begin(), eKeys.end()); it != eKeys.end()) {
        return refuse(Reason::DuplicateEKey, *it);
    }
    // A CKey entry may name an EKey that the EKey pages lack.
    const Key* used = nullptr;
    auto check = [&](const Key& eKey) {
        if (std::binary_search(eKeys.begin(), eKeys.end(), eKey)) {
            used = &eKey;
        }
    };
    for (const CKeyRow& row : m.files) {
        check(row.eKey);
    }
    for (const ExtraEKeys& extra : m.extras) {
        std::for_each(extra.eKeys.begin(), extra.eKeys.end(), check);
    }
    if (used) {
        return refuse(Reason::DuplicateEKey, *used);
    }

    std::vector<CKeyRow> newFiles;
    std::vector<EKeyRow> newBlobs;
    for (const EncodingFile& file : files) {
        CKeyRow row{file.cKey, file.blobs.front().eKey, {}};
        writeBE40(row.size.data(), file.fileSize);
        newFiles.push_back(row);
        ExtraEKeys extra{file.cKey, {}};
        for (const EncodingBlob& blob : file.blobs) {
            EKeyRow eRow{blob.eKey, {}, {}};
            writeBE32(eRow.eSpec.data(), blob.eSpec);
            writeBE40(eRow.size.data(), blob.encodedSize);
            newBlobs.push_back(eRow);
            if (&blob != &file.blobs.front()) {
                extra.eKeys.push_back(blob.eKey);
            }
        }
        if (!extra.eKeys.empty()) {
            m.extras.push_back(std::move(extra));
        }
    }
    std::sort(m.extras.begin(), m.extras.end(), ByCKey{});

    // Merge into exactly sized arrays, one at a time, to keep the peak low.
    auto merge = [](auto& rows, auto& added, auto less) {
        std::sort(added.begin(), added.end(), less);
        std::remove_reference_t<decltype(rows)> merged(rows.size() + added.size());
        std::merge(rows.begin(), rows.end(), added.begin(), added.end(), merged.begin(), less);
        rows = std::move(merged);
    };
    merge(m.files, newFiles, ByCKey{});
    merge(m.blobs, newBlobs, ByEKey{});
    m.edited = true;
    return true;
}

bool EncodingEditor::validate() const {
    if (!m_impl) {
        return false;
    }
    std::vector<Key> listed;
    listed.reserve(m_impl->blobs.size());
    for (const CKeyRow& row : m_impl->files) {
        listed.push_back(row.eKey);
    }
    for (const ExtraEKeys& extra : m_impl->extras) {
        listed.insert(listed.end(), extra.eKeys.begin(), extra.eKeys.end());
    }
    std::sort(listed.begin(), listed.end());
    return std::equal(listed.begin(), listed.end(), m_impl->blobs.begin(), m_impl->blobs.end(),
                      [](const Key& key, const EKeyRow& row) { return key == row.eKey; });
}

std::vector<u8> EncodingEditor::serialize() const {
    std::vector<u8> out;
    if (!m_impl) {
        return out;
    }
    auto const l = m_impl->layout();
    out.reserve(l.total);
    for (size_t i = 0; i < kSections; ++i) {
        m_impl->appendSection(out, i, l);
    }
    return out;
}

std::optional<EncodingBlte> EncodingEditor::encode() const {
    if (!m_impl || !m_impl->modes) {
        return std::nullopt;
    }
    auto const l = m_impl->layout();
    for (size_t const size : l.sizes) {
        // A frame's sizes are 32-bit; leave room for what compression may add.
        if (size > 0xF0000000u) {
            return std::nullopt;
        }
    }

    // Sections are written straight into the blob, so the file is not held twice.
    EncodingBlte out;
    std::vector<u8>& blob = out.blob;
    blob.reserve(kBlteHeaderSize + l.total + l.total / 1000 + 1024);
    blob.resize(kBlteHeaderSize);
    storages::common::MD5 content;
    for (size_t i = 0; i < kSections; ++i) {
        size_t const start = blob.size();
        if ((*m_impl->modes)[i] == 'n') {
            blob.push_back('N');
            m_impl->appendSection(blob, i, l);
            content.update(std::span<const u8>(blob).subspan(start + 1));
        } else {
            std::vector<u8> section;
            section.reserve(l.sizes[i]);
            m_impl->appendSection(section, i, l);
            content.update(section);
            std::vector<u8> const packed = storages::common::zlibCompress(section);
            if (packed.empty()) {
                return std::nullopt;
            }
            blob.push_back('Z');
            append(blob, packed);
        }
        u8* const entry = blob.data() + 12 + 24 * i;
        writeBE32(entry, u32(blob.size() - start));
        writeBE32(entry + 4, u32(l.sizes[i]));
        Key const md5 = md5Hash(std::span<const u8>(blob).subspan(start));
        std::memcpy(entry + 8, md5.data(), md5.size());
    }
    std::memcpy(blob.data(), "BLTE", 4);
    writeBE32(blob.data() + 4, u32(kBlteHeaderSize));
    writeBE32(blob.data() + 8, 0x0F000000u | u32(kSections)); // Flags, 24-bit frame count.

    out.eKey = md5Hash(std::span<const u8>(blob).first(kBlteHeaderSize));
    out.cKey = content.finalize();
    out.encodedSize = blob.size();
    out.decodedSize = l.total;
    return out;
}

} // namespace whiteout::storages::casc

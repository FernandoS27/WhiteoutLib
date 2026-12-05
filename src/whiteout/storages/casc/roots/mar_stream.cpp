// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "mar_stream.h"

#include <cstring>

namespace whiteout::storages::casc {

namespace {

constexpr u8 kMarSignature[4] = {'M', 'A', 'R', 0};

// ----------------------------------------------------------------------------
// Reader
// ----------------------------------------------------------------------------

class Reader {
public:
    explicit Reader(std::span<const u8> data) : m_data(data) {}

    size_t remaining() const {
        return m_data.size() - m_pos;
    }

    bool take(void* dst, size_t n) {
        if (n > remaining())
            return false;
        if (n != 0)
            std::memcpy(dst, m_data.data() + m_pos, n);
        m_pos += n;
        return true;
    }

    bool u32v(u32& v) {
        return take(&v, 4);
    }
    bool u64v(u64& v) {
        return take(&v, 8);
    }

    /// Skip the zero padding that rounds a block of @p n bytes up to 8.
    bool pad(u64 n) {
        size_t const p = static_cast<size_t>((0 - n) & 7);
        if (p > remaining())
            return false;
        m_pos += p;
        return true;
    }

    /// block<T>: u64 byte count, the bytes, padding to 8. The count must be a multiple of
    /// sizeof(T) (the game's error 10).
    template <typename T>
    bool block(std::vector<T>& out) {
        u64 bytes = 0;
        if (!u64v(bytes) || bytes > remaining() || bytes % sizeof(T) != 0)
            return false;
        out.resize(static_cast<size_t>(bytes / sizeof(T)));
        if (!take(out.data(), static_cast<size_t>(bytes)))
            return false;
        return pad(bytes);
    }

    bool atEnd() const {
        return m_pos == m_data.size();
    }

private:
    std::span<const u8> m_data;
    size_t m_pos = 0;
};

bool readSparse(Reader& r, MarSparseArray& s) {
    if (!r.block(s.itemBits) || !r.u32v(s.totalItemCount) || !r.u32v(s.validItemCount))
        return false;
    if (s.validItemCount > s.totalItemCount)
        return false;
    // base values are 12-byte entries.
    u64 bytes = 0;
    if (!r.u64v(bytes) || bytes > r.remaining() || bytes % 12 != 0)
        return false;
    s.baseValues.resize(static_cast<size_t>(bytes / 12));
    for (auto& b : s.baseValues) {
        if (!r.u32v(b.base) || !r.u32v(b.packed[0]) || !r.u32v(b.packed[1]))
            return false;
    }
    return r.pad(bytes) && r.block(s.selectIndex0) && r.block(s.selectIndex1);
}

/// The MAR config word: bits 0xFFF00000 are reserved; the other fields have fixed sets.
bool configWordValid(u32 w) {
    if (w & 0xFFF00000u)
        return false;
    u32 const f2 = w & 0xF80u;
    u32 const f3 = w & 0xF000u;
    u32 const f4 = w & 0xF0000u;
    return f2 <= 2048 && (f3 == 0 || f3 == 4096 || f3 == 8192) &&
           (f4 == 0 || f4 == 0x10000 || f4 == 0x20000);
}

/// Everything up to and including the fragment table. Decides whether a child follows.
bool readHead(Reader& r, MarDatabase& db, bool& hasChild) {
    if (!readSparse(r, db.collisionTable) || !readSparse(r, db.fileNameIndexes) ||
        !readSparse(r, db.collisionHibitsIndexes) || !r.block(db.lobitsTable) ||
        !r.block(db.hibitsData) || !r.u32v(db.hibitsBitsPerEntry) || !r.u32v(db.hibitsMask) ||
        !r.u64v(db.hibitsEntryCount))
        return false;
    if (db.hibitsBitsPerEntry > 32)
        return false;
    if (!r.block(db.pathFragments) || !readSparse(r, db.pathMarks))
        return false;
    hasChild = db.collisionHibitsIndexes.validItemCount != 0 && db.pathFragments.empty();
    return true;
}

/// Hash table, field_214 and the config word (after the child, if any).
bool readTail(Reader& r, MarDatabase& db) {
    u64 bytes = 0;
    if (!r.u64v(bytes) || bytes > r.remaining() || bytes % 12 != 0)
        return false;
    db.hashTable.resize(static_cast<size_t>(bytes / 12));
    for (auto& h : db.hashTable) {
        if (!r.u32v(h.nodeIndex) || !r.u32v(h.childTableIndex) || !r.u32v(h.fragmentOffset))
            return false;
    }
    if (!r.pad(bytes) || !r.u32v(db.field214) || !r.u32v(db.configWord))
        return false;
    return configWordValid(db.configWord);
}

// ----------------------------------------------------------------------------
// Writer
// ----------------------------------------------------------------------------

class Writer {
public:
    explicit Writer(std::vector<u8>& out) : m_out(out) {}

    void raw(const void* p, size_t n) {
        const u8* b = static_cast<const u8*>(p);
        m_out.insert(m_out.end(), b, b + n);
    }
    void u32v(u32 v) {
        raw(&v, 4);
    }
    void u64v(u64 v) {
        raw(&v, 8);
    }
    void pad(u64 n) {
        m_out.insert(m_out.end(), static_cast<size_t>((0 - n) & 7), 0);
    }

    template <typename T>
    void block(const std::vector<T>& v) {
        u64 const bytes = static_cast<u64>(v.size()) * sizeof(T);
        u64v(bytes);
        raw(v.data(), static_cast<size_t>(bytes));
        pad(bytes);
    }

private:
    std::vector<u8>& m_out;
};

bool sparseValid(const MarSparseArray& s) {
    return s.validItemCount <= s.totalItemCount;
}

void writeSparse(Writer& w, const MarSparseArray& s) {
    w.block(s.itemBits);
    w.u32v(s.totalItemCount);
    w.u32v(s.validItemCount);
    u64 const bytes = static_cast<u64>(s.baseValues.size()) * 12;
    w.u64v(bytes);
    for (const auto& b : s.baseValues) {
        w.u32v(b.base);
        w.u32v(b.packed[0]);
        w.u32v(b.packed[1]);
    }
    w.pad(bytes);
    w.block(s.selectIndex0);
    w.block(s.selectIndex1);
}

void writeHead(Writer& w, const MarDatabase& db) {
    writeSparse(w, db.collisionTable);
    writeSparse(w, db.fileNameIndexes);
    writeSparse(w, db.collisionHibitsIndexes);
    w.block(db.lobitsTable);
    w.block(db.hibitsData);
    w.u32v(db.hibitsBitsPerEntry);
    w.u32v(db.hibitsMask);
    w.u64v(db.hibitsEntryCount);
    w.block(db.pathFragments);
    writeSparse(w, db.pathMarks);
}

void writeTail(Writer& w, const MarDatabase& db) {
    u64 const bytes = static_cast<u64>(db.hashTable.size()) * 12;
    w.u64v(bytes);
    for (const auto& h : db.hashTable) {
        w.u32v(h.nodeIndex);
        w.u32v(h.childTableIndex);
        w.u32v(h.fragmentOffset);
    }
    w.pad(bytes);
    w.u32v(db.field214);
    w.u32v(db.configWord);
}

} // namespace

// ----------------------------------------------------------------------------
// Public API
// ----------------------------------------------------------------------------

bool parseMar(std::span<const u8> data, MarDatabase& out) {
    if (data.size() < 4 || std::memcmp(data.data(), kMarSignature, 4) != 0)
        return false;
    Reader r(data.subspan(4));

    // The child database sits between its parent's fragment table and hash table, so the heads
    // are read down the chain and the tails back up it. Iterative: nesting depth is unbounded.
    out = MarDatabase();
    std::vector<MarDatabase*> chain;
    MarDatabase* cur = &out;
    for (;;) {
        bool hasChild = false;
        if (!readHead(r, *cur, hasChild))
            return false;
        chain.push_back(cur);
        if (!hasChild)
            break;
        cur->child = std::make_unique<MarDatabase>();
        cur = cur->child.get();
    }
    for (size_t i = chain.size(); i-- > 0;) {
        if (!readTail(r, *chain[i]))
            return false;
    }
    return r.atEnd();
}

bool serializeMar(const MarDatabase& mar, std::vector<u8>& out) {
    out.clear();

    // Validate the whole chain first so a failure leaves no partial output.
    std::vector<const MarDatabase*> chain;
    for (const MarDatabase* db = &mar; db; db = db->child.get()) {
        bool const childAllowed =
            db->collisionHibitsIndexes.validItemCount != 0 && db->pathFragments.empty();
        if (static_cast<bool>(db->child) != childAllowed)
            return false;
        if (!sparseValid(db->collisionTable) || !sparseValid(db->fileNameIndexes) ||
            !sparseValid(db->collisionHibitsIndexes) || !sparseValid(db->pathMarks))
            return false;
        if (db->hibitsBitsPerEntry > 32 || !configWordValid(db->configWord))
            return false;
        chain.push_back(db);
    }

    Writer w(out);
    w.raw(kMarSignature, 4);
    for (const MarDatabase* db : chain)
        writeHead(w, *db);
    for (size_t i = chain.size(); i-- > 0;)
        writeTail(w, *chain[i]);
    return true;
}

bool checkMarInvariants(const MarDatabase& mar, std::string* why) {
    auto fail = [&](const char* msg) {
        if (why)
            *why = msg;
        return false;
    };
    for (const MarDatabase* db = &mar; db; db = db->child.get()) {
        // Child databases hold only fragments: their file_name_indexes is empty, so the
        // "total - 1" relation applies to databases that have one.
        if (db->lobitsTable.size() != db->collisionHibitsIndexes.totalItemCount)
            return fail("lobits bytes != collision_hibits_indexes.total");
        if (db->fileNameIndexes.totalItemCount != 0 &&
            db->lobitsTable.size() != db->fileNameIndexes.totalItemCount - 1)
            return fail("lobits bytes != file_name_indexes.total - 1");
        if (db->collisionHibitsIndexes.validItemCount != db->hibitsEntryCount)
            return fail("collision_hibits_indexes.valid != hibits entry count");
        size_t const n = db->hashTable.size();
        if (n == 0 || (n & (n - 1)) != 0)
            return fail("hash table size is not a power of two");
    }
    return true;
}

} // namespace whiteout::storages::casc

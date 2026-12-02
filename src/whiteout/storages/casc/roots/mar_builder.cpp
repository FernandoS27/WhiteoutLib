// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "mar_builder.h"

#include <algorithm>
#include <bit>
#include <numeric>
#include <unordered_map>

namespace whiteout::storages::casc {

namespace {

/// Append-only bit vector, LSB first within u32 words.
class BitBuilder {
public:
    void push(bool bit) {
        if ((m_size & 31) == 0)
            m_words.push_back(0);
        if (bit)
            m_words.back() |= 1u << (m_size & 31);
        ++m_size;
    }
    u32 size() const {
        return m_size;
    }
    std::span<const u32> words() const {
        return m_words;
    }

private:
    std::vector<u32> m_words;
    u32 m_size = 0;
};

bool bitAt(std::span<const u32> words, u64 i) {
    return (words[i >> 5] >> (i & 31)) & 1u;
}

/// RankIndex rel fields: rel1..rel4 in the first word (7, 8, 8, 9 bits), rel5..rel7 in the
/// second (9, 9, 9 bits).
void packRel(MarBaseValue& b, const u32 rel[8]) {
    b.packed[0] = (rel[1] & 0x7Fu) | ((rel[2] & 0xFFu) << 7) | ((rel[3] & 0xFFu) << 15) |
                  ((rel[4] & 0x1FFu) << 23);
    b.packed[1] = (rel[5] & 0x1FFu) | ((rel[6] & 0x1FFu) << 9) | ((rel[7] & 0x1FFu) << 18);
}

} // namespace

MarSparseArray buildMarBitVector(std::span<const u32> words, u32 bitCount, bool withSelect0,
                                 bool withSelect1) {
    MarSparseArray s;
    if (bitCount == 0)
        return s;

    size_t const wordCount64 = (static_cast<size_t>(bitCount) + 63) / 64;
    s.itemBits.assign(wordCount64 * 2, 0);
    for (size_t i = 0; i < s.itemBits.size() && i < words.size(); ++i)
        s.itemBits[i] = words[i];
    // Bits at or beyond bitCount do not exist.
    size_t const bitCapacity = s.itemBits.size() * 32;
    for (size_t i = bitCount; i < bitCapacity; ++i)
        s.itemBits[i >> 5] &= ~(1u << (i & 31));
    s.totalItemCount = bitCount;

    // Rank index: one entry per 512 bits, plus a final entry holding the total.
    size_t const blocks = (static_cast<size_t>(bitCount) + 511) / 512;
    s.baseValues.resize(blocks + 1);
    u32 ones = 0;
    for (size_t b = 0; b < blocks; ++b) {
        u32 rel[8] = {};
        u32 const blockStart = ones;
        s.baseValues[b].base = blockStart;
        for (u32 sub = 0; sub < 8; ++sub) {
            rel[sub] = ones - blockStart;
            for (u32 w = 0; w < 2; ++w) {
                size_t const idx = b * 16 + sub * 2 + w;
                if (idx < s.itemBits.size())
                    ones += static_cast<u32>(std::popcount(s.itemBits[idx]));
            }
        }
        packRel(s.baseValues[b], rel);
    }
    s.baseValues[blocks].base = ones;
    s.validItemCount = ones;

    // Select samples: the bit index of one / zero number 0, 512, 1024 ..., then the bit count.
    auto samples = [&](bool wanted) {
        std::vector<u32> out;
        u32 seen = 0;
        for (u32 i = 0; i < bitCount; ++i) {
            if (bitAt(s.itemBits, i) == wanted) {
                if (seen % 512 == 0)
                    out.push_back(i);
                ++seen;
            }
        }
        out.push_back(bitCount);
        return out;
    };
    if (withSelect0)
        s.selectIndex0 = samples(false);
    if (withSelect1)
        s.selectIndex1 = samples(true);
    return s;
}

namespace {

struct Node {
    u32 lo = 0, hi = 0; ///< Key range (sorted order) this node covers.
    u32 depth = 0;      ///< Characters consumed including this node's label.
    u32 parent = 0;
    u32 labelStart = 0; ///< Key position where the label starts.
    u32 labelLen = 0;   ///< 0 for the root.
    u32 firstKey = 0;   ///< Index of a key that carries the label.
    bool terminal = false;
    u32 firstChild = 0, childCount = 0;
    u32 link = 0; ///< Tail offset for labels longer than one byte.
};

} // namespace

bool buildMar(std::span<const std::string> keys, MarDatabase& out, std::vector<u32>* itemOfKey) {
    out = MarDatabase();
    for (const std::string& k : keys) {
        if (k.empty() || k.find('\0') != std::string::npos)
            return false;
    }
    std::vector<u32> order(keys.size());
    std::iota(order.begin(), order.end(), 0u);
    std::sort(order.begin(), order.end(), [&](u32 a, u32 b) { return keys[a] < keys[b]; });
    for (size_t i = 1; i < order.size(); ++i) {
        if (keys[order[i]] == keys[order[i - 1]])
            return false;
    }
    auto key = [&](u32 sortedIndex) -> const std::string& { return keys[order[sortedIndex]]; };

    // Breadth-first radix trie: node ids are assigned in BFS order, siblings by first byte.
    std::vector<Node> nodes;
    nodes.reserve(keys.size() * 2 + 1);
    nodes.push_back(Node{0, static_cast<u32>(keys.size()), 0, 0, 0, 0, 0, false, 0, 0, 0});
    std::vector<u32> nodeOfSorted(keys.size(), 0); // node where each key ends
    std::vector<char> tail;
    std::unordered_map<std::string, u32> tailOffsets; // identical labels share one offset

    for (size_t id = 0; id < nodes.size(); ++id) {
        Node n = nodes[id];
        u32 lo = n.lo;
        if (id != 0 && key(lo).size() == n.depth) {
            nodes[id].terminal = true;
            nodeOfSorted[lo] = static_cast<u32>(id);
            ++lo;
        }
        nodes[id].firstChild = static_cast<u32>(nodes.size());
        while (lo < n.hi) {
            // Group keys sharing the next byte; their common prefix becomes the child's label.
            u32 hi = lo + 1;
            u8 const c = static_cast<u8>(key(lo)[n.depth]);
            while (hi < n.hi && static_cast<u8>(key(hi)[n.depth]) == c)
                ++hi;
            const std::string& first = key(lo);
            const std::string& last = key(hi - 1);
            u32 len = 1;
            while (n.depth + len < first.size() && n.depth + len < last.size() &&
                   first[n.depth + len] == last[n.depth + len])
                ++len;
            Node child;
            child.lo = lo;
            child.hi = hi;
            child.parent = static_cast<u32>(id);
            child.labelStart = n.depth;
            child.labelLen = len;
            child.depth = n.depth + len;
            child.firstKey = lo;
            nodes.push_back(child);
            ++nodes[id].childCount;
            lo = hi;
        }
    }

    // Labels: one byte stays in the node, longer ones go to the tail.
    u32 maxExtra = 0;
    u32 linkCount = 0;
    for (size_t id = 1; id < nodes.size(); ++id) {
        Node& n = nodes[id];
        if (n.labelLen <= 1)
            continue;
        std::string label = key(n.firstKey).substr(n.labelStart, n.labelLen);
        auto it = tailOffsets.find(label);
        if (it == tailOffsets.end()) {
            if (tail.empty())
                tail.push_back('\0'); // offset 0 is never a fragment start
            it = tailOffsets.emplace(label, static_cast<u32>(tail.size())).first;
            tail.insert(tail.end(), label.begin(), label.end());
            tail.push_back('\0');
        }
        n.link = it->second;
        maxExtra = std::max(maxExtra, n.link >> 8);
        ++linkCount;
    }

    u32 const nodeCount = static_cast<u32>(nodes.size());
    BitBuilder louds, terminal, linkFlags;
    louds.push(true); // the super root's edge to the root
    louds.push(false);
    out.lobitsTable.assign(nodeCount, 0);
    u32 const extraBits = linkCount == 0 ? 0 : std::max<u32>(1, std::bit_width(maxExtra));
    std::vector<u32> extras;
    for (u32 id = 0; id < nodeCount; ++id) {
        const Node& n = nodes[id];
        for (u32 c = 0; c < n.childCount; ++c)
            louds.push(true);
        louds.push(false);
        terminal.push(n.terminal);
        linkFlags.push(n.labelLen > 1);
        if (id == 0)
            continue;
        if (n.labelLen > 1) {
            out.lobitsTable[id] = static_cast<u8>(n.link & 0xFF);
            extras.push_back(n.link >> 8);
        } else {
            out.lobitsTable[id] = static_cast<u8>(key(n.firstKey)[n.labelStart]);
        }
    }
    louds.push(false); // marisa's trailing sentinels
    terminal.push(false);

    out.collisionTable = buildMarBitVector(louds.words(), louds.size(), true, true);
    out.fileNameIndexes = buildMarBitVector(terminal.words(), terminal.size(), false, true);
    out.collisionHibitsIndexes =
        buildMarBitVector(linkFlags.words(), linkFlags.size(), false, false);

    // Hi bytes of the tail offsets: packed values of extraBits bits, padded to 64-bit units.
    out.hibitsBitsPerEntry = extraBits;
    out.hibitsMask = extraBits == 0 ? 0 : static_cast<u32>((u64(1) << extraBits) - 1);
    out.hibitsEntryCount = extras.size();
    size_t const totalBits = extras.size() * extraBits;
    out.hibitsData.assign(((totalBits + 63) / 64) * 2, 0);
    for (size_t i = 0; i < extras.size(); ++i) {
        u64 const pos = static_cast<u64>(i) * extraBits;
        u64 const v = extras[i];
        out.hibitsData[pos >> 5] |= static_cast<u32>(v << (pos & 31));
        if ((pos & 31) + extraBits > 32)
            out.hibitsData[(pos >> 5) + 1] |= static_cast<u32>(v >> (32 - (pos & 31)));
    }

    out.pathFragments.assign(tail.begin(), tail.end());

    // Cache: edges keyed (parent, first byte); free slots hold a sentinel that matches nothing.
    size_t cacheSize = 256;
    while (cacheSize < nodeCount / 64 && cacheSize < (size_t(1) << 16))
        cacheSize <<= 1;
    out.hashTable.assign(cacheSize, MarHashEntry{0xFFFFFFFFu, 0, 0});
    std::vector<bool> used(cacheSize, false);
    for (u32 id = 1; id < nodeCount; ++id) {
        const Node& n = nodes[id];
        u8 const label = static_cast<u8>(key(n.firstKey)[n.labelStart]);
        u32 const slot = (n.parent ^ (n.parent << 5) ^ label) & static_cast<u32>(cacheSize - 1);
        if (used[slot])
            continue;
        used[slot] = true;
        out.hashTable[slot] =
            MarHashEntry{n.parent, id, n.labelLen > 1 ? n.link : (0xFFFFFF00u | label)};
    }

    out.field214 = nodes[0].childCount; // the root's child count (num_l1_nodes)
    out.configWord = 0x21000u | 1u;     // num_tries 1, text tail, weight order flag as in 98745

    if (itemOfKey) {
        // item id = rank1(terminal, node): terminals numbered in node-id order.
        std::vector<u32> itemOfNode(nodeCount, 0);
        u32 item = 0;
        for (u32 id = 0; id < nodeCount; ++id) {
            if (nodes[id].terminal)
                itemOfNode[id] = item++;
        }
        itemOfKey->assign(keys.size(), 0);
        for (u32 s = 0; s < order.size(); ++s)
            (*itemOfKey)[order[s]] = itemOfNode[nodeOfSorted[s]];
    }
    return true;
}

} // namespace whiteout::storages::casc

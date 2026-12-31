// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file encoding_editor.h
 * @brief Offline, lossless editor for the CASC ENCODING table.
 *
 * An EncodingEditor is built from a decoded (BLTE-decoded) ENCODING file, with no CASC install or
 * CDN access, and owns its data. Unlike the table a Storage reads through, it keeps every EKey of
 * every file, the encoded sizes, the ESpec block verbatim and the file's own trailing ESpec, so
 * that the file can be written back.
 *
 * Entries can only be added, and they use ESpec strings the file already has.
 *
 * serialize() pages both tables greedily (a page takes entries until the next does not fit), as
 * Blizzard's files do; an unedited file paged that way comes back byte for byte, and any other
 * file is re-paged. After an add() the last EKey page ends in a marker slot unless it is full. The
 * trailing ESpec (`b:{22=n,<size>=z,...,*=z}`, one part per section) is
 * rewritten when a file was added or the section sizes changed, with the original's n / z choice
 * per section. A file whose trailing ESpec does not have these seven parts keeps it as it is,
 * takes no new entries and cannot be encode()d.
 *
 * open() refuses: a header other than version 1 with 16-byte keys, a zero page size, page count or
 * ESpec block size; sections longer than the data; an ESpec block that does not end in NUL or has
 * an empty string; a page whose MD5 or first key does not match its index, or that holds no entry;
 * CKeys or EKeys that are not strictly increasing; an entry that does not fit in its page; an
 * ESpec index out of range; non-zero bytes after a page's last entry (they would be lost).
 * The trailing ESpec is whatever follows the last page, so truncation inside it is not detected.
 *
 * @code
 *   auto enc = EncodingEditor::open(decoded);
 *   EncodingFile file{cKey, size, {{eKey, encodedSize, *enc->findESpec("z")}}};
 *   if (enc->add({&file, 1}))
 *       auto blte = enc->encode(); // blob plus the keys and sizes the build config names
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/encoding_editor.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::storages::casc {

/// One encoded form of a file.
struct EncodingBlob {
    std::array<u8, 16> eKey{};
    u64 encodedSize = 0; ///< Below 2^40.
    u32 eSpec = 0;       ///< Index into the ESpec block; see EncodingEditor::eSpec().
};

/// A content key and the blobs that decode to it.
struct EncodingFile {
    std::array<u8, 16> cKey{};
    u64 fileSize = 0; ///< Decoded size, below 2^40.
    std::vector<EncodingBlob> blobs;
};

/// Why EncodingEditor::add() added nothing.
struct EncodingRefusal {
    enum class Reason {
        DuplicateCKey, ///< In the table already, or twice in the call.
        DuplicateEKey, ///< In the table already, or twice in the call.
        ZeroEKey,      ///< All zero, which marks the end of a page.
        BadESpec,      ///< Index out of range.
        BadBlobCount,  ///< No blob, over 255, or more than a CKey page holds.
        SizeTooLarge,  ///< Does not fit in 40 bits.
        NotEditable,   ///< The trailing ESpec does not have the seven-part form.
    };
    Reason reason = Reason::DuplicateCKey;
    std::array<u8, 16> key{}; ///< The CKey or EKey concerned.
};

/// An ENCODING file encoded as BLTE, one frame per section.
struct EncodingBlte {
    std::vector<u8> blob;
    std::array<u8, 16> eKey{}; ///< MD5 of the BLTE header.
    std::array<u8, 16> cKey{}; ///< MD5 of the decoded file.
    u64 encodedSize = 0;
    u64 decodedSize = 0;
};

/// Offline ENCODING editor.
class EncodingEditor {
public:
    /// EncodingBlob::eSpec of an EKey that the EKey pages do not list.
    static constexpr u32 kNoESpec = 0xFFFFFFFF;

    ~EncodingEditor();
    EncodingEditor(const EncodingEditor&) = delete;
    EncodingEditor& operator=(const EncodingEditor&) = delete;
    EncodingEditor(EncodingEditor&& other) noexcept;
    EncodingEditor& operator=(EncodingEditor&& other) noexcept;

    /// @param decoded The decoded ENCODING file; not referenced after the call.
    /// @return The editor, or std::nullopt if @p decoded is refused (see the file comment).
    static std::optional<EncodingEditor> open(std::span<const u8> decoded);

    /// @return Number of CKey entries.
    size_t fileCount() const;

    /// @return Number of EKey entries.
    size_t blobCount() const;

    u32 eSpecCount() const;

    /// @return ESpec string @p index, or an empty string if out of range.
    std::string eSpec(u32 index) const;

    /// @return Index of the first ESpec string equal to @p spec.
    std::optional<u32> findESpec(const std::string& spec) const;

    /// @return The entry of the 16-byte @p cKey. A blob whose EKey the EKey pages lack has
    ///         encodedSize 0 and eSpec kNoESpec.
    std::optional<EncodingFile> findFile(std::span<const u8> cKey) const;

    /// @return The EKey entry of the 16-byte @p eKey.
    std::optional<EncodingBlob> findBlob(std::span<const u8> eKey) const;

    /// Add new files, all of them or none.
    /// @param refusal If not null, set when the call returns false.
    /// @return False if anything was refused; the table is then unchanged.
    bool add(std::span<const EncodingFile> files, EncodingRefusal* refusal = nullptr);

    /// @return True if the EKey pages list exactly the EKeys of all CKey entries, which the
    ///         StarCraft II client requires. Other clients have not been checked.
    bool validate() const;

    /// @return The decoded ENCODING file; empty for a moved-from object.
    std::vector<u8> serialize() const;

    /// @return serialize() as BLTE, or std::nullopt if the trailing ESpec does not have the
    ///         seven-part form, a section does not fit a BLTE frame or compression fails.
    std::optional<EncodingBlte> encode() const;

private:
    struct Impl;
    explicit EncodingEditor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::storages::casc

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow
/**
 * @file raw_store_writer.h
 * @brief Writes a local MNDX store from blobs as the CDN serves them.
 *
 * A RawStoreWriter takes BLTE blobs one at a time and stores them unchanged, laid out the way the
 * client lays out its own store. The caller owns the loop, so where the blobs come from, retries,
 * progress and cancelling are up to it.
 *
 * @code
 *   auto writer = RawStoreWriter::create("C:/Games/StarCraft II");
 *   for (auto& blob : blobs)
 *       if (!writer->addBlob(blob.eKey, blob.bytes))
 *           ...                              // writer->error() says whether to fetch it again
 *   writer->addConfig(buildKey, buildConfig);
 *   writer->addConfig(cdnKey, cdnConfig);
 *   for (auto& index : indices)              // every index the CDN config names; the two group
 *                                            // indices may be left out
 *       writer->addArchiveIndex(index.key, index.bytes);
 *   writer->finish(buildInfo);
 * @endcode
 */
#pragma once

#if !defined(WHITEOUT_HAS_CASC)
#error                                                                                             \
    "<whiteout/storages/casc/raw_store_writer.h> requires CASC support. Configure with -DWHITEOUT_ENABLE_CASC=ON and link against the whiteout_casc target."
#endif

#include <whiteout/common_types.h>
#include <whiteout/storages/casc/types.h>

#include <memory>
#include <optional>
#include <span>
#include <string>

namespace whiteout::storages::casc {

/// Why a RawStoreWriter call failed, by what the caller can do about it.
enum class RawStoreError : u8 {
    None = 0,     ///< The last call succeeded.
    DamagedData,  ///< The bytes do not match their key. Fetch them again; nothing was written.
    BadInput,     ///< The call or its arguments are wrong; a retry fails too. Nothing was written.
    MissingPiece, ///< finish() needs something not added yet. Add it and call finish() again.
    WriteFailed,  ///< The store could not be written, and every later call fails. A new store is
                  ///< unusable; one that was added to still opens.
    KeyBlocked,   ///< Only after append(): the client holds a part of this blob, or has removed it.
                  ///< A retry fails too; a new store can take the blob. Nothing was written.
};

struct RawStoreOptions {
    /// Largest size of a data.NNN segment in bytes, at most the client's 1 GiB.
    u32 segmentSize = 0x40000000;
    /// Name of the store's folder below the root.
    std::string dataFolder = "SC2Data";
    /// Only MNDX roots (StarCraft II and Heroes of the Storm) use this layout.
    /// The caller identifies the root format because blobs may be encrypted.
    RootFormat rootFormat = RootFormat::Mndx;
};

/// Why RawStoreWriter::resume() gave no writer.
enum class RawResumeError : u8 {
    None = 0,      ///< It did.
    BadInput,      ///< No root was given, or an option is out of range.
    NotUnfinished, ///< Not a folder that a writer with these options left. It may be in use.
    Finished,      ///< The folder has a .build.info.
    Damaged,       ///< A blob in a completed segment is not as it was written.
    Inaccessible,  ///< A file or folder cannot be read or changed.
};

/// What RawStoreWriter::resume() does about a damaged blob in a completed segment.
enum class RawResumeDamage : u8 {
    Refuse, ///< Change nothing and report RawResumeError::Damaged.
    Drop,   ///< Delete that blob and all blobs added after it, which may be most of the store.
};

/// Why RawStoreWriter::append() gave no writer.
enum class RawAppendError : u8 {
    None = 0,     ///< It did.
    BadInput,     ///< No root was given, or an option is out of range.
    NotFinished,  ///< There is no .build.info. See RawStoreWriter::resume().
    Damaged,      ///< Something verifyStore() reports about the .idx or data files, or a client has
                  ///< begun to write to a data file that no .idx file names.
    Unsupported,  ///< The journal has an entry of an unknown type.
    InUse,        ///< A client has the store open. Noticed on Windows only.
    Inaccessible, ///< A file or folder cannot be read or changed.
};

/// Writer of a local store: a new one, or one to add to. Not thread-safe.
///
/// Writes are buffered, so a failed write may be reported by a later call than the one that added
/// the data. Each file is flushed to the disk (fsync(), on Windows FlushFileBuffers()) once it is
/// complete, a segment when it is closed. finish() gives .build.info its name only after all files
/// and, except on Windows, the folders holding them have been flushed, and flushes the root folder
/// again afterwards. Until then the file is .build.info.tmp, which is there before the first .idx
/// file and stays if finish() fails or is cut off. How safe that is against a power cut is up to
/// the system and the drive: on Windows the new names are left to the file system, and on macOS
/// fsync() does not empty the drive's cache. Destroying the writer before finish() leaves the blobs
/// added so far in place, without the .idx files and .build.info that would make the folder a
/// store; resume() takes it up from there.
class RawStoreWriter {
public:
    ~RawStoreWriter();
    RawStoreWriter(const RawStoreWriter&) = delete;
    RawStoreWriter& operator=(const RawStoreWriter&) = delete;
    RawStoreWriter(RawStoreWriter&& other) noexcept;
    RawStoreWriter& operator=(RawStoreWriter&& other) noexcept;

    /**
     * @brief Start a store.
     * @param root Install folder (UTF-8), which must be missing or empty. Created if missing.
     *             A relative path is resolved here, once.
     * @param opts Segment size and folder name.
     * @return The writer, or std::nullopt if the folder is not empty or cannot be created, or an
     *         option is out of range.
     */
    static std::optional<RawStoreWriter> create(const std::string& root,
                                                const RawStoreOptions& opts = {});

    /**
     * @brief Go on with a store whose writer stopped before the end of finish(), after a crash as
     *        well.
     *
     * Reads all blobs back. In the segment that was being written, the first blob that is cut off,
     * damaged or not BLTE, which cannot be checked, is deleted with all after it. The segments
     * before it were complete and on the disk, so damage there is not from the stop; @p onDamage
     * says what to do then. Blobs that are not BLTE are kept there unchecked. Once finish() has
     * begun to write, all segments are complete; its .idx files are deleted.
     *
     * Adding the blobs hasBlob() does not know, in the order of the first run, gives the same store
     * as a run without a stop. Configs and archive indices have to be added again.
     *
     * Reading takes as long as the disk needs for the store; one blob at a time is held in memory.
     * @param root Install folder (UTF-8). It may hold other files next to the store's folder.
     * @param opts As given to create().
     * @param onDamage What to do about a damaged blob in a completed segment.
     * @param why If not null, receives the reason if there is no writer, else None.
     * @return The writer, or std::nullopt. Nothing has been changed then, unless the reason is
     *         Inaccessible.
     */
    static std::optional<RawStoreWriter> resume(const std::string& root,
                                                const RawStoreOptions& opts = {},
                                                RawResumeDamage onDamage = RawResumeDamage::Refuse,
                                                RawResumeError* why = nullptr);

    /**
     * @brief Add to a finished store, also one a client has used, for example to bring it to
     *        another build.
     *
     * Existing data.NNN and .idx files are never changed. New blobs go into new data files, and
     * finish() writes the next generation of the .idx files they belong in, with the client's
     * journal carried over, before it replaces .build.info. Wherever that is cut off, the store
     * still opens with the old build, and calling append() again takes up the blobs in data files
     * that no .idx file names yet; other blobs that hasBlob() does not know are added again. Old
     * .idx files and blobs that no build needs any more stay.
     *
     * No client may run from this call to the end of finish(). One that already runs is noticed on
     * Windows only, and none is kept from starting, so that is up to the caller. If one has used
     * the store by the time of finish(), that fails with RawStoreError::WriteFailed and leaves the
     * index as it is; call append() again. A client that starts during finish() is not noticed.
     *
     * The blobs already there are not read: run verifyStore() first if they may be damaged. Configs
     * and archive indices already there count for finish() if they are good.
     * @param root Install folder (UTF-8).
     * @param opts The segment size limits new data files only.
     * @param why If not null, receives the reason if there is no writer, else None.
     * @return The writer, or std::nullopt. Nothing has been changed then, unless the reason is
     *         InUse or Inaccessible, and then nothing the store needs.
     */
    static std::optional<RawStoreWriter> append(const std::string& root,
                                                const RawStoreOptions& opts = {},
                                                RawAppendError* why = nullptr);

    /// @return Whether the store has the whole blob with this 16-byte EKey. Of the blobs there
    ///         before append() only the first nine bytes are compared; the client's index has no
    ///         more. Leaves error() alone.
    bool hasBlob(std::span<const u8> eKey) const;

    /**
     * @brief Store a BLTE blob.
     *
     * Checks the EKey, the size and the MD5 of every chunk, without decoding any.
     * @param eKey The blob's 16-byte EKey. The first nine bytes must be new to the store. (Two
     *             different keys can also collide in the index; the second is refused.)
     * @param blte The blob, which with its 30-byte header must fit into one segment.
     */
    bool addBlob(std::span<const u8> eKey, std::span<const u8> blte);

    /// Store a blob that is not BLTE, such as the patch manifest. Its content is NOT checked beyond
    /// not being empty: the key of such a blob is not a plain hash of its bytes.
    bool addRawBlob(std::span<const u8> eKey, std::span<const u8> bytes);

    /// Store a build or CDN config. @p key is the MD5 of @p bytes in hex. Adding it twice is fine.
    bool addConfig(const std::string& key, std::span<const u8> bytes);

    /// Store a CDN index (archive, group, file or patch index). @p key is its name in the CDN
    /// config, in hex; the footer and every block are checked. Adding it twice is fine.
    bool addArchiveIndex(const std::string& key, std::span<const u8> bytes);

    /**
     * @brief Complete the store: write the .idx files, then .build.info.
     *
     * Every build in @p buildInfo must have its build config and CDN config in the store, and every
     * index the CDN config names except `archive-group` and `patch-archive-group`, which the client
     * makes itself; each of the 16 .idx buckets of a new store must hold a blob. All of that is
     * checked before anything is written.
     * @param buildInfo Content of .build.info, stored unchanged.
     */
    bool finish(std::span<const u8> buildInfo);

    /// @return Why the last call failed.
    RawStoreError error() const;

    /// @return Details of the last failure, empty if there was none. For MissingPiece it lists
    ///         everything known to be missing, separated by spaces: `config:<key>`, `index:<key>`
    ///         and `bucket:<two hex digits>`. The indices of a CDN config that is itself missing
    ///         are not known yet. For other errors it is a text for people.
    std::string detail() const;

private:
    struct Impl;
    explicit RawStoreWriter(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::storages::casc

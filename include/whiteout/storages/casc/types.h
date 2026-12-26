// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/**
 * @file types.h
 * @brief Type definitions and option structs for the CASC storage module
 *
 * This file defines:
 * - LocaleMasks, ContentFlags, FileOpenFlags, StorageFeatureFlags constants
 * - RootFormat enumeration and ProgressCallback
 * - FileSpanInfo, FileFullInfo, FindEntry query structs
 * - StorageTag and StorageProduct metadata structs
 * - OpenOptions, CreateOptions, WriteOptions option structs
 * - BatchReadRequest and BatchReadResult for bulk file reads
 */

#pragma once

#include <whiteout/common_types.h>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::interfaces {
class WorkerPool;
class HttpHandler;
} // namespace whiteout::interfaces

namespace whiteout::storages::casc {

// ============================================================================
// Constants
// ============================================================================

/// Invalid file-data-ID sentinel.
static constexpr i32 kInvalidId = 0;

// ============================================================================
// Locale Masks
// ============================================================================

namespace LocaleMasks {
static constexpr u32 None = 0x00000000;
static constexpr u32 All = 0xFFFFFFFF;
static constexpr u32 enUS = 0x00000002;
static constexpr u32 koKR = 0x00000004;
static constexpr u32 frFR = 0x00000010;
static constexpr u32 deDE = 0x00000020;
static constexpr u32 zhCN = 0x00000040;
static constexpr u32 esES = 0x00000080;
static constexpr u32 zhTW = 0x00000100;
static constexpr u32 enGB = 0x00000200;
static constexpr u32 enCN = 0x00000400;
static constexpr u32 enTW = 0x00000800;
static constexpr u32 esMX = 0x00001000;
static constexpr u32 ruRU = 0x00002000;
static constexpr u32 ptBR = 0x00004000;
static constexpr u32 itIT = 0x00008000;
static constexpr u32 ptPT = 0x00010000;
static constexpr u32 jaJP = 0x00020000;
static constexpr u32 plPL = 0x00040000;
static constexpr u32 thTH = 0x00080000;
static constexpr u32 trTR = 0x00100000;
} // namespace LocaleMasks

// ============================================================================
// Content Flags
// ============================================================================

namespace ContentFlags {
static constexpr u32 None = 0x00000000;
static constexpr u32 LoadOnWindows = 0x00000008;
static constexpr u32 LoadOnMacOS = 0x00000010;
static constexpr u32 LowViolence = 0x00000080;
static constexpr u32 DoNotLoad = 0x00000100;
static constexpr u32 Encrypted = 0x08000000;
static constexpr u32 NoNameHash = 0x10000000;
static constexpr u32 Bundle = 0x40000000;
static constexpr u32 NoCompression = 0x80000000;
} // namespace ContentFlags

// ============================================================================
// File Open Flags
// ============================================================================

namespace FileOpenFlags {
static constexpr u32 None = 0x00000000;
static constexpr u32 IgnoreLocale = 0x00000001; ///< Return first match regardless of locale.
} // namespace FileOpenFlags

// ============================================================================
// Storage Feature Flags
// ============================================================================

namespace StorageFeatureFlags {
static constexpr u32 None = 0x00000000;
static constexpr u32 LoadOnDemand = 0x00000001; ///< Defer encoding/root loading until first use.
static constexpr u32 LazyVfsSubmanifest =
    0x00000002; ///< Resolve VFS sub-manifests on demand, not via upfront prefetch.
static constexpr u32 LazyArchiveIndex =
    0x00000004; ///< Online-only: fault in archive .index files per archive on
                ///< first miss. Local storages read through the .idx buckets
                ///< and never consult the CDN archive indices.
static constexpr u32 LazyEncodingFrames =
    0x00000008; ///< Decode encoding-table BLTE frames on demand.
static constexpr u32 LazyIdxBuckets =
    0x00000010; ///< Local-only: parse .idx buckets on first lookup.
static constexpr u32 ListAllFiles =
    0x00000020; ///< Local-only: list/enumerate every file known to the root/encoding
                ///< tables, including ones present on the CDN but not downloaded
                ///< locally. By default a local storage hides such files (they
                ///< cannot be read), so listings reflect only on-disk content.
                ///< No effect on online storages, which can fetch on demand.

/// Convenience alias enabling every lazy behaviour. Default for online storage.
static constexpr u32 FullLazy =
    LoadOnDemand | LazyVfsSubmanifest | LazyArchiveIndex | LazyEncodingFrames | LazyIdxBuckets;
} // namespace StorageFeatureFlags

// ============================================================================
// Root Format
// ============================================================================

/// Root manifest format.
/// @bind js_name=RootFormat
enum class RootFormat : u8 {
    Unknown,   ///< Could not determine format.
    Wow,       ///< World of Warcraft root (FileDataId-based, legacy MFST).
    WowTvfs,   ///< World of Warcraft root (FileDataId-based, TVFS-backed, 11.x+).
    Diablo3,   ///< Diablo III root (hierarchical directory).
    Diablo4,   ///< Diablo IV root (TVFS enriched with CoreTOC paths).
    Tvfs,      ///< TVFS prefix-tree root (WC3 Reforged and general purpose).
    Mndx,      ///< MNDX trie-based root (StarCraft II, Heroes of the Storm).
    Overwatch, ///< Overwatch root (text manifest + CMF content manifests).
    Agent,     ///< Agent/S1 text root (SC:R, Hearthstone, etc.).
};

// ============================================================================
// File ID Hint
// ============================================================================

/// Hint for disambiguating FileDataId-based lookups.
/// In Diablo IV, a single SNO ID can map to multiple entries (child, meta,
/// payload, etc.).  The hint tells the root which variant to return.
/// Roots that don't use sub-types (e.g. WoW) ignore the hint.
/// @bind js_name=FileIdHint, closed
enum class FileIdHint : u8 {
    None,    ///< Default — return the primary entry (child/main content).
    Meta,    ///< Metadata entry.
    Payload, ///< Full-resolution payload.
    Paylow,  ///< Low-resolution payload.
    Paymed,  ///< Medium-resolution payload.
};

// ============================================================================
// Progress Callback
// ============================================================================

/// Stage of the open sequence an event belongs to.
enum class ProgressStep : u8 {
    ResolvingVersion,      ///< Online: versions/cdns endpoint lookup.
    LoadingBuildConfig,    ///< Build config (fetch or disk read + parse).
    LoadingCdnConfig,      ///< CDN config (fetch or disk read + parse).
    LoadingIndexFiles,     ///< Local `.idx` bucket files.
    MappingArchives,       ///< Local `data.NNN` archives being memory-mapped.
    LoadingArchiveIndexes, ///< Online: per-archive `.index` fetches.
    LoadingEncodingTable,  ///< ENCODING manifest decode + parse.
    LoadingVfsManifests,   ///< TVFS sub-manifests (~870 on WoW retail).
    LoadingRootManifest,   ///< ROOT manifest decode + parse (listfile enrichment included).
    Ready,                 ///< Storage is usable. Always the final event.
};

/// Stable, English, UI-ready label for a step. Callers that localise should
/// switch on the enum instead.
inline const char* progressStepName(ProgressStep step) noexcept {
    switch (step) {
    case ProgressStep::ResolvingVersion:
        return "Resolving version";
    case ProgressStep::LoadingBuildConfig:
        return "Loading build config";
    case ProgressStep::LoadingCdnConfig:
        return "Loading CDN config";
    case ProgressStep::LoadingIndexFiles:
        return "Loading index files";
    case ProgressStep::MappingArchives:
        return "Mapping archives";
    case ProgressStep::LoadingArchiveIndexes:
        return "Loading archive indexes";
    case ProgressStep::LoadingEncodingTable:
        return "Loading encoding table";
    case ProgressStep::LoadingVfsManifests:
        return "Loading VFS manifests";
    case ProgressStep::LoadingRootManifest:
        return "Loading root manifest";
    case ProgressStep::Ready:
        return "Ready";
    }
    return "Unknown";
}

/// Position of an event within its step's lifetime.
enum class ProgressState : u8 {
    Begin,  ///< The step is starting. Always paired with an End.
    Update, ///< Item/byte counters advanced. Throttled — samples may be dropped.
    End,    ///< The step finished; `current`/`total` hold the final tally.
};

/**
 * @brief A single progress event.
 *
 * Every field except `step`/`state` is optional: a step that cannot count its
 * work leaves the counters at zero. `stepIndex`/`stepCount` describe the whole
 * open, so a UI can draw one honest bar without guessing how many phases are
 * left.
 */
struct ProgressInfo {
    ProgressStep step = ProgressStep::Ready;
    ProgressState state = ProgressState::Begin;

    /// Name of the thing being worked on — an archive key, a `.idx` filename,
    /// "ENCODING", a URL. A view into caller-owned memory: valid only for the
    /// duration of the callback, never retain it.
    std::string_view object;

    u64 current = 0; ///< Items processed in this step.
    u64 total = 0;   ///< Items in this step (0 = unknown).

    u64 bytesDone = 0;  ///< Bytes transferred/decoded in this step (0 = untracked).
    u64 bytesTotal = 0; ///< Expected bytes for this step (0 = unknown).

    u32 stepIndex = 0; ///< Position of `step` in the planned sequence.
    u32 stepCount = 0; ///< Steps planned for this open (0 = unknown).

    double elapsedMs = 0.0; ///< Milliseconds since the operation started.

    /// Completion of the current step in [0,1]; 0 when it reports no counts.
    double stepFraction() const noexcept {
        if (state == ProgressState::End)
            return 1.0;
        if (total != 0)
            return double(current) / double(total);
        if (bytesTotal != 0)
            return double(bytesDone) / double(bytesTotal);
        return 0.0;
    }

    /// Completion of the whole operation in [0,1]. Monotonic, but advances in
    /// jumps when a planned step turns out not to run (no VFS root, no
    /// listfile), because skipped steps are never begun.
    double overallFraction() const noexcept {
        if (stepCount == 0)
            return 0.0;
        double const done = double(stepIndex) + stepFraction();
        double const f = done / double(stepCount);
        return f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f);
    }
};

/**
 * @brief Callback for open progress reporting.
 *
 * Invoked from whichever thread is doing the work — that includes worker-pool
 * threads during the parallel index and manifest phases — but never
 * concurrently: the reporter serialises delivery. It also never makes a worker
 * wait, so a slow callback costs dropped `Update` samples rather than
 * throughput. `Begin`, `End` and `Ready` are always delivered.
 *
 * @return false to cancel the operation. The open then fails with
 *         CascError::Cancelled; already-started parallel work is allowed to
 *         drain first.
 */
using ProgressCallback = std::function<bool(const ProgressInfo& info)>;

// ============================================================================
// Query Structs
// ============================================================================

/// Information about a BLTE span within an archive.
struct FileSpanInfo {
    u32 archiveIndex = 0;
    u64 archiveOffset = 0;
    u32 encodedSize = 0;
    u64 decodedSize = 0;
};

/// Full metadata for a CASC file.
struct FileFullInfo {
    std::array<u8, 16> cKey{}; ///< Content key (MD5 of raw data).
    std::array<u8, 16> eKey{}; ///< First encoding key.
    u64 fileSize = 0;          ///< Uncompressed file size.
    u32 localeFlags = 0;
    u32 contentFlags = 0;
    i32 fileDataId = kInvalidId; ///< WoW-specific file data ID.
    std::string path;            ///< Path (if known).
};

/// Entry returned by enumerate/list operations.
/// @bind record, js_name=FindEntry
struct FindEntry {
    std::array<u8, 16> cKey{};
    u64 fileSize = 0;
    u32 localeFlags = 0;
    u32 contentFlags = 0;
    i32 fileDataId = kInvalidId;
    std::string path;
};

/// One record of an MNDX root (StarCraft II / Heroes of the Storm): a file as it exists in one
/// package. A file present in several packages has one record per package.
/// @bind record, js_name=MndxRecord
struct MndxRecord {
    std::array<u8, 16> cKey{};
    /// Encoding key. Zero unless resolved through an encoding table (MndxCatalog does; the
    /// Storage accessors leave it zero).
    std::array<u8, 16> eKey{};
    /// Full lowercase path: "<package path>/<file path inside the package>".
    std::string path;
    u32 packageIndex = 0; ///< Package index (MAR0 item) into Storage::mndxPackages().
    u32 nameOffset = 0;   ///< Offset of the package-relative file path inside `path`.
    u32 size = 0;         ///< Decoded size in bytes.
    u32 tier = 0;         ///< Raw 6-bit tier (0..63); the client compares it with a threshold.
    u32 group = 0;        ///< File index (records of one file share it).
};

/// Header words and counts of an MNDX root.
/// @bind value_object
struct MndxInfo {
    u32 headerVersion = 0;
    u32 formatVersion = 0;
    u32 buildId = 0;  ///< Header version 2 only, else 0.
    u32 buildId2 = 0; ///< Header version 2 only, else 0.
    u32 packageCount = 0;
    u32 recordCount = 0;
};

/// Lightweight view entry for enumerate callbacks.
/// All fields are valid only within the callback scope — the path is a view
/// into internal storage and must not be retained beyond the callback return.
struct EnumerateEntry {
    std::array<u8, 16> cKey{};
    u64 fileSize = 0;
    u32 localeFlags = 0;
    u32 contentFlags = 0;
    i32 fileDataId = kInvalidId;
    std::string_view path;
};

// ============================================================================
// Storage Tags & Product
// ============================================================================

/// Metadata tag (from install/download manifests).
struct StorageTag {
    std::string name;
    u16 type = 0;
};

/// Product identification info.
struct StorageProduct {
    std::string name;
    std::string version;
    std::string buildId;
};

// ============================================================================
// Options Structs
// ============================================================================

/// Options for opening an existing CASC storage.
struct OpenOptions {
    std::string path;     ///< Path to the CASC data directory.
    std::string buildKey; ///< Optional hex-MD5 to select a specific build.
    /// Optional product code selecting which build to open from a multi-product
    /// `.build.info` (e.g. "w3" for Warcraft III retail vs "w3t" for its PTR,
    /// "wow"/"wowt", "d3"/"d3t"). Matched case-insensitively against the
    /// `Product` column among *active* builds — the same mechanism as CascLib's
    /// code name. Ignored when `buildKey` already selects a build; empty selects
    /// the first active build. Open fails if the product has no active build.
    std::string product;
    u32 localeMask = LocaleMasks::None;          ///< Locale filter (0 = accept all).
    u32 flags = StorageFeatureFlags::None;       ///< Feature flags.
    ProgressCallback progressCallback = nullptr; ///< Optional progress callback.
    interfaces::WorkerPool* pool = nullptr;      ///< Optional worker pool for parallel I/O.

    /// Maximum in-memory cache size in bytes for decoded containers (default 0 = disabled).
    /// When non-zero, decoded container data (e.g. D4 combined meta archives) is cached
    /// in memory to avoid redundant BLTE decodes when reading multiple sub-entries.
    size_t memoryCacheSize = 0;

    /// Optional region whose assets alone are indexed, for a game whose install
    /// ships one manifest set a region. Overwatch's are "rdev" (global), "rcn"
    /// and "rkr", nearly the same files three times over, so one region is a
    /// third of the memory. Matched case-insensitively against the
    /// `windows-<region>` folder; empty, or a region the install lacks, keeps
    /// them all.
    std::string region;

    /// Optional external listfile (e.g. community-listfile.csv).
    /// Format: "FileDataId;path\n" per line.  When provided, roots that lack
    /// human-readable paths (e.g. WoW TVFS) use it to enrich entries.
    /// The caller must keep the underlying data alive for the lifetime of the Storage.
    std::span<const u8> listfile;

    /// Optional output for a human-readable diagnostic on open failure.
    /// On error this is populated with the failing file's path and the
    /// underlying OS error message — useful for diagnosing sharing
    /// violations from third-party tools holding files exclusively.
    std::string* errorOut = nullptr;
};

/// Options for creating a new empty CASC storage.
/// @bind value_object
struct CreateOptions {
    std::string product = "custom";
    std::string version = "1.0.0";
    u32 archiveMaxSize = 0x40000000; ///< 1 GB.
    u32 blteFrameSize = 0x10000;     ///< 64 KB.
    RootFormat rootFormat = RootFormat::Tvfs;
};

/// Options for writing a file into a CASC storage.
/// @bind value_object
struct WriteOptions {
    u32 localeFlags = LocaleMasks::All;
    u32 contentFlags = 0;
    bool compress = true;
};

// ============================================================================
// Batch Read Types
// ============================================================================

/// Request for a single file in a batch read.
struct BatchReadRequest {
    std::string path;                         ///< CASC path (mutually exclusive with fileDataId).
    i32 fileDataId = kInvalidId;              ///< WoW-style FileDataId.
    FileIdHint fileIdHint = FileIdHint::None; ///< Sub-type hint for FileDataId lookups.
    u32 localeFlags = LocaleMasks::None;      ///< Locale filter (0 = accept all).
    u32 openFlags = 0;                        ///< FileOpenFlags.
};

/// Result of a single file in a batch read.
struct BatchReadResult {
    std::vector<u8> data; ///< File data (empty on failure).
    bool success = false; ///< True if the file was read successfully.
    std::string error;    ///< Diagnostic message (empty on success).
};

// ============================================================================
// Online Storage Types
// ============================================================================

/// CDN server endpoint.
struct CdnServer {
    std::string host;       ///< e.g. "level3.blizzard.com"
    std::string path;       ///< e.g. "tpr/wow"
    std::string configPath; ///< e.g. "tpr/configs" (for product configs)
};

/// Options for opening an online CASC storage.
struct OnlineOpenOptions {
    /// Product code (e.g. "wow", "hero", "w3", "d3", "fenris").
    std::string product;

    /// Region for version lookup (e.g. "us", "eu", "kr", "cn", "tw").
    std::string region = "us";

    /// Optional: force a specific build key (hex MD5).
    /// If empty, the latest active version is used.
    std::string buildKey;

    /// HTTP handler — REQUIRED.  Must be thread-safe.
    interfaces::HttpHandler* http = nullptr;

    /// Optional local cache directory.
    /// When set, fetched config/index/encoding/root data is written to disk
    /// and reused on subsequent opens.  Archive data segments are also cached.
    /// When empty, everything lives in memory only.
    std::string cacheDir;

    /// Locale filter (0 = accept all).
    u32 localeMask = LocaleMasks::None;

    /// Feature flags. Defaults to FullLazy — call Storage::prefetch() to
    /// restore eager warm-on-open behaviour.
    u32 flags = StorageFeatureFlags::FullLazy;

    /// Progress callback.
    ProgressCallback progressCallback = nullptr;

    /// Optional worker pool for parallel I/O.
    interfaces::WorkerPool* pool = nullptr;

    /// Per-host concurrency limit for HTTP requests (default 8).
    /// Ignored when HttpCapability::Http2Multiplexing is reported.
    u32 maxConnectionsPerHost = 8;

    /// Maximum in-memory cache size in bytes (default 256 MB).
    size_t memoryCacheSize = 256 * 1024 * 1024;

    // ── Direct-config mode ───────────────────────────────────────────
    // If the user already has versions/cdns/config data (e.g. from Ribbit),
    // they can supply it directly to skip the initial HTTP lookups.

    /// Pre-fetched CDN server list.  Overrides the cdns endpoint query.
    std::vector<CdnServer> cdnServers;

    /// Build config key to use (hex).  Together with cdnServers,
    /// skips the versions endpoint query.
    std::string directBuildConfigKey;

    /// CDN config key to use (hex).  Together with directBuildConfigKey,
    /// skips the versions endpoint query.
    std::string directCdnConfigKey;

    /// Optional external listfile (e.g. community-listfile.csv).
    /// Format: "FileDataId;path\n" per line.  When provided, roots that lack
    /// human-readable paths (e.g. WoW TVFS) use it to enrich entries.
    /// The caller must keep the underlying data alive for the lifetime of the Storage.
    std::span<const u8> listfile;
};

// ============================================================================
// Error Codes
// ============================================================================

namespace CascError {
static constexpr u32 None = 0x00;
static constexpr u32 HttpRequestFailed = 0x10;
static constexpr u32 CdnServerUnavailable = 0x11;
static constexpr u32 RemoteFileNotFound = 0x12;
static constexpr u32 VersionInfoNotFound = 0x13;
static constexpr u32 CdnInfoNotFound = 0x14;
static constexpr u32 NoHttpHandler = 0x15;
static constexpr u32 Cancelled = 0x16; ///< A ProgressCallback returned false.
} // namespace CascError

} // namespace whiteout::storages::casc

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/**
 * @file fixture.h
 * @brief The generator tests' input: one member of each shape the binding
 *        generator handles. Parsed only, never compiled.
 *
 * The golden files in `tools/codegen/tests/golden/` hold what every backend
 * writes for it. A change to an emitter shows up there as a reviewed diff.
 */

#include <whiteout/common_types.h>
#include <whiteout/interfaces.h>
#include <whiteout/vector_types.h>

#include <array>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace whiteout::fixture {

/// A plain choice, read from files: open.
/// @bind
enum class Mode : u32 {
    Off = 0,   ///< Nothing happens.
    Fast = 1,  ///< Quick and loose.
    Exact = 2, ///< Slow and right.
};

/// A word of independent bits.
/// @bind flags
enum class Flags : u32 {
    None = 0,
    Visible = 0x1,
    Looped = 0x2,
    Shadowed = 0x100,
};

/// A small value passed by copy.
/// @bind value_object
struct Range {
    f32 start = 0.0f; ///< First value.
    f32 end = 0.0f;   ///< Last value.
};

/// A small record returned in bulk.
/// @bind record
struct Entry {
    u32 id = 0;       ///< Its number.
    std::string name; ///< Its name.
};

/// A data struct with a field of every kind.
/// @bind
struct Item {
    u32 count = 0;                         ///< A primitive.
    f32 weight = 0.0f;                     ///< A float.
    bool enabled = false;                  ///< A flag.
    std::string name;                      ///< A string.
    Mode mode = Mode::Off;                 ///< An enum.
    Flags flags = Flags::None;             ///< A flags word.
    Range range;                           ///< A nested value.
    Vector3f position;                     ///< A shared math type.
    std::vector<u32> ids;                  ///< A numeric vector.
    std::vector<u8> blob;                  ///< @bind array_with_view -- A byte blob.
    std::vector<Range> ranges;             ///< A vector of structs.
    std::vector<std::vector<u16>> groups;  ///< A vector of vectors.
    std::array<f32, 4> weights{};          ///< A fixed array.
    std::optional<u32> limit;              ///< An optional number.
    std::optional<Range> window;           ///< An optional struct.
    std::vector<std::array<f32, 2>> pairs; ///< A vector of arrays.
    u32 hidden = 0;                        ///< @bind skip -- Never bound.
};

/// A source the host language implements.
/// @bind methods, subclassable, no_default_ctor
class Source {
public:
    virtual ~Source() = default;

    /// @bind -- Reads a named blob, or nothing when it is missing.
    virtual std::optional<std::vector<u8>> read(const std::string& name) = 0;

    /// @bind -- Whether a blob exists.
    virtual bool exists(const std::string& name) const = 0;
};

/// A service: it does work and is passed by handle.
/// @bind methods, no_default_ctor, move_only
class Store {
public:
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    Store(Store&&) noexcept;
    Store& operator=(Store&&) noexcept;
    ~Store();

    /// Opens a store, or nothing when the path cannot be read.
    /// @param path Where it lives.
    /// @param mode How hard to try.
    /// @bind fails=empty
    static std::optional<Store> open(const std::string& path, Mode mode = Mode::Fast);
    /// Opens a store and says why it failed: how `open` gets its reason.
    static std::optional<Store> open(const std::string& path, std::string* error,
                                     Mode mode = Mode::Fast);

    /// Compacts the store: nothing on success, else why not.
    /// @bind fails=message
    std::optional<std::string> compact();

    /// Writes a named blob: a span that is not the first parameter.
    /// @bind fails=false
    bool write(const std::string& name, std::span<const u8> data);
    /// Writes a numbered blob: the second overload of `write`.
    bool write(u32 id, std::span<const u8> data, Flags flags);

    /// Reads a blob, or nothing when it is missing.
    std::optional<std::vector<u8>> read(const std::string& name) const;
    /// Reads a blob and says why it failed: a pointer out-parameter.
    std::optional<std::vector<u8>> read(const std::string& name, std::string* error) const;

    /// Calls `done` with the entry once it is known.
    void lookup(const std::string& name, std::function<void(Entry)> done);

    /// Every entry, as records.
    std::vector<Entry> list() const;

    /// Counts entries, with defaulted parameters.
    u32 count(Flags mask = Flags::None, bool deep = false) const;

    /// Its name.
    std::string name() const;

    /// Finds the first of several ids: a u32 span, an optional return.
    std::optional<u32> findFirst(std::span<const u32> ids, const std::string& name) const;

    /// Sets weights from a float span.
    void setWeights(u32 slot, std::span<const f32> weights);

    /// Keeps a file system for later calls.
    /// @bind retains=fs
    void attach(interfaces::VirtualPathFileSystem* fs);

    /// A pointer return: never bound.
    const Item* peek() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/// A service with a public constructor.
/// @bind methods
class Counter {
public:
    Counter();
    explicit Counter(u32 start);

    /// Adds one and returns the new value.
    u32 next();
    /// Puts it back to `value`.
    void reset(u32 value = 0);
};

} // namespace whiteout::fixture

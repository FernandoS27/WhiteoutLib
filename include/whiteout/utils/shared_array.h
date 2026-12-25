// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <type_traits>
#include <utility>
#include <vector>

namespace whiteout::utils {

template <class T>
class SharedArray;

namespace detail {

/// The elements of one or more arrays. Who holds it last frees it.
template <class T>
struct SharedBlock {
    explicit SharedBlock(std::vector<T> v) : values(std::move(v)) {}

    std::vector<T> values;
    std::atomic<std::uint32_t> owners{1};
    /// Open writers. A block that is being written has one owner, so only that
    /// owner's thread reads or writes this.
    std::uint32_t writers = 0;

    static void letGo(SharedBlock* block) {
        // Release what this owner did with the elements, acquire what the
        // others did before one of them is written or freed.
        if (block != nullptr && block->owners.fetch_sub(1, std::memory_order_acq_rel) == 1 &&
            block->writers == 0) {
            delete block;
        }
    }
};

} // namespace detail

/// Write access to a SharedArray, from `SharedArray::write()`. While it lives a
/// copy of the array is a real copy, so what is written here never shows in a
/// copy, whenever that was taken.
///
/// `writer[i]`, `begin()` and `end()` reach the elements, `writer->` the vector
/// that holds them. A view of the array taken before `write()` may show the
/// elements as they were: read through the writer, or take the view after.
template <class T>
class ArrayWriter {
public:
    using value_type = T;

    ArrayWriter() = default;
    ArrayWriter(ArrayWriter&& other) noexcept
        : block_(std::exchange(other.block_, nullptr)),
          before_(std::exchange(other.before_, nullptr)) {}
    ArrayWriter& operator=(ArrayWriter&& other) noexcept {
        std::swap(block_, other.block_);
        std::swap(before_, other.before_);
        return *this;
    }
    ~ArrayWriter() {
        if (block_ == nullptr) {
            return;
        }
        if (--block_->writers == 0 && block_->owners.load(std::memory_order_acquire) == 0) {
            delete block_; // The array was given other elements meanwhile.
        }
        Block::letGo(before_);
    }

    std::size_t size() const noexcept {
        return block_ == nullptr ? 0 : block_->values.size();
    }
    bool empty() const noexcept {
        return size() == 0;
    }
    T* data() const noexcept {
        return block_ == nullptr ? nullptr : block_->values.data();
    }
    T* begin() const noexcept {
        return data();
    }
    T* end() const noexcept {
        return data() + size();
    }
    T& operator[](std::size_t i) const noexcept {
        return block_->values[i];
    }
    std::vector<T>* operator->() const noexcept {
        return &block_->values;
    }
    std::vector<T>& operator*() const noexcept {
        return block_->values;
    }

private:
    friend class SharedArray<T>;
    using Block = detail::SharedBlock<T>;

    ArrayWriter(Block* block, Block* before) : block_(block), before_(before) {
        ++block_->writers;
    }

    Block* block_ = nullptr;
    /// The shared elements this writer's were copied from, kept so that a view
    /// of them stays readable until it ends.
    Block* before_ = nullptr;
};

/// An array whose copies share the elements until one of them is written.
///
/// It reads like a `const std::vector`. Writing is always spelled out, and makes
/// this array its own elements first when somebody else holds them:
/// @code
///     auto out = array.write();
///     for (T& value : out) value = next();
/// @endcode
/// To replace every element, assign a vector: that copies nothing.
///
/// Copies may be read and dropped on any thread. One array object is as safe as
/// a vector: many readers, or one writer.
template <class T>
class SharedArray {
public:
    using value_type = T;
    using const_iterator = const T*;
    using iterator = const T*;

    SharedArray() = default;
    SharedArray(std::vector<T> values) // NOLINT(google-explicit-constructor)
        : block_(values.empty() ? nullptr : new Block(std::move(values))) {}
    SharedArray(std::initializer_list<T> values) : SharedArray(std::vector<T>(values)) {}

    SharedArray(const SharedArray& other) : block_(other.block_) {
        if (block_ == nullptr) {
            return;
        }
        if (block_->writers != 0) {
            block_ = new Block(block_->values);
        } else {
            block_->owners.fetch_add(1, std::memory_order_relaxed);
        }
    }
    SharedArray(SharedArray&& other) noexcept : block_(std::exchange(other.block_, nullptr)) {}
    SharedArray& operator=(const SharedArray& other) {
        SharedArray copy(other);
        std::swap(block_, copy.block_);
        return *this;
    }
    SharedArray& operator=(SharedArray&& other) noexcept {
        SharedArray taken(std::move(other));
        std::swap(block_, taken.block_);
        return *this;
    }
    ~SharedArray() {
        Block::letGo(block_);
    }

    // --- reading ---

    std::size_t size() const noexcept {
        return block_ == nullptr ? 0 : block_->values.size();
    }
    bool empty() const noexcept {
        return size() == 0;
    }
    const T* data() const noexcept {
        return block_ == nullptr ? nullptr : block_->values.data();
    }
    const T* begin() const noexcept {
        return data();
    }
    const T* end() const noexcept {
        return data() + size();
    }
    const T& operator[](std::size_t i) const noexcept {
        return block_->values[i];
    }
    const T& front() const noexcept {
        return block_->values.front();
    }
    const T& back() const noexcept {
        return block_->values.back();
    }
    const std::vector<T>& vector() const noexcept {
        static const std::vector<T> none;
        return block_ == nullptr ? none : block_->values;
    }
    operator const std::vector<T>&() const noexcept { // NOLINT(google-explicit-constructor)
        return vector();
    }

    /// Whether both are the same memory, and so equal without a look at the
    /// elements. Two empty arrays are.
    bool shares(const SharedArray& other) const noexcept {
        return block_ == other.block_ || (empty() && other.empty());
    }
    /// The same for every array that shares these elements, null for none: what
    /// a count of the memory in use tells them apart by.
    const void* identity() const noexcept {
        return block_;
    }
    /// The memory the elements take.
    std::size_t bytes() const noexcept {
        return block_ == nullptr ? 0 : sizeof(Block) + block_->values.capacity() * sizeof(T);
    }

    friend bool operator==(const SharedArray& a, const SharedArray& b) {
        return a.shares(b) || a.vector() == b.vector();
    }

    // --- writing ---

    ArrayWriter<T> write() {
        if (block_ == nullptr) {
            block_ = new Block({});
        } else if (block_->writers == 0) {
            if (block_->owners.load(std::memory_order_acquire) != 1) {
                // This array's share of the old elements passes to the writer.
                Block* before = std::exchange(block_, new Block(block_->values));
                return ArrayWriter<T>(block_, before);
            }
#ifdef WHITEOUT_CHECK_SHARED_ARRAYS
            moveElsewhere();
#endif
        }
        return ArrayWriter<T>(block_, nullptr);
    }

    /// One element written, for the places that write one at a time.
    void set(std::size_t i, T value) {
        if (block_->owners.load(std::memory_order_acquire) == 1) {
            block_->values[i] = std::move(value);
        } else {
            write()[i] = std::move(value);
        }
    }

    // As a vector's.
    void clear() noexcept {
        Block::letGo(std::exchange(block_, nullptr));
    }
    void reserve(std::size_t count) {
        write()->reserve(count);
    }
    void resize(std::size_t count, T value = T{}) {
        if (count != size()) {
            write()->resize(count, value);
        }
    }
    void assign(std::size_t count, T value) {
        *this = std::vector<T>(count, value);
    }
    template <class It>
        requires(!std::is_arithmetic_v<It>)
    void assign(It first, It last) {
        *this = std::vector<T>(first, last);
    }
    void push_back(T value) {
        write()->push_back(std::move(value));
    }
    template <class It>
    void append(It first, It last) {
        const auto out = write();
        out->insert(out->end(), first, last);
    }

private:
    using Block = detail::SharedBlock<T>;

#ifdef WHITEOUT_CHECK_SHARED_ARRAYS
    /// Every write moves the elements, as it does when they are shared, and what
    /// they leave is spoilt: a view from before the write then shows itself.
    void moveElsewhere() {
        std::vector<T> moved(block_->values);
        std::swap(moved, block_->values);
        if constexpr (std::is_trivially_copyable_v<T>) {
            std::memset(static_cast<void*>(moved.data()), 0xCD, moved.size() * sizeof(T));
        }
    }
#endif

    Block* block_ = nullptr;
};

} // namespace whiteout::utils

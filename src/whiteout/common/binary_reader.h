// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <istream>
#include <memory>
#include <string>
#include <vector>
#include <whiteout/common_types.h>
#include "concepts.h"

namespace whiteout {
namespace common {

class BinaryReader {
public:
    BinaryReader(std::istream& inputStream) : file(inputStream) {
        measure();
    }

    explicit BinaryReader(std::streambuf& buf)
        : ownedStream_(std::make_unique<std::istream>(&buf)), file(*ownedStream_) {
        measure();
    }

    ~BinaryReader() {
        // Do not close the stream, as it is managed externally
    }

    template <BinaryBlob T>
    T read() {
        T value{}; // a short read must not hand back stack contents
        file.read(reinterpret_cast<char*>(&value), sizeof(T));
        return value;
    }

    /// @p count elements, or as many as the file still holds: a damaged count
    /// must not decide how much memory is taken. A short read fails the stream,
    /// as every other one does.
    template <TrivialContiguousRange C>
    C read(std::size_t count) {
        const std::size_t held = std::min(count, bytesLeft() / sizeof(typename C::value_type));
        C container(held); // works for std::vector
        file.read(reinterpret_cast<char*>(std::data(container)),
                  held * sizeof(typename C::value_type));
        if (held < count)
            file.setstate(std::ios::failbit);
        return container;
    }

    template <typename T, std::size_t N>
    std::array<T, N> readArray() {
        std::array<T, N> arr;
        file.read(reinterpret_cast<char*>(arr.data()), sizeof(arr));
        return arr;
    }

    void readBytes(char* buffer, u32 count) {
        file.read(buffer, count);
    }

    // Read string with fixed size, or what the file still holds of it
    std::string readString(std::size_t size, bool trimNulls = true) {
        const std::size_t held = std::min(size, bytesLeft());
        std::string str(held, '\0');
        file.read(str.data(), held);
        if (held < size)
            file.setstate(std::ios::failbit);
        if (trimNulls) {
            auto nullPos = str.find('\0');
            if (nullPos != std::string::npos)
                str.resize(nullPos);
        }
        return str;
    }

    std::string readZString() {
        std::string result;
        char c;
        while (file.get(c) && c != '\0') {
            result += c;
        }
        return result;
    }

    // Get current position
    u32 getPosition() const {
        return static_cast<u32>(file.tellg());
    }

    // Set position
    void setPosition(u32 pos) {
        file.seekg(pos, std::ios::beg);
    }

    // Skip bytes, to the end of the file at most
    void skip(u64 count) {
        file.seekg(static_cast<std::streamoff>(std::min<u64>(count, bytesLeft())), std::ios::cur);
    }

    // True once a read has run past the end (or otherwise failed). A failed
    // istream serves every later read as a no-op and reports tellg() == -1, so
    // a caller measuring its own progress from getPosition() sees no progress
    // at all -- which is how a chunk walk that overshoots turns into a spin
    // rather than an error. Ask this instead of inferring it from positions.
    bool failed() const {
        return file.fail() || file.tellg() < 0;
    }

    // Check if we have remaining data. A failed stream has none: tellg() is
    // then -1, and comparing that against the size would say "more to read"
    // forever.
    bool hasRemaining() {
        const std::streampos at = file.tellg();
        return at >= 0 && static_cast<u64>(at) < fileSize;
    }

    // Get remaining bytes
    u32 getRemainingBytes() {
        return static_cast<u32>(std::min<std::size_t>(bytesLeft(), ~0u));
    }

    // Check if stream is valid
    bool isValid() const {
        return file.good();
    }

private:
    void measure() {
        file.seekg(0, std::ios::end);
        const std::streampos end = file.tellg();
        fileSize = end < 0 ? 0 : static_cast<u64>(end);
        file.seekg(0, std::ios::beg);
    }

    std::size_t bytesLeft() const {
        const std::streampos at = file.tellg();
        if (at < 0 || static_cast<u64>(at) >= fileSize)
            return 0;
        return static_cast<std::size_t>(fileSize - static_cast<u64>(at));
    }

    std::unique_ptr<std::istream> ownedStream_;
    std::istream& file;
    u64 fileSize = 0;
};

} // namespace common
} // namespace whiteout

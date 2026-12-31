// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

// Internal helper: force a file, or the names in a directory, to the disk. Paths
// are UTF-8. Both return false if that failed.
//
// This header is INTERNAL — never include it from public (include/) headers.

#pragma once

#include "unicode_path.h" // Also brings in <windows.h>.

#include <string>

#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace whiteout::common {

#ifdef _WIN32

/// Flush a file that has been written and closed.
inline bool flush_file(const std::string& utf8Path) {
    // FlushFileBuffers() needs a handle with write access.
    // https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-createfilew
    HANDLE const file = ::CreateFileW(utf8_to_wide(utf8Path).c_str(), GENERIC_WRITE,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    // https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-flushfilebuffers
    bool const flushed = ::FlushFileBuffers(file) != 0;
    // https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-closehandle
    ::CloseHandle(file);
    return flushed;
}

/// Does nothing on Windows.
inline bool flush_directory(const std::string&) {
    return true;
}

#else // !_WIN32

namespace detail {

/// @p ignored is an fsync() error to take for success, or 0.
inline bool flush_path(const std::string& path, int flags, int ignored) {
    // https://man7.org/linux/man-pages/man2/open.2.html
    int const fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | flags);
    if (fd < 0) {
        return false;
    }
    // https://man7.org/linux/man-pages/man2/fsync.2.html
    bool const flushed = ::fsync(fd) == 0 || errno == ignored;
    // https://man7.org/linux/man-pages/man2/close.2.html
    ::close(fd);
    return flushed;
}

} // namespace detail

/// Flush a file that has been written and closed.
inline bool flush_file(const std::string& utf8Path) {
    return detail::flush_path(utf8Path, 0, 0);
}

/// Flush the names in a directory. fsync() answers EINVAL where it cannot do
/// that, which counts as success.
inline bool flush_directory(const std::string& utf8Path) {
    return detail::flush_path(utf8Path, O_DIRECTORY, EINVAL);
}

#endif // _WIN32

} // namespace whiteout::common

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/models/ow/guid.h>

namespace whiteout::models::ow {

namespace {

constexpr std::string_view kManifestRoot = "contentmanifestfiles\\windows-";
constexpr size_t kGuidDigits = 16;

void appendGuid(std::string& out, Guid guid) {
    for (int shift = 60; shift >= 0; shift -= 4) {
        out += "0123456789abcdef"[(guid >> shift) & 0xF];
    }
}

} // namespace

std::string assetPath(Guid guid, std::string_view region) {
    std::string path(kManifestRoot);
    path += region;
    path += '\\';
    appendGuid(path, guid);
    return path;
}

std::string textPath(Guid guid, std::string_view locale, std::string_view region) {
    std::string path(kManifestRoot);
    path += region;
    path += '\\';
    path += locale;
    path += "\\text\\";
    appendGuid(path, guid);
    return path;
}

Guid guidOfPath(std::string_view path) {
    if (const size_t slash = path.find_last_of("\\/"); slash != std::string_view::npos) {
        path.remove_prefix(slash + 1);
    }
    path = path.substr(0, path.find('.'));
    if (path.size() != kGuidDigits) {
        return 0;
    }
    Guid guid = 0;
    for (const char c : path) {
        const char lower = static_cast<char>(c | 0x20);
        if (c >= '0' && c <= '9') {
            guid = (guid << 4) | static_cast<u64>(c - '0');
        } else if (lower >= 'a' && lower <= 'f') {
            guid = (guid << 4) | static_cast<u64>(lower - 'a' + 10);
        } else {
            return 0;
        }
    }
    return guid;
}

} // namespace whiteout::models::ow

// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

/// @file xml_reader.h
/// @brief A small pull reader for the XML a 3MF package holds: elements,
///        attributes, text, namespaces. Internal header.
///
/// Non-validating and bounded: no DTD is read (a DOCTYPE is skipped), only the
/// five predefined entities and character references expand, nesting stops at
/// 256 levels. Names and namespaces are resolved, so a reader matches on the
/// namespace URI whatever prefix a writer chose.

#pragma once

#include <deque>
#include <string>
#include <string_view>
#include <vector>

#include <whiteout/common_types.h>

namespace whiteout {
namespace xml {

struct Attribute {
    /// The namespace URI; empty for an unprefixed attribute.
    std::string_view ns;
    std::string_view local;
    std::string_view value; ///< Entities expanded.
};

struct Element {
    std::string_view ns; ///< The namespace URI; empty when none is in scope.
    std::string_view local;
    std::vector<Attribute> attributes;

    /// The value of the attribute @p local in namespace @p ns, or nullptr.
    const std::string_view* find(std::string_view local, std::string_view ns = {}) const;
};

class Reader {
public:
    enum class Event : u8 { Start, End, Text, Eof, Error };

    explicit Reader(std::string_view text);

    /// The next event. A self-closing element is a Start followed by an End.
    Event next();

    /// The element a Start or End reports.
    const Element& element() const {
        return element_;
    }
    /// The text a Text event reports, entities expanded; whitespace-only text
    /// is not reported.
    std::string_view text() const {
        return textValue_;
    }
    const std::string& error() const {
        return error_;
    }
    /// How many elements are open, the one a Start reports included.
    u32 depth() const {
        return static_cast<u32>(open_.size());
    }

    /// Skips to the End of the element whose Start was just read.
    bool skipElement();

private:
    struct Scope {
        std::string_view prefix;
        const std::string* uri = nullptr;
    };
    struct Open {
        std::string_view qname;
        std::size_t scopes = 0;
    };

    Event fail(std::string message);
    bool expand(std::string_view raw, std::string& out);
    std::string_view resolve(std::string_view prefix, bool attribute) const;
    std::string_view keep(std::string_view raw);

    std::string_view text_;
    std::size_t at_ = 0;
    Element element_;
    std::string_view textValue_;
    std::string error_;
    std::vector<Open> open_;
    std::vector<Scope> scopes_;
    std::deque<std::string> uris_;
    std::deque<std::string> scratch_;
    std::size_t scratchUsed_ = 0;
    bool pendingEnd_ = false;
    bool failed_ = false;
};

} // namespace xml
} // namespace whiteout

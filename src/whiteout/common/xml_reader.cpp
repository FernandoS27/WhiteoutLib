// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "xml_reader.h"

#include <algorithm>

namespace whiteout {
namespace xml {

namespace {

constexpr u32 kMaxDepth = 256;
constexpr std::string_view kXmlNamespace = "http://www.w3.org/XML/1998/namespace";

bool IsSpace(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool IsNameChar(char c) {
    return !IsSpace(c) && c != '=' && c != '>' && c != '/' && c != '<' && c != '"' &&
           c != '\'' && c != '\0';
}

void AppendUtf8(std::string& out, u32 cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

std::pair<std::string_view, std::string_view> Split(std::string_view qname) {
    const std::size_t colon = qname.find(':');
    if (colon == std::string_view::npos) {
        return {{}, qname};
    }
    return {qname.substr(0, colon), qname.substr(colon + 1)};
}

} // namespace

const std::string_view* Element::find(std::string_view name, std::string_view space) const {
    for (const Attribute& attribute : attributes) {
        if (attribute.local == name && attribute.ns == space) {
            return &attribute.value;
        }
    }
    return nullptr;
}

Reader::Reader(std::string_view text) : text_(text) {
    if (text_.size() >= 3 && static_cast<unsigned char>(text_[0]) == 0xEF &&
        static_cast<unsigned char>(text_[1]) == 0xBB && static_cast<unsigned char>(text_[2]) == 0xBF) {
        at_ = 3;
    }
}

Reader::Event Reader::fail(std::string message) {
    failed_ = true;
    error_ = std::move(message);
    return Event::Error;
}

std::string_view Reader::keep(std::string_view raw) {
    if (scratchUsed_ == scratch_.size()) {
        scratch_.emplace_back();
    }
    std::string& slot = scratch_[scratchUsed_++];
    slot.clear();
    if (!expand(raw, slot)) {
        return {};
    }
    return slot;
}

bool Reader::expand(std::string_view raw, std::string& out) {
    for (std::size_t i = 0; i < raw.size(); ++i) {
        if (raw[i] != '&') {
            out.push_back(raw[i]);
            continue;
        }
        const std::size_t semi = raw.find(';', i);
        if (semi == std::string_view::npos || semi - i > 12) {
            return false;
        }
        const std::string_view name = raw.substr(i + 1, semi - i - 1);
        if (name == "lt") {
            out.push_back('<');
        } else if (name == "gt") {
            out.push_back('>');
        } else if (name == "amp") {
            out.push_back('&');
        } else if (name == "quot") {
            out.push_back('"');
        } else if (name == "apos") {
            out.push_back('\'');
        } else if (name.size() > 1 && name[0] == '#') {
            u32 cp = 0;
            const bool hex = name[1] == 'x' || name[1] == 'X';
            const std::string_view digits = name.substr(hex ? 2 : 1);
            if (digits.empty()) {
                return false;
            }
            for (const char c : digits) {
                u32 d = 0;
                if (c >= '0' && c <= '9') {
                    d = static_cast<u32>(c - '0');
                } else if (hex && c >= 'a' && c <= 'f') {
                    d = static_cast<u32>(c - 'a' + 10);
                } else if (hex && c >= 'A' && c <= 'F') {
                    d = static_cast<u32>(c - 'A' + 10);
                } else {
                    return false;
                }
                cp = cp * (hex ? 16u : 10u) + d;
                if (cp > 0x10FFFF) {
                    return false;
                }
            }
            AppendUtf8(out, cp);
        } else {
            return false;
        }
        i = semi;
    }
    return true;
}

std::string_view Reader::resolve(std::string_view prefix, bool attribute) const {
    if (prefix == "xml") {
        return kXmlNamespace;
    }
    if (prefix.empty() && attribute) {
        return {};
    }
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        if (it->prefix == prefix) {
            return *it->uri;
        }
    }
    return {};
}

bool Reader::skipElement() {
    const u32 target = depth();
    if (pendingEnd_) {
        return next() == Event::End;
    }
    for (;;) {
        const Event event = next();
        if (event == Event::Error || event == Event::Eof) {
            return false;
        }
        if (event == Event::End && depth() + 1 == target) {
            return true;
        }
    }
}

Reader::Event Reader::next() {
    if (failed_) {
        return Event::Error;
    }
    scratchUsed_ = 0;
    if (pendingEnd_) {
        // The End of a self-closing element: the Start left its name in place.
        pendingEnd_ = false;
        const Open closing = open_.back();
        open_.pop_back();
        scopes_.resize(closing.scopes);
        return Event::End;
    }
    for (;;) {
        if (at_ >= text_.size()) {
            if (!open_.empty()) {
                return fail("the document ends inside <" + std::string(open_.back().qname) + ">");
            }
            return Event::Eof;
        }
        if (text_[at_] != '<') {
            const std::size_t end = std::min(text_.find('<', at_), text_.size());
            const std::string_view raw = text_.substr(at_, end - at_);
            at_ = end;
            if (std::all_of(raw.begin(), raw.end(), IsSpace)) {
                continue;
            }
            textValue_ = keep(raw);
            if (textValue_.data() == nullptr && !raw.empty()) {
                return fail("a malformed entity in text");
            }
            return Event::Text;
        }
        const std::string_view rest = text_.substr(at_);
        if (rest.starts_with("<?")) {
            const std::size_t end = text_.find("?>", at_ + 2);
            if (end == std::string_view::npos) {
                return fail("an unterminated processing instruction");
            }
            at_ = end + 2;
            continue;
        }
        if (rest.starts_with("<!--")) {
            const std::size_t end = text_.find("-->", at_ + 4);
            if (end == std::string_view::npos) {
                return fail("an unterminated comment");
            }
            at_ = end + 3;
            continue;
        }
        if (rest.starts_with("<![CDATA[")) {
            const std::size_t end = text_.find("]]>", at_ + 9);
            if (end == std::string_view::npos) {
                return fail("an unterminated CDATA section");
            }
            textValue_ = text_.substr(at_ + 9, end - at_ - 9);
            at_ = end + 3;
            return Event::Text;
        }
        if (rest.starts_with("<!")) {
            // A DOCTYPE: skipped whole, its internal subset unread.
            u32 brackets = 0;
            std::size_t i = at_ + 2;
            for (; i < text_.size(); ++i) {
                if (text_[i] == '[') {
                    ++brackets;
                } else if (text_[i] == ']' && brackets > 0) {
                    --brackets;
                } else if (text_[i] == '>' && brackets == 0) {
                    break;
                }
            }
            if (i >= text_.size()) {
                return fail("an unterminated declaration");
            }
            at_ = i + 1;
            continue;
        }
        if (rest.starts_with("</")) {
            std::size_t i = at_ + 2;
            const std::size_t start = i;
            while (i < text_.size() && IsNameChar(text_[i])) {
                ++i;
            }
            const std::string_view qname = text_.substr(start, i - start);
            while (i < text_.size() && IsSpace(text_[i])) {
                ++i;
            }
            if (i >= text_.size() || text_[i] != '>') {
                return fail("a malformed end tag");
            }
            at_ = i + 1;
            if (open_.empty() || open_.back().qname != qname) {
                return fail("</" + std::string(qname) + "> closes no open element of that name");
            }
            const auto [prefix, local] = Split(qname);
            element_.ns = resolve(prefix, false);
            element_.local = local;
            element_.attributes.clear();
            const Open closing = open_.back();
            open_.pop_back();
            scopes_.resize(closing.scopes);
            return Event::End;
        }

        // A start tag.
        std::size_t i = at_ + 1;
        const std::size_t start = i;
        while (i < text_.size() && IsNameChar(text_[i])) {
            ++i;
        }
        const std::string_view qname = text_.substr(start, i - start);
        if (qname.empty()) {
            return fail("a '<' that starts no tag");
        }
        if (open_.size() >= kMaxDepth) {
            return fail("elements nest deeper than 256 levels");
        }
        struct RawAttribute {
            std::string_view qname;
            std::string_view raw;
        };
        thread_local std::vector<RawAttribute> raws;
        raws.clear();
        bool selfClosing = false;
        for (;;) {
            while (i < text_.size() && IsSpace(text_[i])) {
                ++i;
            }
            if (i >= text_.size()) {
                return fail("the document ends inside <" + std::string(qname));
            }
            if (text_[i] == '>') {
                ++i;
                break;
            }
            if (text_[i] == '/') {
                if (i + 1 >= text_.size() || text_[i + 1] != '>') {
                    return fail("a stray '/' in <" + std::string(qname));
                }
                selfClosing = true;
                i += 2;
                break;
            }
            const std::size_t nameStart = i;
            while (i < text_.size() && IsNameChar(text_[i])) {
                ++i;
            }
            const std::string_view name = text_.substr(nameStart, i - nameStart);
            while (i < text_.size() && IsSpace(text_[i])) {
                ++i;
            }
            if (name.empty() || i >= text_.size() || text_[i] != '=') {
                return fail("a malformed attribute in <" + std::string(qname));
            }
            ++i;
            while (i < text_.size() && IsSpace(text_[i])) {
                ++i;
            }
            if (i >= text_.size() || (text_[i] != '"' && text_[i] != '\'')) {
                return fail("an unquoted attribute value in <" + std::string(qname));
            }
            const char quote = text_[i++];
            const std::size_t valueEnd = text_.find(quote, i);
            if (valueEnd == std::string_view::npos) {
                return fail("an unterminated attribute value in <" + std::string(qname));
            }
            raws.push_back({name, text_.substr(i, valueEnd - i)});
            i = valueEnd + 1;
        }
        at_ = i;

        Open open;
        open.qname = qname;
        open.scopes = scopes_.size();
        for (const RawAttribute& raw : raws) {
            const auto [prefix, local] = Split(raw.qname);
            const bool declares = (prefix.empty() && local == "xmlns") || prefix == "xmlns";
            if (!declares) {
                continue;
            }
            std::string uri;
            if (!expand(raw.raw, uri)) {
                return fail("a malformed entity in a namespace declaration");
            }
            auto known = std::find(uris_.begin(), uris_.end(), uri);
            if (known == uris_.end()) {
                uris_.push_back(std::move(uri));
                known = uris_.end() - 1;
            }
            scopes_.push_back({prefix.empty() ? std::string_view{} : local, &*known});
        }
        open_.push_back(open);

        const auto [prefix, local] = Split(qname);
        element_.ns = resolve(prefix, false);
        element_.local = local;
        element_.attributes.clear();
        for (const RawAttribute& raw : raws) {
            const auto [attrPrefix, attrLocal] = Split(raw.qname);
            if ((attrPrefix.empty() && attrLocal == "xmlns") || attrPrefix == "xmlns") {
                continue;
            }
            Attribute attribute;
            attribute.ns = resolve(attrPrefix, true);
            attribute.local = attrLocal;
            if (raw.raw.find('&') == std::string_view::npos) {
                attribute.value = raw.raw;
            } else {
                attribute.value = keep(raw.raw);
                if (attribute.value.data() == nullptr) {
                    return fail("a malformed entity in <" + std::string(qname));
                }
            }
            element_.attributes.push_back(attribute);
        }
        pendingEnd_ = selfClosing;
        return Event::Start;
    }
}

} // namespace xml
} // namespace whiteout

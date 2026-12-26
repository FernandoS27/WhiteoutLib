// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "view_util.h"

#include <whiteout/sno/d4/interface.h>

#include <algorithm>

namespace whiteout::sno::d4 {

using views::Obj;

std::vector<StringEntry> readStringList(const SnoFile& file) {
    views::Issues issues(nullptr);
    std::vector<StringEntry> out;
    Obj root = views::rootOf(&file, "StringListDefinition", issues);
    if (!root.valid())
        return out;
    for (const SnoValue& v : root.list("arStrings"))
        out.push_back({views::textOf(v.field("szLabel")), views::textOf(v.field("szText"))});
    return out;
}

static std::string_view trimmed(std::string_view s) {
    const size_t first = s.find_first_not_of(" \t\r\n");
    return first == s.npos ? std::string_view{} : s.substr(first, s.find_last_not_of(" \t\r\n") - first + 1);
}

std::string plainText(std::string_view text, size_t form) {
    std::string out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '|' && i + 1 < text.size() && text[i + 1] >= '0' && text[i + 1] <= '9') {
            const size_t end = std::min(text.find(';', i), text.size());
            std::string_view rest = text.substr(i + 2, end - (i + 2));
            for (size_t n = 0; n < form && rest.find(':') != rest.npos; ++n)
                rest.remove_prefix(rest.find(':') + 1);
            out += plainText(trimmed(rest.substr(0, rest.find(':'))));
            i = end;
            continue;
        }
        const char close = text[i] == '[' ? ']' : text[i] == '{' ? '}' : '\0';
        if (close) {
            // A mark is one word: a bracket the text itself uses is kept.
            const size_t end = text.find(close, i);
            if (end != std::string_view::npos && text.substr(i, end - i).find(' ') == std::string_view::npos) {
                i = end;
                continue;
            }
        }
        out.push_back(text[i]);
    }
    return std::string(trimmed(out));
}

std::vector<TextureFrame> readTextureFrames(const SnoFile& file) {
    views::Issues issues(nullptr);
    std::vector<TextureFrame> out;
    Obj root = views::rootOf(&file, "TextureDefinition", issues);
    if (!root.valid())
        return out;
    for (const SnoValue& v : root.list("ptFrame")) {
        Obj f(&v, "TexFrame", issues);
        TextureFrame frame;
        frame.handle = f.u("hImageHandle");
        frame.u0 = f.f("flU0");
        frame.v0 = f.f("flV0");
        frame.u1 = f.f("flU1");
        frame.v1 = f.f("flV1");
        frame.trimU0 = f.f("flTrimU0");
        frame.trimV0 = f.f("flTrimV0");
        frame.trimU1 = f.f("flTrimU1");
        frame.trimV1 = f.f("flTrimV1");
        out.push_back(frame);
    }
    return out;
}

} // namespace whiteout::sno::d4

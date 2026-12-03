// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/threemf/writer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <whiteout/zip.h>

#include "../../common/text.h"

namespace whiteout {
namespace models {
namespace threemf {

namespace {

constexpr const char* kModelPart = "/3D/3dmodel.model";

void Escape(std::string& out, std::string_view value) {
    for (const char c : value) {
        switch (c) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&apos;";
            break;
        case '\n':
            out += "&#10;";
            break;
        case '\r':
            out += "&#13;";
            break;
        case '\t':
            out += "&#9;";
            break;
        default:
            // Control characters XML 1.0 cannot hold at all.
            if (static_cast<unsigned char>(c) >= 0x20) {
                out.push_back(c);
            }
            break;
        }
    }
}

void Attr(std::string& out, const char* name, std::string_view value) {
    out += ' ';
    out += name;
    out += "=\"";
    Escape(out, value);
    out += '"';
}

void AttrU32(std::string& out, const char* name, u32 value) {
    out += ' ';
    out += name;
    out += "=\"";
    out += std::to_string(value);
    out += '"';
}

void AttrF32(std::string& out, const char* name, f32 value) {
    out += ' ';
    out += name;
    out += "=\"";
    text::AppendShortestF32(out, value);
    out += '"';
}

void AttrFixed(std::string& out, const char* name, f64 value, u32 decimals) {
    out += ' ';
    out += name;
    out += "=\"";
    AppendFixed(out, value, decimals);
    out += '"';
}

std::string TransformText(const Transform& transform) {
    std::string out;
    for (u32 i = 0; i < 12; ++i) {
        if (i != 0) {
            out += ' ';
        }
        text::AppendShortestF32(out, transform.m[i]);
    }
    return out;
}

const char* TileName(TileStyle style) {
    switch (style) {
    case TileStyle::Wrap:
        return "wrap";
    case TileStyle::Mirror:
        return "mirror";
    case TileStyle::Clamp:
        return "clamp";
    case TileStyle::None:
        return "none";
    }
    return "wrap";
}

const char* FilterName(TextureFilter filter) {
    switch (filter) {
    case TextureFilter::Auto:
        return "auto";
    case TextureFilter::Linear:
        return "linear";
    case TextureFilter::Nearest:
        return "nearest";
    }
    return "auto";
}

std::string_view Bare(std::string_view path) {
    return !path.empty() && path.front() == '/' ? path.substr(1) : path;
}

std::string_view Extension(std::string_view path) {
    const std::size_t dot = path.rfind('.');
    const std::size_t slash = path.rfind('/');
    if (dot == std::string_view::npos || (slash != std::string_view::npos && dot < slash)) {
        return {};
    }
    return path.substr(dot + 1);
}

std::string Lowered(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

} // namespace

void AppendFixed(std::string& out, f64 value, u32 decimals) {
    decimals = std::min(decimals, 9u);
    u64 unit = 1;
    for (u32 i = 0; i < decimals; ++i) {
        unit *= 10;
    }
    const f64 scaled = std::round(value * static_cast<f64>(unit));
    if (!std::isfinite(scaled) || std::fabs(scaled) >= 9.0e15) {
        if (!std::isfinite(value)) {
            out += '0';
        } else {
            text::AppendF64(out, value);
        }
        return;
    }
    i64 n = static_cast<i64>(scaled);
    if (n == 0) {
        out += '0';
        return;
    }
    if (n < 0) {
        out += '-';
        n = -n;
    }
    const u64 magnitude = static_cast<u64>(n);
    out += std::to_string(magnitude / unit);
    u64 fraction = magnitude % unit;
    if (fraction == 0) {
        return;
    }
    char digits[16];
    for (u32 i = decimals; i-- > 0;) {
        digits[i] = static_cast<char>('0' + fraction % 10);
        fraction /= 10;
    }
    u32 length = decimals;
    while (length > 0 && digits[length - 1] == '0') {
        --length;
    }
    out += '.';
    out.append(digits, length);
}

std::string Writer::ModelToText(const ModelPart& model, const WriteOptions& options) {
    const bool materials = !model.colorGroups.empty() || !model.textures.empty() ||
                           !model.textureGroups.empty() || !model.metallicDisplays.empty();
    std::string out;
    out.reserve(1024);
    out += "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
    out += "<model";
    Attr(out, "unit", UnitName(model.unit));
    Attr(out, "xml:lang", model.language.empty() ? "en-US" : model.language);
    Attr(out, "xmlns", kCoreNamespace);
    if (materials) {
        Attr(out, "xmlns:m", kMaterialNamespace);
    }
    out += ">\n";
    for (const Metadata& entry : model.metadata) {
        out += " <metadata";
        Attr(out, "name", entry.name);
        out += '>';
        Escape(out, entry.value);
        out += "</metadata>\n";
    }

    out += " <resources>\n";
    for (const BaseMaterials& group : model.baseMaterials) {
        out += "  <basematerials";
        AttrU32(out, "id", group.id);
        out += ">\n";
        for (const Base& base : group.bases) {
            out += "   <base";
            Attr(out, "name", base.name);
            Attr(out, "displaycolor", FormatColor(base.display));
            out += "/>\n";
        }
        out += "  </basematerials>\n";
    }
    for (const Texture2D& texture : model.textures) {
        out += "  <m:texture2d";
        AttrU32(out, "id", texture.id);
        Attr(out, "path", texture.path);
        Attr(out, "contenttype", texture.contentType);
        if (texture.tileU != TileStyle::Wrap) {
            Attr(out, "tilestyleu", TileName(texture.tileU));
        }
        if (texture.tileV != TileStyle::Wrap) {
            Attr(out, "tilestylev", TileName(texture.tileV));
        }
        if (texture.filter != TextureFilter::Auto) {
            Attr(out, "filter", FilterName(texture.filter));
        }
        out += "/>\n";
    }
    for (const MetallicTextureDisplay& display : model.metallicDisplays) {
        out += "  <m:pbmetallictexturedisplayproperties";
        AttrU32(out, "id", display.id);
        Attr(out, "name", display.name);
        if (display.metallicTexture != kNone) {
            AttrU32(out, "metallictextureid", display.metallicTexture);
        }
        if (display.roughnessTexture != kNone) {
            AttrU32(out, "roughnesstextureid", display.roughnessTexture);
        }
        AttrF32(out, "metallicfactor", display.metallicFactor);
        AttrF32(out, "roughnessfactor", display.roughnessFactor);
        out += "/>\n";
    }
    for (const ColorGroup& group : model.colorGroups) {
        out += "  <m:colorgroup";
        AttrU32(out, "id", group.id);
        out += ">\n";
        for (const Color& color : group.colors) {
            out += "   <m:color";
            Attr(out, "color", FormatColor(color));
            out += "/>\n";
        }
        out += "  </m:colorgroup>\n";
    }
    for (const Texture2DGroup& group : model.textureGroups) {
        out += "  <m:texture2dgroup";
        AttrU32(out, "id", group.id);
        AttrU32(out, "texid", group.texture);
        if (group.displayProperties != kNone) {
            AttrU32(out, "displaypropertiesid", group.displayProperties);
        }
        out += ">\n";
        for (const Vector2f& uv : group.coords) {
            out += "   <m:tex2coord";
            AttrFixed(out, "u", uv.x, options.uvDecimals);
            AttrFixed(out, "v", uv.y, options.uvDecimals);
            out += "/>\n";
        }
        out += "  </m:texture2dgroup>\n";
    }
    for (const Object& object : model.objects) {
        out += "  <object";
        AttrU32(out, "id", object.id);
        Attr(out, "type", ObjectTypeName(object.type));
        if (!object.name.empty()) {
            Attr(out, "name", object.name);
        }
        if (!object.partNumber.empty()) {
            Attr(out, "partnumber", object.partNumber);
        }
        if (object.pid != kNone) {
            AttrU32(out, "pid", object.pid);
            AttrU32(out, "pindex", object.pindex == kNone ? 0 : object.pindex);
        }
        out += ">\n";
        if (object.mesh.has_value()) {
            const Mesh& mesh = *object.mesh;
            out.reserve(out.size() + mesh.vertices.size() * 56 + mesh.triangles.size() * 64);
            out += "   <mesh>\n    <vertices>\n";
            for (const Vector3f& v : mesh.vertices) {
                out += "     <vertex";
                AttrFixed(out, "x", v.x, options.coordinateDecimals);
                AttrFixed(out, "y", v.y, options.coordinateDecimals);
                AttrFixed(out, "z", v.z, options.coordinateDecimals);
                out += "/>\n";
            }
            out += "    </vertices>\n    <triangles>\n";
            for (const Triangle& t : mesh.triangles) {
                out += "     <triangle";
                AttrU32(out, "v1", t.v[0]);
                AttrU32(out, "v2", t.v[1]);
                AttrU32(out, "v3", t.v[2]);
                if (t.pid != kNone && t.p[0] != kNone) {
                    AttrU32(out, "pid", t.pid);
                    AttrU32(out, "p1", t.p[0]);
                    if (t.p[1] != kNone && t.p[2] != kNone &&
                        (t.p[1] != t.p[0] || t.p[2] != t.p[0])) {
                        AttrU32(out, "p2", t.p[1]);
                        AttrU32(out, "p3", t.p[2]);
                    }
                }
                if (!t.paint.empty()) {
                    Attr(out, "paint_color", t.paint);
                }
                out += "/>\n";
            }
            out += "    </triangles>\n   </mesh>\n";
        } else {
            out += "   <components>\n";
            for (const Component& component : object.components) {
                out += "    <component";
                AttrU32(out, "objectid", component.object);
                if (!component.transform.isIdentity()) {
                    Attr(out, "transform", TransformText(component.transform));
                }
                out += "/>\n";
            }
            out += "   </components>\n";
        }
        out += "  </object>\n";
    }
    out += " </resources>\n";

    out += " <build>\n";
    for (const Item& item : model.build) {
        out += "  <item";
        AttrU32(out, "objectid", item.object);
        if (!item.transform.isIdentity()) {
            Attr(out, "transform", TransformText(item.transform));
        }
        if (!item.partNumber.empty()) {
            Attr(out, "partnumber", item.partNumber);
        }
        out += "/>\n";
    }
    out += " </build>\n</model>\n";
    return out;
}

std::vector<u8> Writer::ToBytes(const Package& package, const WriteOptions& options) {
    // Content types: one Default a file extension, from the parts written.
    std::vector<std::pair<std::string, std::string>> defaults = {
        {"rels", kRelationshipsContentType},
        {"model", kModelContentType},
    };
    const auto declare = [&](const Attachment& attachment) {
        const std::string extension = Lowered(Extension(attachment.path));
        if (extension.empty()) {
            return;
        }
        for (const auto& [known, type] : defaults) {
            if (known == extension) {
                return;
            }
        }
        defaults.emplace_back(extension, attachment.contentType);
    };
    for (const Attachment& attachment : package.attachments) {
        declare(attachment);
    }
    if (package.thumbnail.has_value()) {
        declare(*package.thumbnail);
    }

    std::string types = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">\n";
    for (const auto& [extension, type] : defaults) {
        types += " <Default";
        Attr(types, "Extension", extension);
        Attr(types, "ContentType", type);
        types += "/>\n";
    }
    types += "</Types>\n";

    std::string rels = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                       "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n";
    rels += " <Relationship";
    Attr(rels, "Target", kModelPart);
    Attr(rels, "Id", "rel0");
    Attr(rels, "Type", kModelRelationship);
    rels += "/>\n";
    if (package.thumbnail.has_value()) {
        rels += " <Relationship";
        Attr(rels, "Target", package.thumbnail->path);
        Attr(rels, "Id", "rel1");
        Attr(rels, "Type", kThumbnailRelationship);
        rels += "/>\n";
    }
    rels += "</Relationships>\n";

    // The model's own relationships: one for each texture it names.
    std::string modelRels;
    u32 next = 0;
    for (const Texture2D& texture : package.model.textures) {
        if (modelRels.empty()) {
            modelRels = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
                        "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">\n";
        }
        modelRels += " <Relationship";
        Attr(modelRels, "Target", texture.path);
        Attr(modelRels, "Id", "tex" + std::to_string(next++));
        Attr(modelRels, "Type", kTextureRelationship);
        modelRels += "/>\n";
    }
    if (!modelRels.empty()) {
        modelRels += "</Relationships>\n";
    }

    zip::Writer zip;
    zip.add("[Content_Types].xml", types);
    zip.add("_rels/.rels", rels);
    zip.add(Bare(kModelPart), ModelToText(package.model, options),
            options.compress ? zip::Method::Deflate : zip::Method::Stored);
    if (!modelRels.empty()) {
        zip.add("3D/_rels/3dmodel.model.rels", modelRels);
    }
    for (const Attachment& attachment : package.attachments) {
        zip.add(Bare(attachment.path), attachment.bytes, zip::Method::Stored);
    }
    if (package.thumbnail.has_value()) {
        zip.add(Bare(package.thumbnail->path), package.thumbnail->bytes, zip::Method::Stored);
    }
    return zip.finish();
}

} // namespace threemf
} // namespace models
} // namespace whiteout

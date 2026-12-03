// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include "whiteout/models/threemf/parser.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>

#include <whiteout/zip.h>

#include "../../common/text.h"
#include "../../common/xml_reader.h"

namespace whiteout {
namespace models {
namespace threemf {

namespace {

constexpr std::string_view kSlic3rNamespace = "http://schemas.slic3r.org/3mf/2017/06";
constexpr std::string_view kRelationshipsNamespace =
    "http://schemas.openxmlformats.org/package/2006/relationships";
constexpr u64 kMaxPartBytes = u64{1} << 31;
constexpr u32 kMaxParts = 64;

bool ParseU32(std::string_view token, u32& out) {
    token = text::Trim(token);
    if (token.empty()) {
        return false;
    }
    const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), out);
    return ec == std::errc() && end == token.data() + token.size();
}

bool ParseF32(std::string_view token, f32& out) {
    return text::ParseF32(text::Trim(token), out);
}

TileStyle TileFrom(std::string_view name) {
    if (name == "mirror") {
        return TileStyle::Mirror;
    }
    if (name == "clamp") {
        return TileStyle::Clamp;
    }
    if (name == "none") {
        return TileStyle::None;
    }
    return TileStyle::Wrap;
}

TextureFilter FilterFrom(std::string_view name) {
    if (name == "linear") {
        return TextureFilter::Linear;
    }
    if (name == "nearest") {
        return TextureFilter::Nearest;
    }
    return TextureFilter::Auto;
}

ObjectType TypeFrom(std::string_view name) {
    if (name == "solidsupport") {
        return ObjectType::SolidSupport;
    }
    if (name == "support") {
        return ObjectType::Support;
    }
    if (name == "surface") {
        return ObjectType::Surface;
    }
    if (name == "other") {
        return ObjectType::Other;
    }
    return ObjectType::Model;
}

std::optional<Transform> TransformFrom(std::string_view value) {
    Transform transform;
    std::string_view rest = value;
    for (u32 i = 0; i < 12; ++i) {
        const std::string_view token = text::NextToken(rest);
        if (token.empty() || !text::ParseF32(token, transform.m[i])) {
            return std::nullopt;
        }
    }
    if (!text::NextToken(rest).empty()) {
        return std::nullopt;
    }
    return transform;
}

/// Reads one model part. Counts what it skips, for one warning each.
class ModelReader {
public:
    ModelReader(std::string_view text, std::vector<std::string>& warnings)
        : reader_(text), warnings_(warnings) {}

    std::optional<ModelPart> read(std::string& error) {
        ModelPart part;
        bool sawModel = false;
        for (;;) {
            const xml::Reader::Event event = reader_.next();
            if (event == xml::Reader::Event::Error) {
                error = "the model's XML is malformed: " + reader_.error();
                return std::nullopt;
            }
            if (event == xml::Reader::Event::Eof) {
                break;
            }
            if (event != xml::Reader::Event::Start) {
                continue;
            }
            const xml::Element& element = reader_.element();
            if (reader_.depth() == 1) {
                if (!core(element) || element.local != "model") {
                    error = "the model part's root is not a 3MF <model>";
                    return std::nullopt;
                }
                sawModel = true;
                if (const std::string_view* unit = element.find("unit")) {
                    const std::optional<Unit> known = UnitFromName(*unit);
                    if (!known.has_value()) {
                        warn("unit '" + text::Printable(std::string(*unit)) +
                             "' is not one 3MF names; read as millimetres");
                    }
                    part.unit = known.value_or(Unit::Millimeter);
                }
                if (const std::string_view* language =
                        element.find("lang", "http://www.w3.org/XML/1998/namespace")) {
                    part.language = std::string(*language);
                }
                continue;
            }
            if (reader_.depth() != 2) {
                continue;
            }
            if (core(element) && element.local == "metadata") {
                Metadata entry;
                if (const std::string_view* name = element.find("name")) {
                    entry.name = std::string(*name);
                }
                if (!readText(entry.value)) {
                    error = "the model's XML is malformed: " + reader_.error();
                    return std::nullopt;
                }
                part.metadata.push_back(std::move(entry));
            } else if (core(element) && element.local == "resources") {
                if (!resources(part, error)) {
                    return std::nullopt;
                }
            } else if (core(element) && element.local == "build") {
                if (!build(part, error)) {
                    return std::nullopt;
                }
            } else {
                ++skipped_;
                if (!reader_.skipElement()) {
                    error = "the model's XML is malformed: " + reader_.error();
                    return std::nullopt;
                }
            }
        }
        if (!sawModel) {
            error = "the model part holds no <model>";
            return std::nullopt;
        }
        if (skipped_ != 0) {
            warn(std::to_string(skipped_) +
                 " element(s) of extensions this reader does not know were skipped");
        }
        if (droppedTriangles_ != 0) {
            warn(std::to_string(droppedTriangles_) +
                 " triangle(s) naming a vertex past the end were dropped");
        }
        return part;
    }

private:
    static bool core(const xml::Element& element) {
        return element.ns == kCoreNamespace || element.ns.empty();
    }
    static bool material(const xml::Element& element) {
        return element.ns == kMaterialNamespace;
    }

    void warn(std::string message) {
        warnings_.push_back(std::move(message));
    }

    bool readText(std::string& out) {
        const u32 depth = reader_.depth();
        for (;;) {
            const xml::Reader::Event event = reader_.next();
            if (event == xml::Reader::Event::Error || event == xml::Reader::Event::Eof) {
                return false;
            }
            if (event == xml::Reader::Event::Text && reader_.depth() == depth) {
                out += reader_.text();
            }
            if (event == xml::Reader::Event::End && reader_.depth() + 1 == depth) {
                return true;
            }
        }
    }

    u32 idOf(const xml::Element& element) {
        u32 id = 0;
        const std::string_view* value = element.find("id");
        if (value == nullptr || !ParseU32(*value, id)) {
            warn("a resource <" + std::string(element.local) + "> has no id");
        }
        return id;
    }

    /// Calls @p child for each direct child Start of the element just opened.
    template <class Fn>
    bool children(Fn&& child) {
        const u32 depth = reader_.depth();
        for (;;) {
            const xml::Reader::Event event = reader_.next();
            if (event == xml::Reader::Event::Error || event == xml::Reader::Event::Eof) {
                return false;
            }
            if (event == xml::Reader::Event::End && reader_.depth() + 1 == depth) {
                return true;
            }
            if (event == xml::Reader::Event::Start && reader_.depth() == depth + 1) {
                if (!child(reader_.element())) {
                    return false;
                }
            }
        }
    }

    bool resources(ModelPart& part, std::string& error) {
        const bool ok = children([&](const xml::Element& element) {
            if (core(element) && element.local == "basematerials") {
                BaseMaterials group;
                group.id = idOf(element);
                const bool read = children([&](const xml::Element& base) {
                    if (core(base) && base.local == "base") {
                        Base entry;
                        if (const std::string_view* name = base.find("name")) {
                            entry.name = std::string(*name);
                        }
                        if (const std::string_view* color = base.find("displaycolor")) {
                            entry.display = ParseColor(*color).value_or(Color{});
                        }
                        group.bases.push_back(std::move(entry));
                    }
                    return true;
                });
                part.baseMaterials.push_back(std::move(group));
                return read;
            }
            if (material(element) && element.local == "colorgroup") {
                ColorGroup group;
                group.id = idOf(element);
                const bool read = children([&](const xml::Element& color) {
                    if (material(color) && color.local == "color") {
                        const std::string_view* value = color.find("color");
                        group.colors.push_back(value != nullptr ? ParseColor(*value).value_or(Color{})
                                                                : Color{});
                    }
                    return true;
                });
                part.colorGroups.push_back(std::move(group));
                return read;
            }
            if (material(element) && element.local == "texture2d") {
                Texture2D texture;
                texture.id = idOf(element);
                if (const std::string_view* path = element.find("path")) {
                    texture.path = std::string(*path);
                }
                if (const std::string_view* type = element.find("contenttype")) {
                    texture.contentType = std::string(*type);
                }
                if (const std::string_view* u = element.find("tilestyleu")) {
                    texture.tileU = TileFrom(*u);
                }
                if (const std::string_view* v = element.find("tilestylev")) {
                    texture.tileV = TileFrom(*v);
                }
                if (const std::string_view* filter = element.find("filter")) {
                    texture.filter = FilterFrom(*filter);
                }
                part.textures.push_back(std::move(texture));
                return reader_.skipElement();
            }
            if (material(element) && element.local == "texture2dgroup") {
                Texture2DGroup group;
                group.id = idOf(element);
                if (const std::string_view* texture = element.find("texid")) {
                    ParseU32(*texture, group.texture);
                }
                if (const std::string_view* display = element.find("displaypropertiesid")) {
                    ParseU32(*display, group.displayProperties);
                }
                const bool read = children([&](const xml::Element& coord) {
                    if (material(coord) && coord.local == "tex2coord") {
                        Vector2f uv{0.0f, 0.0f};
                        if (const std::string_view* u = coord.find("u")) {
                            ParseF32(*u, uv.x);
                        }
                        if (const std::string_view* v = coord.find("v")) {
                            ParseF32(*v, uv.y);
                        }
                        group.coords.push_back(uv);
                    }
                    return true;
                });
                part.textureGroups.push_back(std::move(group));
                return read;
            }
            if (material(element) && element.local == "pbmetallictexturedisplayproperties") {
                MetallicTextureDisplay display;
                display.id = idOf(element);
                if (const std::string_view* name = element.find("name")) {
                    display.name = std::string(*name);
                }
                if (const std::string_view* id = element.find("metallictextureid")) {
                    ParseU32(*id, display.metallicTexture);
                }
                if (const std::string_view* id = element.find("roughnesstextureid")) {
                    ParseU32(*id, display.roughnessTexture);
                }
                if (const std::string_view* f = element.find("metallicfactor")) {
                    ParseF32(*f, display.metallicFactor);
                }
                if (const std::string_view* f = element.find("roughnessfactor")) {
                    ParseF32(*f, display.roughnessFactor);
                }
                part.metallicDisplays.push_back(std::move(display));
                return reader_.skipElement();
            }
            if (core(element) && element.local == "object") {
                return object(part, element);
            }
            ++skipped_;
            return reader_.skipElement();
        });
        if (!ok) {
            error = "the model's XML is malformed: " + reader_.error();
        }
        return ok;
    }

    bool object(ModelPart& part, const xml::Element& element) {
        Object object;
        object.id = idOf(element);
        if (const std::string_view* type = element.find("type")) {
            object.type = TypeFrom(*type);
        }
        if (const std::string_view* name = element.find("name")) {
            object.name = std::string(*name);
        }
        if (const std::string_view* number = element.find("partnumber")) {
            object.partNumber = std::string(*number);
        }
        if (const std::string_view* pid = element.find("pid")) {
            ParseU32(*pid, object.pid);
            object.pindex = 0;
        }
        if (const std::string_view* pindex = element.find("pindex")) {
            ParseU32(*pindex, object.pindex);
        }
        const bool ok = children([&](const xml::Element& child) {
            if (core(child) && child.local == "mesh") {
                object.mesh.emplace();
                return mesh(*object.mesh);
            }
            if (core(child) && child.local == "components") {
                return children([&](const xml::Element& entry) {
                    if (core(entry) && entry.local == "component") {
                        Component component;
                        if (const std::string_view* id = entry.find("objectid")) {
                            ParseU32(*id, component.object);
                        }
                        if (const std::string_view* t = entry.find("transform")) {
                            const std::optional<Transform> parsed = TransformFrom(*t);
                            if (!parsed.has_value()) {
                                warn("a component's transform does not parse; identity used");
                            }
                            component.transform = parsed.value_or(Transform{});
                        }
                        if (const std::string_view* path = entry.find("path", kProductionNamespace)) {
                            component.path = std::string(*path);
                        }
                        object.components.push_back(std::move(component));
                    }
                    return true;
                });
            }
            ++skipped_;
            return reader_.skipElement();
        });
        part.objects.push_back(std::move(object));
        return ok;
    }

    bool mesh(Mesh& mesh) {
        return children([&](const xml::Element& element) {
            if (core(element) && element.local == "vertices") {
                return children([&](const xml::Element& vertex) {
                    if (core(vertex) && vertex.local == "vertex") {
                        Vector3f p{0.0f, 0.0f, 0.0f};
                        bool read = true;
                        for (const xml::Attribute& attribute : vertex.attributes) {
                            if (!attribute.ns.empty()) {
                                continue;
                            }
                            if (attribute.local == "x") {
                                read = ParseF32(attribute.value, p.x) && read;
                            } else if (attribute.local == "y") {
                                read = ParseF32(attribute.value, p.y) && read;
                            } else if (attribute.local == "z") {
                                read = ParseF32(attribute.value, p.z) && read;
                            }
                        }
                        if (!read) {
                            ++badNumbers_;
                        }
                        mesh.vertices.push_back(p);
                    }
                    return true;
                });
            }
            if (core(element) && element.local == "triangles") {
                return children([&](const xml::Element& triangle) {
                    if (!core(triangle) || triangle.local != "triangle") {
                        return true;
                    }
                    Triangle t;
                    bool read = true;
                    std::string_view mmu;
                    for (const xml::Attribute& attribute : triangle.attributes) {
                        if (attribute.ns == kSlic3rNamespace && attribute.local == "mmu_segmentation") {
                            mmu = attribute.value;
                            continue;
                        }
                        if (!attribute.ns.empty()) {
                            continue;
                        }
                        const std::string_view name = attribute.local;
                        if (name == "v1") {
                            read = ParseU32(attribute.value, t.v[0]) && read;
                        } else if (name == "v2") {
                            read = ParseU32(attribute.value, t.v[1]) && read;
                        } else if (name == "v3") {
                            read = ParseU32(attribute.value, t.v[2]) && read;
                        } else if (name == "pid") {
                            ParseU32(attribute.value, t.pid);
                        } else if (name == "p1") {
                            ParseU32(attribute.value, t.p[0]);
                        } else if (name == "p2") {
                            ParseU32(attribute.value, t.p[1]);
                        } else if (name == "p3") {
                            ParseU32(attribute.value, t.p[2]);
                        } else if (name == "paint_color") {
                            t.paint = std::string(attribute.value);
                        }
                    }
                    if (t.paint.empty() && !mmu.empty()) {
                        t.paint = std::string(mmu);
                    }
                    if (!read) {
                        ++droppedTriangles_;
                        return true;
                    }
                    mesh.triangles.push_back(std::move(t));
                    return true;
                });
            }
            ++skipped_;
            return reader_.skipElement();
        });
    }

    bool build(ModelPart& part, std::string& error) {
        const bool ok = children([&](const xml::Element& element) {
            if (core(element) && element.local == "item") {
                Item item;
                if (const std::string_view* id = element.find("objectid")) {
                    ParseU32(*id, item.object);
                }
                if (const std::string_view* t = element.find("transform")) {
                    const std::optional<Transform> parsed = TransformFrom(*t);
                    if (!parsed.has_value()) {
                        warn("a build item's transform does not parse; identity used");
                    }
                    item.transform = parsed.value_or(Transform{});
                }
                if (const std::string_view* number = element.find("partnumber")) {
                    item.partNumber = std::string(*number);
                }
                if (const std::string_view* path = element.find("path", kProductionNamespace)) {
                    item.path = std::string(*path);
                }
                part.build.push_back(std::move(item));
                return reader_.skipElement();
            }
            ++skipped_;
            return reader_.skipElement();
        });
        if (!ok) {
            error = "the model's XML is malformed: " + reader_.error();
        }
        return ok;
    }

public:
    u32 badNumbers() const {
        return badNumbers_;
    }

private:
    xml::Reader reader_;
    std::vector<std::string>& warnings_;
    u32 skipped_ = 0;
    u32 droppedTriangles_ = 0;
    u32 badNumbers_ = 0;
};

/// Drops what does not resolve: a triangle naming a vertex past the end, a
/// property index past its group. Unknown property resources are kept named
/// (another extension's) but their indices unchecked.
void Validate(ModelPart& part, std::vector<std::string>& warnings) {
    std::unordered_map<u32, std::size_t> sizes;
    for (const BaseMaterials& r : part.baseMaterials) {
        sizes[r.id] = r.bases.size();
    }
    for (const ColorGroup& r : part.colorGroups) {
        sizes[r.id] = r.colors.size();
    }
    for (const Texture2DGroup& r : part.textureGroups) {
        sizes[r.id] = r.coords.size();
    }
    u32 badVertex = 0;
    u32 badProperty = 0;
    for (Object& object : part.objects) {
        if (!object.mesh.has_value()) {
            continue;
        }
        Mesh& mesh = *object.mesh;
        const std::size_t count = mesh.vertices.size();
        std::erase_if(mesh.triangles, [&](const Triangle& t) {
            const bool bad = t.v[0] >= count || t.v[1] >= count || t.v[2] >= count;
            badVertex += bad ? 1 : 0;
            return bad;
        });
        for (Triangle& t : mesh.triangles) {
            if (t.pid == kNone) {
                continue;
            }
            const auto found = sizes.find(t.pid);
            if (found == sizes.end()) {
                continue;
            }
            for (u32& index : t.p) {
                if (index != kNone && index >= found->second) {
                    ++badProperty;
                    t.pid = kNone;
                    t.p = {kNone, kNone, kNone};
                    break;
                }
            }
        }
    }
    if (badVertex != 0) {
        warnings.push_back(std::to_string(badVertex) +
                           " triangle(s) naming a vertex past the end were dropped");
    }
    if (badProperty != 0) {
        warnings.push_back(std::to_string(badProperty) +
                           " triangle(s) naming a property past its group lost their properties");
    }
}

ParseOutcome ReadModel(std::string_view text) {
    ParseOutcome outcome;
    ModelReader reader(text, outcome.warnings);
    std::optional<ModelPart> part = reader.read(outcome.error);
    if (!part.has_value()) {
        return outcome;
    }
    if (reader.badNumbers() != 0) {
        outcome.warnings.push_back(std::to_string(reader.badNumbers()) +
                                   " vertex coordinate(s) did not parse; read as 0");
    }
    Validate(*part, outcome.warnings);
    outcome.package.emplace();
    outcome.package->model = std::move(*part);
    return outcome;
}

std::string_view Text(const std::vector<u8>& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

/// The targets of every relationship of @p type in a `.rels` part.
std::vector<std::string> Targets(std::string_view rels, std::string_view type) {
    std::vector<std::string> out;
    xml::Reader reader(rels);
    for (;;) {
        const xml::Reader::Event event = reader.next();
        if (event == xml::Reader::Event::Eof || event == xml::Reader::Event::Error) {
            break;
        }
        if (event != xml::Reader::Event::Start) {
            continue;
        }
        const xml::Element& element = reader.element();
        if (element.local != "Relationship" ||
            (element.ns != kRelationshipsNamespace && !element.ns.empty())) {
            continue;
        }
        const std::string_view* kind = element.find("Type");
        const std::string_view* target = element.find("Target");
        if (kind != nullptr && target != nullptr && *kind == type) {
            out.emplace_back(*target);
        }
    }
    return out;
}

std::string Absolute(std::string_view path) {
    std::string out(path);
    if (out.empty() || out.front() != '/') {
        out.insert(out.begin(), '/');
    }
    return out;
}

std::string ContentTypeOf(std::string_view path) {
    const std::size_t dot = path.rfind('.');
    std::string extension = dot == std::string_view::npos ? std::string() : std::string(path.substr(dot + 1));
    for (char& c : extension) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    if (extension == "jpg" || extension == "jpeg") {
        return "image/jpeg";
    }
    return "image/png";
}

} // namespace

ParseOutcome Parser::ModelFromText(std::string_view text) {
    return ReadModel(text);
}

ParseOutcome Parser::FromBytes(std::span<const u8> bytes) {
    ParseOutcome outcome;
    std::string error;
    const std::optional<zip::Reader> zip = zip::Reader::Open(bytes, &error);
    if (!zip.has_value()) {
        outcome.error = "not a 3MF package: " + error;
        return outcome;
    }
    const auto readPart = [&](std::string_view name, std::vector<u8>& out) {
        const zip::EntryInfo* entry = zip->find(name);
        if (entry == nullptr) {
            error = std::string(name) + " is not in the package";
            return false;
        }
        std::optional<std::vector<u8>> read = zip->read(*entry, &error, kMaxPartBytes);
        if (!read.has_value()) {
            return false;
        }
        out = std::move(*read);
        return true;
    };

    // The StartPart: what the package's own relationships name as the model.
    std::string modelPath = "/3D/3dmodel.model";
    std::optional<std::string> thumbnailPath;
    std::vector<u8> rels;
    if (readPart("_rels/.rels", rels)) {
        const std::vector<std::string> models = Targets(Text(rels), kModelRelationship);
        if (!models.empty()) {
            modelPath = Absolute(models.front());
        }
        const std::vector<std::string> thumbnails = Targets(Text(rels), kThumbnailRelationship);
        if (!thumbnails.empty()) {
            thumbnailPath = Absolute(thumbnails.front());
        }
    } else {
        outcome.warnings.push_back("the package has no _rels/.rels; the model is looked for at " +
                                   modelPath);
    }

    std::vector<u8> modelBytes;
    if (!readPart(modelPath, modelBytes)) {
        outcome.error = "the package's model part cannot be read: " + error;
        return outcome;
    }
    outcome = ReadModel(Text(modelBytes));
    if (!outcome.ok()) {
        return outcome;
    }
    Package& package = *outcome.package;

    // Parts the Production extension's components and items point to.
    std::vector<std::string> pending;
    const auto want = [&](const std::string& path) {
        if (path.empty() || Absolute(path) == modelPath) {
            return;
        }
        const std::string absolute = Absolute(path);
        if (package.findPart(absolute) != nullptr ||
            std::find(pending.begin(), pending.end(), absolute) != pending.end()) {
            return;
        }
        pending.push_back(absolute);
    };
    const auto collect = [&](const ModelPart& part) {
        for (const Object& object : part.objects) {
            for (const Component& component : object.components) {
                want(component.path);
            }
        }
        for (const Item& item : part.build) {
            want(item.path);
        }
    };
    collect(package.model);
    while (!pending.empty() && package.parts.size() < kMaxParts) {
        const std::string path = pending.back();
        pending.pop_back();
        std::vector<u8> partBytes;
        if (!readPart(path, partBytes)) {
            outcome.warnings.push_back("model part " + path + " cannot be read: " + error);
            continue;
        }
        ParseOutcome part = ReadModel(Text(partBytes));
        for (std::string& warning : part.warnings) {
            outcome.warnings.push_back(path + ": " + warning);
        }
        if (!part.ok()) {
            outcome.warnings.push_back("model part " + path + " is not read: " + part.error);
            continue;
        }
        package.parts.emplace_back(path, std::move(part.package->model));
        collect(package.parts.back().second);
    }

    // Every texture any part names, by its path.
    const auto attach = [&](const ModelPart& part) {
        for (const Texture2D& texture : part.textures) {
            if (texture.path.empty() || package.findAttachment(texture.path) != nullptr) {
                continue;
            }
            Attachment attachment;
            attachment.path = Absolute(texture.path);
            attachment.contentType = texture.contentType;
            if (!readPart(attachment.path, attachment.bytes)) {
                outcome.warnings.push_back("texture " + attachment.path + " cannot be read: " + error);
                continue;
            }
            package.attachments.push_back(std::move(attachment));
        }
    };
    attach(package.model);
    for (const auto& [path, part] : package.parts) {
        attach(part);
    }
    if (thumbnailPath.has_value()) {
        Attachment thumbnail;
        thumbnail.path = *thumbnailPath;
        thumbnail.contentType = ContentTypeOf(*thumbnailPath);
        if (readPart(thumbnail.path, thumbnail.bytes)) {
            package.thumbnail = std::move(thumbnail);
        }
    }
    return outcome;
}

} // namespace threemf
} // namespace models
} // namespace whiteout

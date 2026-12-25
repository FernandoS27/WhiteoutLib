// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#pragma once

/// One Diablo IV install, as the SNO files see it: the CoreTOC that names
/// every file, the reader set up with the game's format hashes and type
/// layouts, and a cache of parsed files by id. It reads through a callback,
/// so it works over any storage that serves CASC paths (`base:meta\...`).

#include <whiteout/common_types.h>
#include <whiteout/sno/core_toc.h>
#include <whiteout/sno/sno_reader.h>
#include <whiteout/sno/sno_types.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace whiteout::sno::d4 {

struct Appearance;
struct Actor;
struct AnimSet;
struct Animation;
struct Material;
struct ShaderMap;
struct Shader;
struct ParticleSystem;
struct EffectGroup;
struct Trail;
struct Rope;
struct Physics;
struct Cloth;
struct Light;
struct HoudiniSim;
struct PlayerClass;
struct Item;
struct ItemType;
struct AppearanceSet;
struct Dye;
struct Customization;
struct HairColor;
struct EyeColor;
struct MarkingColor;
struct MarkingShape;
struct Makeup;
struct StoreProduct;
struct NpcComponentSet;
struct VectorField;
struct Weather;

/// Reads a file by its CASC path; nullopt when the storage has no such file.
/// Called from several threads at once when adapters share one Game.
using ReadFn = std::function<std::optional<std::vector<u8>>(const std::string& path)>;

class Game {
public:
    /// Read `base:coretoc.dat` and `base:complextypedescriptorsizes.dat`.
    /// nullopt when the CoreTOC is missing or not a Diablo IV one; a missing
    /// or unknown layout file is an issue, and files then read with the
    /// compiled layouts.
    static std::optional<Game> open(ReadFn read, std::vector<std::string>* issues = nullptr);

    Game(Game&&) noexcept;
    Game& operator=(Game&&) noexcept;
    ~Game();

    const CoreToc& toc() const;
    const SnoReader& reader() const;
    /// What the layout file changed (version 0 when it was not loaded).
    const SnoLayoutReport& layoutReport() const;

    /// By group and name; exact case first, then ignoring case.
    const TocEntry* find(SnoGroup group, std::string_view name) const;
    const TocEntry* find(i32 snoId) const;

    /// `base:<tier>\<Group>\<name>.<ext>`; tier is meta, payload, paymed or paylow.
    /// nullopt for a group with no extension.
    static std::optional<std::string> path(SnoGroup group, std::string_view name,
                                           std::string_view tier = "meta");

    /// A file's bytes. `payload` is the payload tier, else paymed; `paylow` is
    /// the low tier (a texture's small mips). Either may be empty.
    struct Bytes {
        std::vector<u8> meta, payload, paylow;
    };
    /// nullopt when the meta file is missing.
    std::optional<Bytes> read(const TocEntry& entry) const;

    /// Read and parse a file past the cache: for sweeps, which parse and drop.
    /// The payload buffer is the first of payload, paymed and paylow there is.
    std::optional<SnoFile> parseEntry(const TocEntry& entry,
                                      SnoReadDiagnostics* diagnostics = nullptr) const;

    /// Parse by id, cached: every caller gets the same file. Null, with an
    /// issue, when the id is unknown or its file is missing or unreadable.
    std::shared_ptr<const SnoFile> parse(i32 snoId,
                                         std::vector<std::string>* issues = nullptr) const;

    /// Typed views by id (include the view's header), over the cached parse.
    /// nullopt, with an issue, when the id is unknown or its file missing,
    /// unreadable or of another type. Each read reports a field the build no
    /// longer has as an issue and reads on.
    std::optional<Appearance> appearance(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Actor> actor(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<AnimSet> animSet(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Animation> animation(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Material> material(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<ShaderMap> shaderMap(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Shader> shader(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<ParticleSystem> particleSystem(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<EffectGroup> effectGroup(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Trail> trail(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Rope> rope(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Physics> physics(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Cloth> cloth(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Light> light(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<HoudiniSim> houdiniSim(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<PlayerClass> playerClass(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Item> item(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<ItemType> itemType(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<AppearanceSet> appearanceSet(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Dye> dye(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    /// Face, HairStyle, FacialHair or Jewelry.
    std::optional<Customization> customization(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<HairColor> hairColor(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<EyeColor> eyeColor(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<MarkingColor> markingColor(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<MarkingShape> markingShape(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<Makeup> makeup(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<NpcComponentSet> npcComponentSet(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    std::optional<VectorField> vectorField(i32 snoId, std::vector<std::string>* issues = nullptr) const;
    /// As stored: `resolveWeather` puts its parents' fields under it.
    std::optional<Weather> weather(i32 snoId, std::vector<std::string>* issues = nullptr) const;

private:
    struct Impl;
    explicit Game(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

} // namespace whiteout::sno::d4

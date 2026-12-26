// SPDX-License-Identifier: BSD-3-Clause
// Copyright (c) 2026 Fernando Sahmkow

#include <whiteout/sno/d4/game.h>

#include <whiteout/sno/d4/actor.h>
#include <whiteout/sno/d4/animation.h>
#include <whiteout/sno/d4/appearance.h>
#include <whiteout/sno/d4/effect.h>
#include <whiteout/sno/d4/material.h>
#include <whiteout/sno/d4/particle.h>
#include <whiteout/sno/d4/physics.h>
#include <whiteout/sno/d4/player.h>
#include <whiteout/sno/d4/shader.h>
#include <whiteout/sno/d4/weather.h>

#include <cctype>
#include <mutex>
#include <unordered_map>

namespace whiteout::sno::d4 {

struct Game::Impl {
    ReadFn read;
    CoreToc toc;
    SnoReader reader;
    mutable std::mutex cacheMutex;
    mutable std::unordered_map<i32, std::shared_ptr<const SnoFile>> cache;
};

static void addIssue(std::vector<std::string>* issues, std::string text) {
    if (issues)
        issues->push_back(std::move(text));
}

static bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

Game::Game(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Game::Game(Game&&) noexcept = default;
Game& Game::operator=(Game&&) noexcept = default;
Game::~Game() = default;

std::optional<Game> Game::open(ReadFn read, std::vector<std::string>* issues) {
    auto impl = std::make_unique<Impl>();
    impl->read = std::move(read);

    auto toc = impl->read("base:coretoc.dat");
    if (!toc) {
        addIssue(issues, "base:coretoc.dat is missing");
        return std::nullopt;
    }
    if (!impl->toc.parse(*toc) || (impl->toc.format() != CoreTocFormat::D4New &&
                                   impl->toc.format() != CoreTocFormat::D4Old)) {
        addIssue(issues, "base:coretoc.dat is not a Diablo IV CoreTOC");
        return std::nullopt;
    }
    impl->reader.setFormatHashes(impl->toc.formatHashes());

    auto layouts = impl->read("base:complextypedescriptorsizes.dat");
    if (!layouts)
        addIssue(issues, "base:complextypedescriptorsizes.dat is missing: compiled layouts used");
    else if (!impl->reader.setTypeLayouts(*layouts))
        addIssue(issues, "base:complextypedescriptorsizes.dat has an unknown version: compiled layouts used");

    return Game(std::move(impl));
}

const CoreToc& Game::toc() const {
    return m_impl->toc;
}

const SnoReader& Game::reader() const {
    return m_impl->reader;
}

const SnoLayoutReport& Game::layoutReport() const {
    return m_impl->reader.typeLayoutReport();
}

const TocEntry* Game::find(SnoGroup group, std::string_view name) const {
    if (const TocEntry* e = m_impl->toc.findByName(group, std::string(name)))
        return e;
    for (const TocEntry& e : m_impl->toc.entriesForGroup(group)) {
        if (equalsIgnoreCase(e.name, name))
            return &e;
    }
    return nullptr;
}

const TocEntry* Game::find(i32 snoId) const {
    return m_impl->toc.findById(snoId);
}

std::optional<std::string> Game::path(SnoGroup group, std::string_view name, std::string_view tier) {
    const char* ext = snoGroupExtension(group);
    if (!ext)
        return std::nullopt;
    std::string p = "base:";
    p += tier;
    p += '\\';
    p += snoGroupDir(group);
    p += '\\';
    p += name;
    p += '.';
    p += ext;
    return p;
}

std::optional<Game::Bytes> Game::read(const TocEntry& entry) const {
    auto at = [&](std::string_view tier) -> std::optional<std::vector<u8>> {
        auto p = path(entry.group, entry.name, tier);
        return p ? m_impl->read(*p) : std::nullopt;
    };
    auto meta = at("meta");
    if (!meta)
        return std::nullopt;
    Bytes b;
    b.meta = std::move(*meta);
    if (auto p = at("payload"))
        b.payload = std::move(*p);
    else if (auto m = at("paymed"))
        b.payload = std::move(*m);
    if (auto l = at("paylow"))
        b.paylow = std::move(*l);
    return b;
}

std::optional<SnoFile> Game::parseEntry(const TocEntry& entry, SnoReadDiagnostics* diagnostics) const {
    auto at = [&](std::string_view tier) -> std::optional<std::vector<u8>> {
        auto p = path(entry.group, entry.name, tier);
        return p ? m_impl->read(*p) : std::nullopt;
    };
    auto meta = at("meta");
    if (!meta)
        return std::nullopt;
    std::vector<u8> payload;
    for (std::string_view tier : {"payload", "paymed", "paylow"}) {
        if (auto p = at(tier)) {
            payload = std::move(*p);
            break;
        }
    }
    return m_impl->reader.parse(*meta, entry.group, payload, diagnostics);
}

std::shared_ptr<const SnoFile> Game::parse(i32 snoId, std::vector<std::string>* issues) const {
    {
        std::lock_guard lock(m_impl->cacheMutex);
        auto it = m_impl->cache.find(snoId);
        if (it != m_impl->cache.end())
            return it->second;
    }
    const TocEntry* entry = find(snoId);
    if (!entry) {
        addIssue(issues, "SNO " + std::to_string(snoId) + " is not in the CoreTOC");
        return nullptr;
    }
    auto file = parseEntry(*entry);
    if (!file) {
        addIssue(issues, (path(entry->group, entry->name).value_or(entry->name)) +
                             " is missing or does not parse");
        return nullptr;
    }
    auto shared = std::make_shared<const SnoFile>(std::move(*file));
    // Another thread may have parsed it meanwhile: keep the first, so every caller shares one.
    std::lock_guard lock(m_impl->cacheMutex);
    return m_impl->cache.emplace(snoId, std::move(shared)).first->second;
}

#define WHITEOUT_D4_VIEW(Type, method, readFn)                                                   \
    std::optional<Type> Game::method(i32 snoId, std::vector<std::string>* issues) const {        \
        std::shared_ptr<const SnoFile> file = parse(snoId, issues);                              \
        return file ? readFn(*this, std::move(file), issues) : std::nullopt;                     \
    }

WHITEOUT_D4_VIEW(Appearance, appearance, readAppearance)
WHITEOUT_D4_VIEW(Actor, actor, readActor)
WHITEOUT_D4_VIEW(AnimSet, animSet, readAnimSet)
WHITEOUT_D4_VIEW(Animation, animation, readAnimation)
WHITEOUT_D4_VIEW(Material, material, readMaterial)
WHITEOUT_D4_VIEW(ShaderMap, shaderMap, readShaderMap)
WHITEOUT_D4_VIEW(Shader, shader, readShader)
WHITEOUT_D4_VIEW(ParticleSystem, particleSystem, readParticleSystem)
WHITEOUT_D4_VIEW(EffectGroup, effectGroup, readEffectGroup)
WHITEOUT_D4_VIEW(Trail, trail, readTrail)
WHITEOUT_D4_VIEW(Rope, rope, readRope)
WHITEOUT_D4_VIEW(Physics, physics, readPhysics)
WHITEOUT_D4_VIEW(Cloth, cloth, readCloth)
WHITEOUT_D4_VIEW(Light, light, readLight)
WHITEOUT_D4_VIEW(HoudiniSim, houdiniSim, readHoudiniSim)
WHITEOUT_D4_VIEW(PlayerClass, playerClass, readPlayerClass)
WHITEOUT_D4_VIEW(Item, item, readItem)
WHITEOUT_D4_VIEW(ItemType, itemType, readItemType)
WHITEOUT_D4_VIEW(AppearanceSet, appearanceSet, readAppearanceSet)
WHITEOUT_D4_VIEW(Dye, dye, readDye)
WHITEOUT_D4_VIEW(Customization, customization, readCustomization)
WHITEOUT_D4_VIEW(HairColor, hairColor, readHairColor)
WHITEOUT_D4_VIEW(EyeColor, eyeColor, readEyeColor)
WHITEOUT_D4_VIEW(MarkingColor, markingColor, readMarkingColor)
WHITEOUT_D4_VIEW(MarkingShape, markingShape, readMarkingShape)
WHITEOUT_D4_VIEW(Makeup, makeup, readMakeup)
WHITEOUT_D4_VIEW(NpcComponentSet, npcComponentSet, readNpcComponentSet)
WHITEOUT_D4_VIEW(VectorField, vectorField, readVectorField)
WHITEOUT_D4_VIEW(Weather, weather, readWeather)

#undef WHITEOUT_D4_VIEW

} // namespace whiteout::sno::d4

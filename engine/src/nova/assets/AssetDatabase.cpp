#include "nova/assets/AssetDatabase.h"

#include "nova/assets/GltfLoader.h"
#include "nova/core/Log.h"
#include "nova/core/Paths.h"
#include "nova/renderer/Renderer.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <fstream>
#include <random>
#include <sstream>

namespace nova {

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kRefPrefix = "asset:";

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string toHex(AssetGuid guid) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(guid));
    return buf;
}

bool fromHex(std::string_view text, AssetGuid& out) {
    if (text.empty() || text.size() > 16) return false;
    auto [ptr, ec] = std::from_chars(text.data(), text.data() + text.size(), out, 16);
    return ec == std::errc() && ptr == text.data() + text.size();
}

bool readText(const fs::path& path, std::string& out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::stringstream ss;
    ss << file.rdbuf();
    out = ss.str();
    return true;
}

bool isInside(const fs::path& child, const fs::path& parent) {
    const fs::path rel = child.lexically_normal().lexically_relative(parent.lexically_normal());
    return !rel.empty() && *rel.begin() != "..";
}

} // namespace

AssetDatabase::AssetDatabase(Renderer* renderer) : m_renderer(renderer) { registerBuiltinImporters(); }

AssetDatabase::~AssetDatabase() = default;

// --------------------------------------------------------------- importers --
void AssetDatabase::registerBuiltinImporters() {
    addImporter({
        .type = "Texture",
        .extensions = {".png", ".jpg", ".jpeg", ".tga", ".bmp"},
        .load = [](AssetDatabase& db, const fs::path& file, AssetData& out) {
            if (!db.renderer()) return false;
            u32 w = 0, h = 0;
            std::vector<u8> pixels = decodeImageFile(file, w, h);
            if (pixels.empty()) return false;
            out.textures.push_back(db.renderer()->createTexture2D(w, h, pixels.data(), pathToUtf8(file.filename()).c_str()));
            return true;
        },
    });

    addImporter({
        .type = "Model",
        .extensions = {".gltf", ".glb"},
        .load = [](AssetDatabase& db, const fs::path& file, AssetData& out) {
            if (!db.renderer()) return false;
            auto model = loadModel(*db.renderer(), file);
            if (!model) return false;
            out.meshes = model->meshes;
            out.textures = model->textures;
            out.payload = std::make_shared<ModelData>(std::move(*model));
            return true;
        },
        .instantiate = [](AssetDatabase&, const AssetData& data, Scene& scene, const GlobalPosition& position) {
            return instantiateModel(scene, *data.as<ModelData>(), position);
        },
        .dependencies = gltfDependencies,
    });

    addImporter({
        .type = "Shader",
        // Every stage the ShaderLibrary knows (ray tracing too); the editor offers only fragment
        // shaders as materials.
        .extensions = {".vert", ".frag", ".comp", ".rgen", ".rmiss", ".rchit", ".rahit",
                       ".vert.glsl", ".frag.glsl", ".comp.glsl", ".rgen.glsl", ".rmiss.glsl", ".rchit.glsl", ".rahit.glsl",
                       ".vert.spv", ".frag.spv", ".comp.spv", ".rgen.spv", ".rmiss.spv", ".rchit.spv", ".rahit.spv"},
        .load = [](AssetDatabase& db, const fs::path& file, AssetData& out) {
            if (!db.renderer()) return false;
            const ShaderHandle h = db.renderer()->shaders().load(file);
            if (!h) return false;
            out.shaders.push_back(h);
            return true;
        },
    });

    addImporter({
        .type = "Prefab",
        .extensions = {".prefab.json"},
        .load = [](AssetDatabase&, const fs::path& file, AssetData& out) {
            auto text = std::make_shared<std::string>();
            if (!readText(file, *text)) return false;
            out.payload = std::move(text);
            return true;
        },
        .instantiate = [](AssetDatabase& db, const AssetData& data, Scene& scene, const GlobalPosition& position) {
            std::string error;
            auto entities = instantiatePrefab(scene, *data.as<std::string>(), position, db.serializeOptions(), &error);
            if (!error.empty()) NOVA_CORE_ERROR("Prefab: {}", error);
            return entities;
        },
    });

    addImporter({
        .type = "Sound",
        .extensions = {".wav", ".mp3", ".flac"},
        .load = [](AssetDatabase&, const fs::path& file, AssetData& out) { // decoded once, no GPU needed
            auto clip = decodeAudioFile(file);
            if (!clip) return false;
            out.payload = std::const_pointer_cast<AudioClip>(clip);
            return true;
        },
        .instantiate = [](AssetDatabase&, const AssetData& data, Scene& scene, const GlobalPosition& position) {
            // A sound placed in the scene: an entity playing it where it is.
            const auto* clip = data.as<AudioClip>();
            Entity e = scene.createEntity(clip ? clip->name : "Sound");
            e.transform().position = position;
            auto& src = e.add<AudioSourceComponent>();
            src.loop = true;
            return std::vector<Entity>{e};
        },
    });

    addImporter({.type = "Scene", .extensions = {".scene.json"}});
}

void AssetDatabase::addImporter(AssetImporter importer) {
    for (auto& e : importer.extensions) e = lower(e);
    importer.module = currentModule();
    m_importers.push_back(std::move(importer));
    refresh(); // re-resolve importers of known files (cheap; no-op without a root)
}

void AssetDatabase::removeModule(ModuleId module) {
    if (module == 0) return;
    // Loaded data may hold payloads whose destructors live in the module: drop it first.
    for (const AssetRecord& r : m_records)
        if (r.importer && r.importer->module == module) unload(r.guid);
    const size_t before = m_importers.size();
    std::erase_if(m_importers, [module](const AssetImporter& i) { return i.module == module; });
    if (m_importers.size() != before) refresh(); // records point at importers
}

const AssetImporter* AssetDatabase::importerFor(const fs::path& file) const {
    const std::string name = lower(pathToUtf8(file.filename()));
    const AssetImporter* best = nullptr;
    size_t bestLength = 0;
    for (const AssetImporter& imp : m_importers) // later importers win ties (>=)
        for (const std::string& ext : imp.extensions)
            if (name.size() > ext.size() && name.ends_with(ext) && ext.size() >= bestLength) {
                best = &imp;
                bestLength = ext.size();
            }
    return best;
}

// ------------------------------------------------------------------- files --
void AssetDatabase::setRoot(const fs::path& root) {
    std::error_code ec;
    fs::create_directories(root, ec);
    m_records.clear(); // of the previous root
    m_root = fs::weakly_canonical(fs::absolute(root), ec);
    refresh();
}

AssetGuid AssetDatabase::newGuid() {
    static std::mt19937_64 rng{std::random_device{}() ^ (static_cast<u64>(std::random_device{}()) << 32)};
    AssetGuid g = 0;
    while (g == 0) g = rng();
    return g;
}

AssetGuid AssetDatabase::readOrCreateMeta(const fs::path& file, const AssetImporter& importer) {
    fs::path meta = file;
    meta += ".meta";
    std::string text;
    if (readText(meta, text)) {
        auto j = nlohmann::json::parse(text, nullptr, false);
        AssetGuid g = 0;
        if (j.is_object() && j.contains("guid") && j["guid"].is_string() && fromHex(j["guid"].get<std::string>(), g) && g)
            return g;
        NOVA_CORE_WARN("Assets: invalid meta file '{}', regenerating", pathToUtf8(meta));
    }
    const AssetGuid g = newGuid();
    nlohmann::ordered_json j;
    j["guid"] = toHex(g);
    j["type"] = importer.type;
    std::string error;
    if (!writeFileWhole(meta, j.dump(2) + '\n', &error)) NOVA_CORE_WARN("Assets: {} (its GUID will change next time)", error);
    return g;
}

void AssetDatabase::refresh() {
    std::unordered_map<AssetGuid, fs::path> known; // where each asset was until now
    for (const AssetRecord& r : m_records) known.emplace(r.guid, r.path);
    m_records.clear();
    if (m_root.empty() || !fs::is_directory(m_root)) return;

    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(m_root, fs::directory_options::skip_permission_denied, ec);
         it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file()) continue;
        const fs::path& file = it->path();
        if (file.extension() == ".meta") continue;
        const AssetImporter* importer = importerFor(file);
        if (!importer) continue;

        AssetRecord r;
        r.guid = readOrCreateMeta(file, *importer);
        r.path = fs::path(file.lexically_relative(m_root).generic_u8string());
        r.type = importer->type;
        r.importer = importer;
        m_records.push_back(std::move(r));
    }
    std::sort(m_records.begin(), m_records.end(), [](const AssetRecord& a, const AssetRecord& b) { return a.path.u8string() < b.path.u8string(); });

    // Copied files that kept their .meta: one of them is the original, and the copies get a new
    // identity. The original is the one that was there before; between files seen for the first time,
    // the one with the shortest name ("wood.png", not "wood - Copy.png"), then the shortest path.
    auto isOriginalOver = [&](const AssetRecord& a, const AssetRecord& b) {
        if (auto it = known.find(a.guid); it != known.end() && (it->second == a.path) != (it->second == b.path)) return it->second == a.path;
        const size_t nameA = a.path.filename().u8string().size(), nameB = b.path.filename().u8string().size();
        return nameA != nameB ? nameA < nameB : a.path.u8string().size() < b.path.u8string().size();
    };
    std::unordered_map<AssetGuid, AssetRecord*> originals;
    for (AssetRecord& r : m_records)
        if (auto [it, first] = originals.emplace(r.guid, &r); !first && isOriginalOver(r, *it->second)) it->second = &r;
    for (AssetRecord& r : m_records) {
        if (originals.at(r.guid) == &r) continue;
        const fs::path file = absolutePath(r);
        fs::path meta = file;
        meta += ".meta";
        fs::remove(meta, ec);
        const AssetGuid shared = r.guid;
        r.guid = readOrCreateMeta(file, *r.importer);
        originals.emplace(r.guid, &r);
        NOVA_CORE_WARN("Assets: '{}' is a copy of '{}' with the same GUID, assigned a new one", genericPathToUtf8(r.path),
                       genericPathToUtf8(originals.at(shared)->path));
    }
    m_failed.clear();
}

const AssetRecord* AssetDatabase::find(AssetGuid guid) const {
    for (const AssetRecord& r : m_records)
        if (r.guid == guid) return &r;
    return nullptr;
}

AssetRecord* AssetDatabase::findMutable(AssetGuid guid) { return const_cast<AssetRecord*>(find(guid)); }

fs::path AssetDatabase::relative(const fs::path& path) const {
    if (!path.is_absolute()) return fs::path(path.lexically_normal().generic_u8string());
    std::error_code ec;
    const fs::path canonical = fs::weakly_canonical(path, ec);
    return fs::path(canonical.lexically_relative(m_root).generic_u8string());
}

const AssetRecord* AssetDatabase::findByPath(const fs::path& path) const {
    const fs::path rel = relative(path);
    for (const AssetRecord& r : m_records)
        if (r.path == rel) return &r;
    return nullptr;
}

std::optional<AssetGuid> AssetDatabase::import(const fs::path& file, const fs::path& folder, std::string* error) {
    auto fail = [&](std::string msg) -> std::optional<AssetGuid> {
        if (error) *error = std::move(msg);
        return std::nullopt;
    };
    std::error_code ec;
    if (!fs::is_regular_file(file, ec)) return fail("file not found: " + pathToUtf8(file));
    const AssetImporter* importer = importerFor(file);
    if (!importer) return fail("no importer for '" + pathToUtf8(file.filename()) + "'");
    if (m_root.empty()) return fail("the asset database has no root folder");

    const fs::path source = fs::weakly_canonical(fs::absolute(file), ec);
    fs::path destination = source;
    if (!isInside(source, m_root)) {
        const fs::path dir = m_root / folder;
        fs::create_directories(dir, ec);
        destination = dir / source.filename();
        if (!fs::copy_file(source, destination, fs::copy_options::overwrite_existing, ec))
            return fail("cannot copy to " + pathToUtf8(destination) + ": " + ec.message());
        if (importer->dependencies)
            for (const fs::path& dep : importer->dependencies(source)) {
                fs::path rel = dep.lexically_normal().lexically_relative(source.parent_path());
                if (rel.empty() || *rel.begin() == "..") rel = dep.filename();
                fs::create_directories((dir / rel).parent_path(), ec);
                if (!fs::copy_file(dep, dir / rel, fs::copy_options::overwrite_existing, ec))
                    NOVA_CORE_WARN("Assets: could not copy dependency '{}': {}", pathToUtf8(dep), ec.message());
            }
    }
    refresh();
    const AssetRecord* r = findByPath(destination);
    if (!r) return fail("import failed");
    NOVA_CORE_INFO("Assets: imported '{}' as {}", genericPathToUtf8(r->path), r->type);
    return r->guid;
}

// ----------------------------------------------------------------- loading --
const AssetData* AssetDatabase::load(AssetGuid guid) {
    if (auto it = m_loaded.find(guid); it != m_loaded.end()) return &it->second;
    if (m_failed.contains(guid)) return nullptr;
    const AssetRecord* r = find(guid);
    if (!r || !r->importer || !r->importer->load) return nullptr;

    AssetData data;
    if (!r->importer->load(*this, absolutePath(*r), data)) {
        NOVA_CORE_ERROR("Assets: failed to load '{}'{}", genericPathToUtf8(r->path), m_renderer ? "" : " (no renderer)");
        m_failed.insert(guid);
        return nullptr;
    }
    for (u32 i = 0; i < data.meshes.size(); ++i)
        if (data.meshes[i]) m_meshOwners[data.meshes[i].id] = {guid, i};
    for (u32 i = 0; i < data.textures.size(); ++i)
        if (data.textures[i]) m_textureOwners[data.textures[i].key()] = {guid, i};
    for (u32 i = 0; i < data.shaders.size(); ++i)
        if (data.shaders[i]) m_shaderOwners[data.shaders[i].id] = {guid, i};
    return &m_loaded.emplace(guid, std::move(data)).first->second;
}

void AssetDatabase::unload(AssetGuid guid) {
    m_loaded.erase(guid);
    m_failed.erase(guid);
    // Owner maps are kept: entities may still use the old resources and must keep saving them by GUID.
}

std::vector<Entity> AssetDatabase::instantiate(AssetGuid guid, Scene& scene, const GlobalPosition& position) {
    const AssetRecord* r = find(guid);
    if (!r || !canInstantiate(*r)) return {};
    const AssetData* data = load(guid);
    if (!data) return {};
    std::vector<Entity> entities = r->importer->instantiate(*this, *data, scene, position);
    for (Entity e : entities) {
        if (!e.valid()) continue;
        if (!e.has<PrefabInstanceComponent>()) e.add<PrefabInstanceComponent>();
        e.get<PrefabInstanceComponent>().asset = guid;
    }
    if (!entities.empty() && r->type == "Sound")
        if (auto* src = entities[0].tryGet<AudioSourceComponent>()) { // by reference: saved scenes find it again
            src->clip = makeRef(guid, 0);
            src->data = std::static_pointer_cast<const AudioClip>(data->payload);
            src->resolved = src->clip;
        }
    if (!entities.empty() && r->type == "Model") {
        entities[0].get<NameComponent>().name = pathToUtf8(r->path.stem()); // the root
        if (auto* anim = entities[0].tryGet<AnimatorComponent>()) { // its clip, by reference: saved scenes find it again
            anim->clip = makeRef(guid, 0);
            anim->resolved = anim->clip;
        }
        if (const ModelData* model = data->as<ModelData>()) // the skeletons too
            for (Entity e : entities)
                if (auto* sc = e.tryGet<SkinComponent>())
                    for (u32 k = 0; k < model->skins.size(); ++k)
                        if (model->skins[k] == sc->data) {
                            sc->skin = makeRef(guid, k);
                            sc->resolved = sc->skin;
                        }
    }
    return entities;
}

Scene::AnimationSource AssetDatabase::animationSource() {
    return [this](const std::string& ref) -> std::shared_ptr<const AnimationClip> {
        AssetGuid guid = 0;
        u32 index = 0;
        if (!parseRef(ref, guid, index)) return nullptr;
        const AssetData* data = load(guid);
        const ModelData* model = data ? data->as<ModelData>() : nullptr;
        const AssetRecord* r = find(guid);
        if (!model || !r || r->type != "Model" || index >= model->animations.size()) return nullptr;
        return model->animations[index];
    };
}

std::vector<std::string> AssetDatabase::animationNames(AssetGuid guid) {
    std::vector<std::string> names;
    const AssetRecord* r = find(guid);
    if (!r || r->type != "Model") return names;
    const AssetData* data = load(guid);
    if (const ModelData* model = data ? data->as<ModelData>() : nullptr)
        for (const auto& clip : model->animations) names.push_back(clip ? clip->name : std::string());
    return names;
}

Scene::SoundSource AssetDatabase::soundSource() {
    return [this](const std::string& ref) -> std::shared_ptr<const AudioClip> {
        AssetGuid guid = 0;
        u32 index = 0;
        if (!parseRef(ref, guid, index)) return nullptr;
        const AssetRecord* r = find(guid);
        if (!r || r->type != "Sound") return nullptr;
        const AssetData* data = load(guid);
        return data && data->payload ? std::static_pointer_cast<const AudioClip>(data->payload) : nullptr;
    };
}

Scene::SkinSource AssetDatabase::skinSource() {
    return [this](const std::string& ref) -> std::shared_ptr<const SkinData> {
        AssetGuid guid = 0;
        u32 index = 0;
        if (!parseRef(ref, guid, index)) return nullptr;
        const AssetRecord* r = find(guid);
        if (!r || r->type != "Model") return nullptr;
        const AssetData* data = load(guid);
        const ModelData* model = data ? data->as<ModelData>() : nullptr;
        if (!model || index >= model->skins.size()) return nullptr;
        return model->skins[index];
    };
}

// -------------------------------------------------------------- references --
std::string AssetDatabase::makeRef(AssetGuid guid, u32 index) {
    return std::string(kRefPrefix) + toHex(guid) + "#" + std::to_string(index);
}

bool AssetDatabase::parseRef(std::string_view ref, AssetGuid& guid, u32& index) {
    if (!ref.starts_with(kRefPrefix)) return false;
    ref.remove_prefix(kRefPrefix.size());
    index = 0;
    if (const size_t hash = ref.find('#'); hash != std::string_view::npos) {
        const std::string_view idx = ref.substr(hash + 1);
        auto [ptr, ec] = std::from_chars(idx.data(), idx.data() + idx.size(), index);
        if (ec != std::errc() || ptr != idx.data() + idx.size()) return false;
        ref = ref.substr(0, hash);
    }
    return fromHex(ref, guid) && guid != 0;
}

std::string AssetDatabase::meshRef(MeshHandle mesh) const {
    auto it = m_meshOwners.find(mesh.id);
    return it == m_meshOwners.end() ? std::string{} : makeRef(it->second.first, it->second.second);
}

std::string AssetDatabase::textureRef(rhi::TextureHandle texture) const {
    auto it = m_textureOwners.find(texture.key());
    return it == m_textureOwners.end() ? std::string{} : makeRef(it->second.first, it->second.second);
}

MeshHandle AssetDatabase::findMesh(std::string_view ref) {
    AssetGuid guid = 0;
    u32 index = 0;
    if (!parseRef(ref, guid, index)) return m_renderer ? m_renderer->findMesh(std::string(ref)) : MeshHandle{};
    const AssetData* data = load(guid);
    return data && index < data->meshes.size() ? data->meshes[index] : MeshHandle{};
}

rhi::TextureHandle AssetDatabase::findTexture(std::string_view ref) {
    AssetGuid guid = 0;
    u32 index = 0;
    if (!parseRef(ref, guid, index)) return {};
    const AssetData* data = load(guid);
    return data && index < data->textures.size() ? data->textures[index] : rhi::TextureHandle{};
}

std::string AssetDatabase::textureLabel(rhi::TextureHandle texture) const {
    auto it = m_textureOwners.find(texture.key());
    if (it == m_textureOwners.end()) return {};
    const AssetRecord* r = find(it->second.first);
    std::string label = r ? genericPathToUtf8(r->path) : makeRef(it->second.first);
    if (r && r->type != "Texture") label += " #" + std::to_string(it->second.second);
    return label;
}

std::string AssetDatabase::shaderRef(ShaderHandle shader) const {
    auto it = m_shaderOwners.find(shader.id);
    return it == m_shaderOwners.end() ? std::string{} : makeRef(it->second.first, it->second.second);
}

ShaderHandle AssetDatabase::findShader(std::string_view ref) {
    AssetGuid guid = 0;
    u32 index = 0;
    if (!parseRef(ref, guid, index)) return {};
    const AssetData* data = load(guid);
    return data && index < data->shaders.size() ? data->shaders[index] : ShaderHandle{};
}

std::string AssetDatabase::shaderLabel(ShaderHandle shader) const {
    auto it = m_shaderOwners.find(shader.id);
    if (it == m_shaderOwners.end()) return {};
    const AssetRecord* r = find(it->second.first);
    return r ? genericPathToUtf8(r->path) : makeRef(it->second.first);
}

SerializeOptions AssetDatabase::serializeOptions() {
    SerializeOptions o;
    o.meshName = [this](MeshHandle m) {
        std::string ref = meshRef(m);
        if (ref.empty() && m_renderer) ref = m_renderer->meshName(m);
        return ref;
    };
    o.findMesh = [this](const std::string& ref) { return findMesh(ref); };
    o.textureName = [this](rhi::TextureHandle t) { return textureRef(t); };
    o.findTexture = [this](const std::string& ref) { return findTexture(ref); };
    o.shaderName = [this](ShaderHandle s) { return shaderRef(s); };
    o.findShader = [this](const std::string& ref) { return findShader(ref); };
    return o;
}

// ----------------------------------------------------------------- prefabs --
std::optional<AssetGuid> AssetDatabase::createPrefab(const std::vector<Entity>& entities, const fs::path& file,
                                                     std::string* error) {
    auto fail = [&](std::string msg) -> std::optional<AssetGuid> {
        if (error) *error = std::move(msg);
        return std::nullopt;
    };
    if (entities.empty()) return fail("nothing to save");
    if (m_root.empty()) return fail("the asset database has no root folder");
    fs::path path = file.is_absolute() ? file : m_root / file;
    if (!lower(pathToUtf8(path.filename())).ends_with(".prefab.json")) path += ".prefab.json";

    std::error_code ec;
    if (path.has_parent_path()) fs::create_directories(path.parent_path(), ec);
    if (std::string reason; !writeFileWhole(path, serializePrefab(entities, serializeOptions()) + '\n', &reason)) return fail(reason);
    refresh();
    const AssetRecord* r = findByPath(path);
    if (!r) return fail("the prefab is outside the asset folder");
    unload(r->guid); // overwritten: reload next time
    return r->guid;
}

} // namespace nova

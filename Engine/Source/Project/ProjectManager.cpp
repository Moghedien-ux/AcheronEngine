#include <Acheron/Project/ProjectManager.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/ECS/Components.h>
#include <Acheron/Scene/SceneSerializer.h>
#include <Acheron/Scripting/ConduitGraph.h>
#include <Acheron/Shaders/PrismGraph.h>
#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <sstream>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <shellapi.h>

namespace acheron
{
    namespace
    {
        namespace fs = std::filesystem;

        std::string toLowerStr(std::string s)
        {
            for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        std::string escapeJson(const std::string& s)
        {
            std::string out;
            out.reserve(s.size() + 8);
            for (char c : s)
            {
                if (c == '\\') out += "\\\\";
                else if (c == '"') out += "\\\"";
                else if (c == '\n') out += "\\n";
                else if (c == '\r') out += "\\r";
                else if (c == '\t') out += "\\t";
                else out.push_back(c);
            }
            return out;
        }

        fs::path getExecutablePath()
        {
            char buf[MAX_PATH]{};
            const DWORD len = GetModuleFileNameA(nullptr, buf, MAX_PATH);
            if (len > 0 && len < MAX_PATH) return fs::path(buf);
            return {};
        }

        fs::path findEngineRootDir()
        {
            std::error_code ec;
            fs::path cur = fs::current_path(ec);
            if (fs::exists(cur / "Shaders", ec)) return cur;

            fs::path exeDir = getExecutablePath().parent_path();
            for (int i = 0; i < 4 && !exeDir.empty(); ++i)
            {
                if (fs::exists(exeDir / "Shaders", ec)) return exeDir;
                exeDir = exeDir.parent_path();
            }
            return cur;
        }

        std::string sanitizeFileName(const std::string& raw)
        {
            std::string out;
            out.reserve(raw.size());
            for (char c : raw)
            {
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-' || c == '.')
                    out.push_back(c);
                else if (c == ' ')
                    out.push_back('_');
            }
            return out.empty() ? "NewAsset" : out;
        }

        void serializeEntityJson(
            std::ostringstream& out,
            const Scene& scene,
            const AssetManager& assets,
            ecs::EntityId e,
            const Vec3& rootOrigin,
            bool isRoot,
            int indent)
        {
            const std::string pad(static_cast<usize>(indent), ' ');
            const auto& reg = scene.registry();

            out << pad << "{\n";
            if (const auto* tag = reg.tryGet<ecs::TagComponent>(e))
            {
                out << pad << "  \"name\": \"" << escapeJson(tag->name) << "\",\n";
                out << pad << "  \"tag\": \"" << escapeJson(tag->tag) << "\",\n";
                out << pad << "  \"active\": " << (tag->active ? "true" : "false") << ",\n";
            }

            if (const auto* tr = reg.tryGet<ecs::TransformComponent>(e))
            {
                const Vec3 pos = isRoot ? Vec3::zero() : (tr->position - rootOrigin);
                out << pad << "  \"position\": [" << pos.x << ", " << pos.y << ", " << pos.z << "],\n";
                out << pad << "  \"rotation\": [" << tr->rotation.x << ", " << tr->rotation.y << ", " << tr->rotation.z << ", " << tr->rotation.w << "],\n";
                out << pad << "  \"scale\": [" << tr->scale.x << ", " << tr->scale.y << ", " << tr->scale.z << "],\n";
            }

            if (const auto* mr = reg.tryGet<ecs::MeshRendererComponent>(e))
            {
                const auto* mat = assets.getMaterial(mr->material);
                out << pad << "  \"mesh\": {\n";
                out << pad << "    \"meshName\": \"" << escapeJson(mr->meshName) << "\",\n";
                out << pad << "    \"materialName\": \"" << escapeJson(mat ? mat->name : mr->materialName) << "\",\n";
                out << pad << "    \"useSubmeshMaterials\": " << (mr->useMeshSubmeshMaterials ? "true" : "false") << ",\n";
                out << pad << "    \"castShadows\": " << (mr->castShadows ? "true" : "false") << ",\n";
                out << pad << "    \"tint\": [" << mr->colorTint.x << ", " << mr->colorTint.y << ", " << mr->colorTint.z << ", " << mr->colorTint.w << "]\n";
                out << pad << "  },\n";
            }

            if (const auto* lgt = reg.tryGet<ecs::LightComponent>(e))
            {
                out << pad << "  \"light\": {\n";
                out << pad << "    \"type\": " << static_cast<int>(lgt->type) << ",\n";
                out << pad << "    \"color\": [" << lgt->color.x << ", " << lgt->color.y << ", " << lgt->color.z << "],\n";
                out << pad << "    \"intensity\": " << lgt->intensity << ",\n";
                out << pad << "    \"range\": " << lgt->range << ",\n";
                out << pad << "    \"enabled\": " << (lgt->enabled ? "true" : "false") << "\n";
                out << pad << "  },\n";
            }

            if (const auto* col = reg.tryGet<ecs::ColliderComponent>(e))
            {
                out << pad << "  \"collider\": {\n";
                out << pad << "    \"shape\": " << static_cast<int>(col->shape) << ",\n";
                out << pad << "    \"halfExtents\": [" << col->halfExtents.x << ", " << col->halfExtents.y << ", " << col->halfExtents.z << "],\n";
                out << pad << "    \"radius\": " << col->radius << ",\n";
                out << pad << "    \"height\": " << col->height << ",\n";
                out << pad << "    \"offset\": [" << col->offset.x << ", " << col->offset.y << ", " << col->offset.z << "]\n";
                out << pad << "  },\n";
            }

            if (const auto* rb = reg.tryGet<ecs::RigidBodyComponent>(e))
            {
                out << pad << "  \"rigidBody\": {\n";
                out << pad << "    \"type\": " << static_cast<int>(rb->type) << ",\n";
                out << pad << "    \"mass\": " << rb->mass << ",\n";
                out << pad << "    \"useGravity\": " << (rb->useGravity ? "true" : "false") << "\n";
                out << pad << "  },\n";
            }

            if (const auto* em = reg.tryGet<ecs::EmberEmitterComponent>(e))
            {
                out << pad << "  \"ember\": {\n";
                out << pad << "    \"preset\": " << static_cast<int>(em->settings.preset) << ",\n";
                out << pad << "    \"emitRate\": " << em->settings.emitRate << ",\n";
                out << pad << "    \"localOffset\": [" << em->settings.localOffset.x << ", " << em->settings.localOffset.y << ", " << em->settings.localOffset.z << "]\n";
                out << pad << "  },\n";
            }

            if (const auto* beh = reg.tryGet<ecs::BehaviorComponent>(e))
            {
                out << pad << "  \"behavior\": {\n";
                out << pad << "    \"type\": " << static_cast<int>(beh->type) << ",\n";
                out << pad << "    \"speed\": " << beh->speed << ",\n";
                out << pad << "    \"amplitude\": " << beh->amplitude << "\n";
                out << pad << "  },\n";
            }

            if (const auto* vc = reg.tryGet<ecs::VesselComponent>(e); vc && !vc->className.empty())
            {
                out << pad << "  \"vesselClass\": \"" << escapeJson(vc->className) << "\",\n";
            }

            if (const auto* sc = reg.tryGet<ecs::ScriptComponent>(e); sc && !sc->scriptPath.empty())
            {
                out << pad << "  \"scriptPath\": \"" << escapeJson(sc->scriptPath) << "\",\n";
            }

            out << pad << "  \"children\": [";
            const auto* tr = reg.tryGet<ecs::TransformComponent>(e);
            if (tr && !tr->children.empty())
            {
                out << "\n";
                for (usize i = 0; i < tr->children.size(); ++i)
                {
                    if (reg.isAlive(tr->children[i]))
                    {
                        serializeEntityJson(out, scene, assets, tr->children[i], Vec3::zero(), false, indent + 4);
                        if (i + 1 < tr->children.size()) out << ",";
                        out << "\n";
                    }
                }
                out << pad << "  ";
            }
            out << "]\n";
            out << pad << "}";
        }

        ecs::EntityId deserializeEntityJson(
            const JsonValue& node,
            Scene& scene,
            AssetManager& assets,
            ecs::EntityId parent,
            const Vec3& spawnOffset,
            bool isRoot)
        {
            if (!node.isObject()) return ecs::kNullEntity;

            const std::string name = node.contains("name") ? node["name"].asString() : "PrefabInstance";
            const ecs::EntityId e = scene.createEntity(name);
            auto& reg = scene.registry();

            if (auto* tag = reg.tryGet<ecs::TagComponent>(e))
            {
                if (node.contains("tag")) tag->tag = node["tag"].asString();
                if (node.contains("active")) tag->active = node["active"].asBool(true);
            }

            if (auto* tr = reg.tryGet<ecs::TransformComponent>(e))
            {
                if (node.contains("position") && node["position"].size() >= 3)
                {
                    tr->position = { node["position"][0].asFloat(), node["position"][1].asFloat(), node["position"][2].asFloat() };
                }
                if (isRoot) tr->position += spawnOffset;

                if (node.contains("rotation") && node["rotation"].size() >= 4)
                {
                    tr->rotation = Quat{ node["rotation"][0].asFloat(), node["rotation"][1].asFloat(),
                                         node["rotation"][2].asFloat(), node["rotation"][3].asFloat(1.0f) }.normalized();
                }
                if (node.contains("scale") && node["scale"].size() >= 3)
                {
                    tr->scale = { node["scale"][0].asFloat(1.0f), node["scale"][1].asFloat(1.0f), node["scale"][2].asFloat(1.0f) };
                }
            }

            if (parent.isValid()) scene.setParent(e, parent);

            if (node.contains("mesh") && node["mesh"].isObject())
            {
                const auto& m = node["mesh"];
                auto& mr = reg.emplace<ecs::MeshRendererComponent>(e);
                mr.meshName = m["meshName"].asString();
                mr.materialName = m["materialName"].asString();
                mr.mesh = assets.findMesh(mr.meshName);
                mr.material = assets.findMaterial(mr.materialName);
                mr.useMeshSubmeshMaterials = m["useSubmeshMaterials"].asBool(true);
                mr.castShadows = m["castShadows"].asBool(true);
                if (m.contains("tint") && m["tint"].size() >= 4)
                {
                    mr.colorTint = { m["tint"][0].asFloat(1.0f), m["tint"][1].asFloat(1.0f),
                                     m["tint"][2].asFloat(1.0f), m["tint"][3].asFloat(1.0f) };
                }
            }

            if (node.contains("light") && node["light"].isObject())
            {
                const auto& l = node["light"];
                auto& lgt = reg.emplace<ecs::LightComponent>(e);
                lgt.type = static_cast<ecs::LightType>(l["type"].asInt(1));
                if (l.contains("color") && l["color"].size() >= 3)
                    lgt.color = { l["color"][0].asFloat(1.0f), l["color"][1].asFloat(1.0f), l["color"][2].asFloat(1.0f) };
                lgt.intensity = l["intensity"].asFloat(6.0f);
                lgt.range     = l["range"].asFloat(14.0f);
                lgt.enabled   = l["enabled"].asBool(true);
            }

            if (node.contains("collider") && node["collider"].isObject())
            {
                const auto& c = node["collider"];
                auto& col = reg.emplace<ecs::ColliderComponent>(e);
                col.shape = static_cast<ecs::ColliderShape>(c["shape"].asInt(0));
                if (c.contains("halfExtents") && c["halfExtents"].size() >= 3)
                    col.halfExtents = { c["halfExtents"][0].asFloat(0.5f), c["halfExtents"][1].asFloat(0.5f), c["halfExtents"][2].asFloat(0.5f) };
                col.radius = c["radius"].asFloat(0.5f);
                col.height = c["height"].asFloat(1.0f);
                if (c.contains("offset") && c["offset"].size() >= 3)
                    col.offset = { c["offset"][0].asFloat(), c["offset"][1].asFloat(), c["offset"][2].asFloat() };
            }

            if (node.contains("rigidBody") && node["rigidBody"].isObject())
            {
                const auto& r = node["rigidBody"];
                auto& rb = reg.emplace<ecs::RigidBodyComponent>(e);
                rb.setType(static_cast<ecs::BodyType>(r["type"].asInt(0)));
                rb.setMass(r["mass"].asFloat(1.0f));
                rb.useGravity = r["useGravity"].asBool(true);
            }

            if (node.contains("ember") && node["ember"].isObject())
            {
                const auto& em = node["ember"];
                auto& ec = reg.emplace<ecs::EmberEmitterComponent>(e);
                ec.settings = EmberEmitterSettings::fromPreset(static_cast<EmberPreset>(em["preset"].asInt(0)));
                if (em.contains("emitRate")) ec.settings.emitRate = em["emitRate"].asFloat(ec.settings.emitRate);
                if (em.contains("localOffset") && em["localOffset"].size() >= 3)
                    ec.settings.localOffset = { em["localOffset"][0].asFloat(), em["localOffset"][1].asFloat(), em["localOffset"][2].asFloat() };
            }

            if (node.contains("behavior") && node["behavior"].isObject())
            {
                const auto& b = node["behavior"];
                auto& beh = reg.emplace<ecs::BehaviorComponent>(e);
                beh.type      = static_cast<ecs::BehaviorType>(b["type"].asInt(0));
                beh.speed     = b["speed"].asFloat(1.0f);
                beh.amplitude = b["amplitude"].asFloat(0.5f);
            }

            if (node.contains("vesselClass") && node["vesselClass"].isString())
            {
                const std::string cls = node["vesselClass"].asString();
                if (!cls.empty())
                {
                    auto& vc = reg.emplace<ecs::VesselComponent>(e);
                    vc.instantiate(cls, e);
                }
            }

            if (node.contains("scriptPath") && node["scriptPath"].isString())
            {
                const std::string sp = node["scriptPath"].asString();
                if (!sp.empty())
                {
                    auto& sc = reg.emplace<ecs::ScriptComponent>(e);
                    sc.scriptPath = sp;
                    sc.enabled    = true;
                }
            }

            if (node.contains("children") && node["children"].isArray())
            {
                for (const auto& ch : node["children"].asArray())
                {
                    deserializeEntityJson(ch, scene, assets, e, Vec3::zero(), false);
                }
            }

            return e;
        }
    }

    Result<void> ProjectManager::initializeDefaultWorkspace(const fs::path& baseDir)
    {
        const fs::path root = baseDir.empty() ? (findEngineRootDir() / "Projects" / "CitadelProject") : baseDir;
        return openProject(root);
    }

    Result<void> ProjectManager::openProject(const fs::path& projectRoot)
    {
        std::error_code ec;
        fs::create_directories(projectRoot / "Content" / "Realms",    ec);
        fs::create_directories(projectRoot / "Content" / "Scripts",   ec);
        fs::create_directories(projectRoot / "Content" / "Materials", ec);
        fs::create_directories(projectRoot / "Content" / "Prefabs",   ec);
        fs::create_directories(projectRoot / "Content" / "Conduits",  ec);
        fs::create_directories(projectRoot / "Content" / "Shaders",   ec);
        fs::create_directories(projectRoot / "Content" / "Models",    ec);
        fs::create_directories(projectRoot / "Content" / "Textures",  ec);
        fs::create_directories(projectRoot / "Source",                ec);
        if (ec) return std::unexpected("Failed to create project workspace directories: " + ec.message());

        m_info.rootDir      = fs::weakly_canonical(projectRoot, ec);
        if (ec) m_info.rootDir = projectRoot;
        m_info.name         = m_info.rootDir.filename().string();
        if (m_info.name.empty()) m_info.name = "CitadelProject";
        m_info.contentDir   = m_info.rootDir / "Content";
        m_info.scriptsDir   = m_info.contentDir / "Scripts";
        m_info.materialsDir = m_info.contentDir / "Materials";
        m_info.prefabsDir   = m_info.contentDir / "Prefabs";
        m_info.conduitsDir  = m_info.contentDir / "Conduits";
        m_info.shadersDir   = m_info.contentDir / "Shaders";
        m_info.realmsDir    = m_info.contentDir / "Realms";
        m_info.sourceDir    = m_info.rootDir / "Source";

        const fs::path projFile = m_info.rootDir / (m_info.name + ".achproj");
        if (!fs::exists(projFile, ec))
        {
            std::ostringstream out;
            out << "{\n"
                << "  \"name\": \"" << escapeJson(m_info.name) << "\",\n"
                << "  \"version\": \"1.0.0\",\n"
                << "  \"engineVersion\": \"6.0.0\",\n"
                << "  \"startupScene\": \"Content/Realms/CitadelHighland.achscene\",\n"
                << "  \"raytracingDefault\": true\n"
                << "}\n";
            (void)writeTextFile(projFile, out.str());
        }
        else if (auto text = readTextFile(projFile))
        {
            if (auto json = JsonValue::parse(*text); json && json->isObject())
            {
                if (json->contains("name")) m_info.name = (*json)["name"].asString();
                if (json->contains("version")) m_info.version = (*json)["version"].asString();
                if (json->contains("startupScene")) m_info.startupScene = (*json)["startupScene"].asString();
            }
        }

        seedStarterAssets();
        ACH_LOG_INFO("Project", "Opened workspace '{}' at '{}'.", m_info.name, m_info.rootDir.string());
        return {};
    }

    void ProjectManager::seedStarterAssets()
    {
        std::error_code ec;

        // 1. Starter AcheronScript (.achs): BrazierFlicker.achs
        const fs::path brazierScript = m_info.scriptsDir / "BrazierFlicker.achs";
        if (!fs::exists(brazierScript, ec))
        {
            (void)writeTextFile(brazierScript,
R"(// AcheronScript (.achs) — Dynamic Brazier Firelight Flicker & Ember Sparks
// Hot-reloads automatically when saved in Script Studio (Ctrl+S)!

var baseIntensity = 22.0;
var seed = 0.0;

fn onStart() {
    seed = getPosX() * 1.7 + getPosZ() * 2.3;
    log("BrazierFlicker initialized on entity!");
}

fn onUpdate(dt) {
    var t = time() + seed;
    var wave1 = sin(t * 7.3) * 0.55;
    var wave2 = sin(t * 16.4 + 1.2) * 0.30;
    var wave3 = cos(t * 27.1) * 0.15;
    var flicker = 1.0 + (wave1 + wave2 + wave3) * 0.24;

    setLightIntensity(baseIntensity * flicker);
    setLightColor(1.0, 0.44 + flicker * 0.10, 0.11 + flicker * 0.03);
}
)");
        }

        // 2. Starter AcheronScript (.achs): ObeliskPulse.achs
        const fs::path obeliskScript = m_info.scriptsDir / "ObeliskPulse.achs";
        if (!fs::exists(obeliskScript, ec))
        {
            (void)writeTextFile(obeliskScript,
R"(// AcheronScript (.achs) — Runic Obelisk Proximity Resonance
// Pulses luminous energy and rewards nearby explorers with ember bursts!

var triggered = 0.0;
var cooldown = 0.0;

fn onStart() {
    log("Runic Obelisk resonance active.");
}

fn onUpdate(dt) {
    var d = distToPlayer();
    var pulse = 0.72 + 0.28 * sin(time() * 3.2);
    setColorTint(0.75 + pulse * 0.35, 0.90 + pulse * 0.20, 1.15, 1.0);

    if (cooldown > 0.0) {
        cooldown = cooldown - dt;
    }

    if (d < 5.2 && cooldown <= 0.0) {
        burstParticles(28);
        playSound("powerup", 0.75);
        addScore(50);
        showBanner("Runic Obelisk Resonates! +50 Aether Score");
        cooldown = 6.0;
    }
}
)");
        }

        // 3. Starter AcheronScript (.achs): OrbitalSentry.achs
        const fs::path sentryScript = m_info.scriptsDir / "OrbitalSentry.achs";
        if (!fs::exists(sentryScript, ec))
        {
            (void)writeTextFile(sentryScript,
R"(// AcheronScript (.achs) — Autonomous Levitating Orbital Relic / Sentry
// Attach to any mesh entity in the Inspector to make it smoothly orbit its start point!

var originX = 0.0;
var originY = 0.0;
var originZ = 0.0;
var radius = 2.4;
var speed = 1.4;

fn onStart() {
    originX = getPosX();
    originY = getPosY();
    originZ = getPosZ();
}

fn onUpdate(dt) {
    var a = time() * speed;
    var x = originX + cos(a) * radius;
    var y = originY + sin(a * 2.0) * 0.45;
    var z = originZ + sin(a) * radius;
    setPos(x, y, z);
    rotate(0.0, 95.0 * dt, 0.0);
}
)");
        }

        // 4. Starter Material Assets (.achmat)
        const fs::path solarGoldMat = m_info.materialsDir / "SolarGold.achmat";
        if (!fs::exists(solarGoldMat, ec))
        {
            Material m{};
            m.name = "SolarGold";
            m.baseColor = { 1.0f, 0.80f, 0.32f, 1.0f };
            m.metallic = 1.0f;
            m.roughness = 0.16f;
            m.clearcoat = 0.75f;
            m.clearcoatRoughness = 0.06f;
            m.albedoTexName = "BrushedMetal_Albedo";
            m.normalTexName = "BrushedMetal_Normal";
            m.mrTexName = "BrushedMetal_MR";
            m.uvTiling = { 2.0f, 2.0f };
            (void)saveMaterialAsset(m, solarGoldMat);
        }

        const fs::path aetherObsidianMat = m_info.materialsDir / "AetherObsidian.achmat";
        if (!fs::exists(aetherObsidianMat, ec))
        {
            Material m{};
            m.name = "AetherObsidian";
            m.baseColor = { 0.14f, 0.18f, 0.26f, 1.0f };
            m.metallic = 0.62f;
            m.roughness = 0.24f;
            m.clearcoat = 0.90f;
            m.clearcoatRoughness = 0.08f;
            m.emissiveColor = { 0.14f, 0.85f, 1.0f };
            m.emissiveStrength = 1.4f;
            m.albedoTexName = "HexTech_Albedo";
            m.normalTexName = "HexTech_Normal";
            m.mrTexName = "White";
            m.uvTiling = { 2.0f, 2.0f };
            (void)saveMaterialAsset(m, aetherObsidianMat);
        }

        // 5. Starter Prefab Asset (.achprefab): FireBrazier.achprefab
        const fs::path brazierPrefab = m_info.prefabsDir / "FireBrazier.achprefab";
        if (!fs::exists(brazierPrefab, ec))
        {
            (void)writeTextFile(brazierPrefab,
R"({
  "format": "AcheronPrefab",
  "version": 1,
  "root": {
    "name": "Sacred_FireBrazier",
    "tag": "Prop",
    "active": true,
    "position": [0.0, 0.0, 0.0],
    "rotation": [0.0, 0.0, 0.0, 1.0],
    "scale": [1.0, 1.0, 1.0],
    "mesh": {
      "meshName": "BrazierStand",
      "materialName": "ForgedIron",
      "useSubmeshMaterials": true,
      "castShadows": true,
      "tint": [1.0, 1.0, 1.0, 1.0]
    },
    "light": {
      "type": 1,
      "color": [1.0, 0.52, 0.16],
      "intensity": 20.0,
      "range": 13.5,
      "enabled": true
    },
    "ember": {
      "preset": 0,
      "emitRate": 45.0,
      "localOffset": [0.0, 1.42, 0.0]
    },
    "collider": {
      "shape": 0,
      "halfExtents": [0.45, 0.72, 0.45],
      "radius": 0.45,
      "height": 1.4,
      "offset": [0.0, 0.72, 0.0]
    },
    "children": []
  }
}
)");
        }

        // 6. Starter Conduit Visual Script (.achconduit) & Prism Shader Graph (.achprism)
        const fs::path altarConduit = m_info.conduitsDir / "ProximityAltarPulse.achconduit";
        if (!fs::exists(altarConduit, ec))
        {
            const ConduitGraph preset = ConduitGraph::createProximityAltarPreset();
            (void)preset.saveToFile(altarConduit.string());
        }

        const fs::path holoPrism = m_info.shadersDir / "HoloShield.achprism";
        if (!fs::exists(holoPrism, ec))
        {
            const PrismGraph preset = PrismGraph::createHoloShieldPreset();
            (void)preset.saveToFile(holoPrism.string());
        }
    }

    ContentAssetKind ProjectManager::classifyPath(const fs::path& p)
    {
        std::error_code ec;
        if (fs::is_directory(p, ec)) return ContentAssetKind::Folder;
        const std::string ext = toLowerStr(p.extension().string());
        if (ext == ".achscene")   return ContentAssetKind::Scene;
        if (ext == ".achs")       return ContentAssetKind::Script;
        if (ext == ".achmat")     return ContentAssetKind::Material;
        if (ext == ".achprefab")  return ContentAssetKind::Prefab;
        if (ext == ".achconduit") return ContentAssetKind::Conduit;
        if (ext == ".achprism")   return ContentAssetKind::PrismShader;
        if (ext == ".glb" || ext == ".gltf" || ext == ".obj") return ContentAssetKind::Mesh;
        if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".tga") return ContentAssetKind::Texture;
        if (ext == ".h" || ext == ".hpp" || ext == ".cpp") return ContentAssetKind::CppSource;
        if (ext == ".achproj")    return ContentAssetKind::Project;
        return ContentAssetKind::Unknown;
    }

    const char* ProjectManager::assetKindLabel(ContentAssetKind kind) noexcept
    {
        switch (kind)
        {
            case ContentAssetKind::Folder:      return "FOLDER";
            case ContentAssetKind::Scene:       return "REALM";
            case ContentAssetKind::Script:      return "SCRIPT";
            case ContentAssetKind::Material:    return "MAT";
            case ContentAssetKind::Prefab:      return "PREFAB";
            case ContentAssetKind::Conduit:     return "CONDUIT";
            case ContentAssetKind::PrismShader: return "PRISM";
            case ContentAssetKind::Mesh:        return "MESH";
            case ContentAssetKind::Texture:     return "TEX";
            case ContentAssetKind::CppSource:   return "C++";
            case ContentAssetKind::Project:     return "PROJ";
            default:                            return "FILE";
        }
    }

    std::vector<ContentEntry> ProjectManager::listDirectory(const fs::path& dir) const
    {
        std::vector<ContentEntry> out;
        std::error_code ec;
        if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) return out;

        for (const auto& entry : fs::directory_iterator(dir, ec))
        {
            if (ec) break;
            const fs::path p = entry.path();
            ContentEntry ce{};
            ce.name         = p.filename().string();
            ce.fullPath     = p.string();
            ce.relativePath = makeProjectRelative(p);
            ce.kind         = classifyPath(p);
            ce.sizeBytes    = (ce.kind == ContentAssetKind::Folder) ? 0ull : static_cast<u64>(entry.file_size(ec));
            out.push_back(std::move(ce));
        }

        std::sort(out.begin(), out.end(), [](const ContentEntry& a, const ContentEntry& b) {
            const bool aDir = (a.kind == ContentAssetKind::Folder);
            const bool bDir = (b.kind == ContentAssetKind::Folder);
            if (aDir != bDir) return aDir > bDir;
            return toLowerStr(a.name) < toLowerStr(b.name);
        });
        return out;
    }

    std::vector<ContentEntry> ProjectManager::listFilesWithExtension(const std::string& extLower) const
    {
        std::vector<ContentEntry> out;
        std::error_code ec;
        if (m_info.rootDir.empty() || !fs::exists(m_info.rootDir, ec)) return out;

        const std::string wanted = toLowerStr(extLower);
        for (const auto& entry : fs::recursive_directory_iterator(m_info.rootDir, ec))
        {
            if (ec || entry.is_directory(ec)) continue;
            const fs::path p = entry.path();
            if (toLowerStr(p.extension().string()) == wanted)
            {
                ContentEntry ce{};
                ce.name         = p.filename().string();
                ce.fullPath     = p.string();
                ce.relativePath = makeProjectRelative(p);
                ce.kind         = classifyPath(p);
                ce.sizeBytes    = static_cast<u64>(entry.file_size(ec));
                out.push_back(std::move(ce));
            }
        }
        std::sort(out.begin(), out.end(), [](const ContentEntry& a, const ContentEntry& b) {
            return toLowerStr(a.relativePath) < toLowerStr(b.relativePath);
        });
        return out;
    }

    Result<fs::path> ProjectManager::createFolder(const fs::path& parentDir, const std::string& folderName)
    {
        std::error_code ec;
        const fs::path dest = parentDir / sanitizeFileName(folderName);
        fs::create_directories(dest, ec);
        if (ec) return std::unexpected("Could not create folder: " + ec.message());
        return dest;
    }

    Result<fs::path> ProjectManager::createScript(const fs::path& dir, const std::string& baseName, const std::string& sourceOverride)
    {
        std::string clean = sanitizeFileName(baseName);
        if (toLowerStr(fs::path(clean).extension().string()) != ".achs") clean += ".achs";

        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path fullPath = dir / clean;

        const std::string body = sourceOverride.empty()
            ? ("// AcheronScript (.achs) — " + clean + "\n"
               "// Edit in Script Studio and press Ctrl+S to hot-reload live!\n\n"
               "var speed = 45.0;\n\n"
               "fn onStart() {\n"
               "    log(\"" + clean + " started!\");\n"
               "}\n\n"
               "fn onUpdate(dt) {\n"
               "    rotate(0.0, speed * dt, 0.0);\n"
               "}\n")
            : sourceOverride;

        auto wr = writeTextFile(fullPath, body);
        if (!wr) return std::unexpected(wr.error());
        ACH_LOG_INFO("Project", "Created AcheronScript '{}'.", makeProjectRelative(fullPath));
        return fullPath;
    }

    Result<void> ProjectManager::renameEntry(const fs::path& oldPath, const std::string& newName)
    {
        std::error_code ec;
        const fs::path dest = oldPath.parent_path() / sanitizeFileName(newName);
        fs::rename(oldPath, dest, ec);
        if (ec) return std::unexpected("Rename failed: " + ec.message());
        return {};
    }

    Result<void> ProjectManager::deleteEntry(const fs::path& targetPath)
    {
        std::error_code ec;
        fs::remove_all(targetPath, ec);
        if (ec) return std::unexpected("Delete failed: " + ec.message());
        return {};
    }

    Result<fs::path> ProjectManager::importExternalFile(const fs::path& sourceFile, const fs::path& destDir)
    {
        std::error_code ec;
        if (!fs::exists(sourceFile, ec)) return std::unexpected("Source file not found: " + sourceFile.string());
        fs::create_directories(destDir, ec);
        const fs::path dest = destDir / sourceFile.filename();
        fs::copy_file(sourceFile, dest, fs::copy_options::overwrite_existing, ec);
        if (ec) return std::unexpected("File import copy failed: " + ec.message());
        return dest;
    }

    void ProjectManager::revealInExplorer(const fs::path& targetPath) const
    {
        std::error_code ec;
        if (fs::is_directory(targetPath, ec))
        {
            ShellExecuteA(nullptr, "open", targetPath.string().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        else
        {
            const std::string arg = "/select,\"" + targetPath.string() + "\"";
            ShellExecuteA(nullptr, "open", "explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
        }
    }

    Result<std::string> ProjectManager::readTextFile(const fs::path& filePath) const
    {
        std::ifstream in(filePath, std::ios::binary);
        if (!in.is_open()) return std::unexpected("Cannot open file for reading: " + filePath.string());
        std::ostringstream ss;
        ss << in.rdbuf();
        return ss.str();
    }

    Result<void> ProjectManager::writeTextFile(const fs::path& filePath, const std::string& content) const
    {
        std::error_code ec;
        if (filePath.has_parent_path()) fs::create_directories(filePath.parent_path(), ec);
        std::ofstream out(filePath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) return std::unexpected("Cannot open file for writing: " + filePath.string());
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
        return {};
    }

    Result<void> ProjectManager::saveMaterialAsset(const Material& m, const fs::path& filePath) const
    {
        std::ostringstream out;
        out << std::fixed << std::setprecision(4);
        out << "{\n"
            << "  \"format\": \"AcheronMaterial\",\n"
            << "  \"version\": 2,\n"
            << "  \"name\": \"" << escapeJson(m.name) << "\",\n"
            << "  \"shadingModel\": " << static_cast<int>(m.shadingModel) << ",\n"
            << "  \"baseColor\": [" << m.baseColor.x << ", " << m.baseColor.y << ", " << m.baseColor.z << ", " << m.baseColor.w << "],\n"
            << "  \"metallic\": " << m.metallic << ",\n"
            << "  \"roughness\": " << m.roughness << ",\n"
            << "  \"ao\": " << m.ao << ",\n"
            << "  \"normalStrength\": " << m.normalStrength << ",\n"
            << "  \"clearcoat\": " << m.clearcoat << ",\n"
            << "  \"clearcoatRoughness\": " << m.clearcoatRoughness << ",\n"
            << "  \"emissiveColor\": [" << m.emissiveColor.x << ", " << m.emissiveColor.y << ", " << m.emissiveColor.z << "],\n"
            << "  \"emissiveStrength\": " << m.emissiveStrength << ",\n"
            << "  \"subsurfaceStrength\": " << m.subsurfaceStrength << ",\n"
            << "  \"windStrength\": " << m.windStrength << ",\n"
            << "  \"alphaCutoff\": " << m.alphaCutoff << ",\n"
            << "  \"toonSteps\": " << m.toonSteps << ",\n"
            << "  \"toonSmoothness\": " << m.toonSmoothness << ",\n"
            << "  \"shadowTint\": [" << m.shadowTint.x << ", " << m.shadowTint.y << ", " << m.shadowTint.z << "],\n"
            << "  \"rimColor\": [" << m.rimColor.x << ", " << m.rimColor.y << ", " << m.rimColor.z << "],\n"
            << "  \"rimStrength\": " << m.rimStrength << ",\n"
            << "  \"outlineWidth\": " << m.outlineWidth << ",\n"
            << "  \"outlineColor\": [" << m.outlineColor.x << ", " << m.outlineColor.y << ", " << m.outlineColor.z << "],\n"
            << "  \"foliageTranslucency\": " << m.foliageTranslucency << ",\n"
            << "  \"uvTiling\": [" << m.uvTiling.x << ", " << m.uvTiling.y << "],\n"
            << "  \"uvOffset\": [" << m.uvOffset.x << ", " << m.uvOffset.y << "],\n"
            << "  \"albedoTexName\": \"" << escapeJson(m.albedoTexName) << "\",\n"
            << "  \"normalTexName\": \"" << escapeJson(m.normalTexName) << "\",\n"
            << "  \"mrTexName\": \"" << escapeJson(m.mrTexName) << "\",\n"
            << "  \"prismShaderName\": \"" << escapeJson(m.prismShaderName) << "\",\n"
            << "  \"isRefractive\": " << (m.isRefractive ? "true" : "false") << ",\n"
            << "  \"doubleSided\": " << (m.doubleSided ? "true" : "false") << "\n"
            << "}\n";
        return writeTextFile(filePath, out.str());
    }

    Result<MaterialHandle> ProjectManager::loadMaterialAsset(const fs::path& filePath, AssetManager& assets) const
    {
        auto txt = readTextFile(filePath);
        if (!txt) return std::unexpected(txt.error());
        auto parsed = JsonValue::parse(*txt);
        if (!parsed || !parsed->isObject()) return std::unexpected("Invalid .achmat JSON: " + filePath.string());

        const auto& j = *parsed;
        Material m{};
        m.name = j.contains("name") ? j["name"].asString() : filePath.stem().string();
        m.shadingModel = static_cast<ShadingModel>(std::clamp(j["shadingModel"].asInt(0), 0, 6));
        if (j.contains("baseColor") && j["baseColor"].size() >= 4)
            m.baseColor = { j["baseColor"][0].asFloat(1.0f), j["baseColor"][1].asFloat(1.0f),
                            j["baseColor"][2].asFloat(1.0f), j["baseColor"][3].asFloat(1.0f) };
        m.metallic           = j["metallic"].asFloat(0.0f);
        m.roughness          = j["roughness"].asFloat(0.45f);
        m.ao                 = j["ao"].asFloat(1.0f);
        m.normalStrength     = j["normalStrength"].asFloat(1.0f);
        m.clearcoat          = j["clearcoat"].asFloat(0.0f);
        m.clearcoatRoughness = j["clearcoatRoughness"].asFloat(0.12f);
        if (j.contains("emissiveColor") && j["emissiveColor"].size() >= 3)
            m.emissiveColor = { j["emissiveColor"][0].asFloat(), j["emissiveColor"][1].asFloat(), j["emissiveColor"][2].asFloat() };
        m.emissiveStrength    = j["emissiveStrength"].asFloat(0.0f);
        m.subsurfaceStrength  = j["subsurfaceStrength"].asFloat(0.0f);
        m.windStrength        = j["windStrength"].asFloat(0.0f);
        m.alphaCutoff         = j["alphaCutoff"].asFloat(0.0f);
        m.toonSteps           = j["toonSteps"].asFloat(3.0f);
        m.toonSmoothness      = j["toonSmoothness"].asFloat(0.08f);
        if (j.contains("shadowTint") && j["shadowTint"].size() >= 3)
            m.shadowTint = { j["shadowTint"][0].asFloat(0.52f), j["shadowTint"][1].asFloat(0.36f), j["shadowTint"][2].asFloat(0.44f) };
        if (j.contains("rimColor") && j["rimColor"].size() >= 3)
            m.rimColor = { j["rimColor"][0].asFloat(1.0f), j["rimColor"][1].asFloat(0.90f), j["rimColor"][2].asFloat(0.72f) };
        m.rimStrength         = j["rimStrength"].asFloat(0.0f);
        m.outlineWidth        = j["outlineWidth"].asFloat(0.0f);
        if (j.contains("outlineColor") && j["outlineColor"].size() >= 3)
            m.outlineColor = { j["outlineColor"][0].asFloat(0.12f), j["outlineColor"][1].asFloat(0.06f), j["outlineColor"][2].asFloat(0.06f) };
        m.foliageTranslucency = j["foliageTranslucency"].asFloat(0.0f);
        m.isRefractive        = j["isRefractive"].asBool(m.shadingModel == ShadingModel::Refractive);
        if (j.contains("uvTiling") && j["uvTiling"].size() >= 2)
            m.uvTiling = { j["uvTiling"][0].asFloat(1.0f), j["uvTiling"][1].asFloat(1.0f) };
        if (j.contains("uvOffset") && j["uvOffset"].size() >= 2)
            m.uvOffset = { j["uvOffset"][0].asFloat(0.0f), j["uvOffset"][1].asFloat(0.0f) };
        m.albedoTexName   = j.contains("albedoTexName") ? j["albedoTexName"].asString() : "White";
        m.normalTexName   = j.contains("normalTexName") ? j["normalTexName"].asString() : "FlatNormal";
        m.mrTexName       = j.contains("mrTexName") ? j["mrTexName"].asString() : "White";
        m.prismShaderName = j.contains("prismShaderName") ? j["prismShaderName"].asString() : "";
        m.doubleSided     = j["doubleSided"].asBool(false);

        m.albedoTexture            = assets.findTexture(m.albedoTexName);
        m.normalTexture            = assets.findTexture(m.normalTexName);
        m.metallicRoughnessTexture = assets.findTexture(m.mrTexName);
        return assets.createMaterial(std::move(m));
    }

    Result<void> ProjectManager::saveEntityAsPrefab(
        const Scene& scene,
        const AssetManager& assets,
        ecs::EntityId rootEntity,
        const fs::path& filePath) const
    {
        if (!rootEntity.isValid() || !scene.registry().isAlive(rootEntity))
            return std::unexpected("Invalid entity for prefab export.");

        std::ostringstream out;
        out << std::fixed << std::setprecision(4);
        out << "{\n  \"format\": \"AcheronPrefab\",\n  \"version\": 1,\n  \"root\":\n";
        serializeEntityJson(out, scene, assets, rootEntity, Vec3::zero(), true, 2);
        out << "\n}\n";
        auto res = writeTextFile(filePath, out.str());
        if (res) ACH_LOG_INFO("Project", "Saved prefab '{}'.", makeProjectRelative(filePath));
        return res;
    }

    Result<ecs::EntityId> ProjectManager::instantiatePrefab(
        const fs::path& filePath,
        Scene& scene,
        AssetManager& assets,
        const Vec3& spawnPosition) const
    {
        auto txt = readTextFile(filePath);
        if (!txt) return std::unexpected(txt.error());
        auto parsed = JsonValue::parse(*txt);
        if (!parsed || !parsed->isObject() || !parsed->contains("root"))
            return std::unexpected("Invalid .achprefab file: " + filePath.string());

        const ecs::EntityId root = deserializeEntityJson((*parsed)["root"], scene, assets, ecs::kNullEntity, spawnPosition, true);
        if (!root.isValid()) return std::unexpected("Failed to instantiate prefab root.");
        scene.updateWorldTransforms();
        ACH_LOG_INFO("Project", "Instantiated prefab '{}' at ({:.1f}, {:.1f}, {:.1f}).",
            filePath.filename().string(), spawnPosition.x, spawnPosition.y, spawnPosition.z);
        return root;
    }

    Result<std::string> ProjectManager::packageStandaloneGame(
        const fs::path& outputDir,
        const Scene& scene,
        const AssetManager& assets) const
    {
        std::error_code ec;
        fs::create_directories(outputDir / "Content" / "Realms", ec);
        fs::create_directories(outputDir / "Shaders", ec);
        if (ec) return std::unexpected("Could not create package output directory: " + ec.message());

        u32 copiedFiles = 0;

        // 1. Copy executable and runtime DLLs (dxcompiler.dll, dxil.dll, etc.)
        const fs::path exePath = getExecutablePath();
        if (!exePath.empty() && fs::exists(exePath, ec))
        {
            fs::copy_file(exePath, outputDir / exePath.filename(), fs::copy_options::overwrite_existing, ec);
            if (!ec) ++copiedFiles;

            const fs::path exeDir = exePath.parent_path();
            for (const auto& entry : fs::directory_iterator(exeDir, ec))
            {
                if (entry.is_regular_file(ec) && toLowerStr(entry.path().extension().string()) == ".dll")
                {
                    fs::copy_file(entry.path(), outputDir / entry.path().filename(), fs::copy_options::overwrite_existing, ec);
                    if (!ec) ++copiedFiles;
                }
            }
        }

        // 2. Copy Shaders folder
        const fs::path engineRoot = findEngineRootDir();
        const fs::path srcShaders = engineRoot / "Shaders";
        if (fs::exists(srcShaders, ec))
        {
            for (const auto& entry : fs::directory_iterator(srcShaders, ec))
            {
                if (entry.is_regular_file(ec))
                {
                    fs::copy_file(entry.path(), outputDir / "Shaders" / entry.path().filename(),
                        fs::copy_options::overwrite_existing, ec);
                    if (!ec) ++copiedFiles;
                }
            }
        }

        // 3. Copy project Content directory
        if (!m_info.contentDir.empty() && fs::exists(m_info.contentDir, ec))
        {
            fs::copy(m_info.contentDir, outputDir / "Content",
                fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            ++copiedFiles;
        }

        // 4. Serialize current active scene as StartupRealm.achscene
        const fs::path startupScenePath = outputDir / "Content" / "Realms" / "StartupRealm.achscene";
        auto saveRes = SceneSerializer::saveToFile(scene, assets, startupScenePath.string());
        if (!saveRes) return std::unexpected("Failed to save startup scene in package: " + saveRes.error());
        ++copiedFiles;

        // 5. Generate one-click LaunchGame.bat + GameManifest.json
        const std::string exeName = exePath.empty() ? "AcheronEngine.exe" : exePath.filename().string();
        const std::string bat =
            "@echo off\r\n"
            "cd /d \"%~dp0\"\r\n"
            "start \"\" \"" + exeName + "\" --standalone --scene \"Content/Realms/StartupRealm.achscene\"\r\n";
        (void)writeTextFile(outputDir / "LaunchGame.bat", bat);

        std::ostringstream manifest;
        manifest << "{\n"
                 << "  \"project\": \"" << escapeJson(m_info.name) << "\",\n"
                 << "  \"scene\": \"" << escapeJson(scene.name()) << "\",\n"
                 << "  \"entities\": " << scene.registry().entityCount() << ",\n"
                 << "  \"engineVersion\": \"6.0.0\",\n"
                 << "  \"launchCommand\": \"" << exeName << " --standalone --scene Content/Realms/StartupRealm.achscene\"\n"
                 << "}\n";
        (void)writeTextFile(outputDir / "GameManifest.json", manifest.str());

        const std::string summary = "Packaged standalone game (" + std::to_string(copiedFiles) +
            " assets/binaries) to '" + outputDir.string() + "'! Run LaunchGame.bat to play.";
        ACH_LOG_INFO("Packager", "{}", summary);
        return summary;
    }

    fs::path ProjectManager::resolvePath(const std::string& pathOrRelative) const
    {
        fs::path p(pathOrRelative);
        if (p.is_absolute()) return p;
        std::error_code ec;
        if (!m_info.rootDir.empty())
        {
            const fs::path candidate = m_info.rootDir / p;
            if (fs::exists(candidate, ec)) return candidate;
        }
        return fs::current_path(ec) / p;
    }

    std::string ProjectManager::makeProjectRelative(const fs::path& absolutePath) const
    {
        std::error_code ec;
        if (!m_info.rootDir.empty())
        {
            const fs::path rel = fs::relative(absolutePath, m_info.rootDir, ec);
            if (!ec && !rel.empty()) return rel.generic_string();
        }
        return absolutePath.generic_string();
    }
}

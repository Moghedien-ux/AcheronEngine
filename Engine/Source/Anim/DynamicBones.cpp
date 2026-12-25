// T23.1: Dynamic Bones — CPU XPBD secondary-motion solver, presets, baking, demo coat & self-tests.
// Docs/Gameplay/Phase23.md.

#include <Acheron/Anim/DynamicBones.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Core/JsonWriter.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/World/CreatureGenerator.h>
#include <Acheron/World/Scene.h>
#include <Acheron/World/Terrain.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <format>
#include <mutex>
#include <unordered_map>

namespace acheron::anim
{
    using namespace content;
    using namespace world;

    namespace
    {
        std::atomic<bool> g_dynamicBonesEnabled{ true };
        std::mutex g_statsMutex;
        DynamicBonesStats g_lastStats{};

        constexpr f32 kFixedDt = 1.0f / 60.0f;

        f32 sat(f32 x) noexcept { return std::clamp(x, 0.0f, 1.0f); }

        f32 smoothstep(f32 a, f32 b, f32 x) noexcept
        {
            const f32 t = sat((x - a) / (std::max)(b - a, 1e-6f));
            return t * t * (3.0f - 2.0f * t);
        }

        u64 fnv1a(std::string_view s) noexcept
        {
            u64 h = 1469598103934665603ull;
            for (const char c : s) h = (h ^ static_cast<u8>(c)) * 1099511628211ull;
            return h;
        }

        Quat quatFromTo(const Vec3& fromDir, const Vec3& toDir) noexcept
        {
            const f32 fl = fromDir.length(), tl = toDir.length();
            if (fl < 1e-7f || tl < 1e-7f) return Quat::identity();
            const Vec3 a = fromDir * (1.0f / fl), b = toDir * (1.0f / tl);
            const f32 d = std::clamp(Vec3::dot(a, b), -1.0f, 1.0f);
            if (d > 0.99999f) return Quat::identity();
            if (d < -0.99999f)
            {
                Vec3 ortho = Vec3::cross(Vec3{ 1, 0, 0 }, a);
                if (ortho.lengthSq() < 1e-4f) ortho = Vec3::cross(Vec3{ 0, 0, 1 }, a);
                return Quat::fromAxisAngle(ortho.normalized(), kPi);
            }
            const Vec3 axis = Vec3::cross(a, b);
            const f32 al = axis.length();
            if (al < 1e-7f) return Quat::identity();
            return Quat::fromAxisAngle(axis * (1.0f / al), std::acos(d));
        }

        Quat extractRotation(const Mat4& m) noexcept
        {
            DirectX::XMVECTOR s, r, t;
            if (DirectX::XMMatrixDecompose(&s, &r, &t, m.toXM())) return Quat(r).normalized();
            return Quat::identity();
        }

        // Exact current-frame world transform walking up parent local transforms (handles non-uniform parents & large worlds).
        void computeEntityWorld(const Scene& scene, ecs::EntityId entity, Mat4& outLinear, DVec3& outWorldPos)
        {
            ecs::EntityId chain[32];
            u32 depth = 0;
            for (ecs::EntityId cur = entity; scene.isValid(cur) && depth < 32; cur = scene.parentOf(cur))
                chain[depth++] = cur;

            Mat4 world = Mat4::identity();
            DVec3 pos{};
            const auto& reg = scene.registry();
            for (i32 i = static_cast<i32>(depth) - 1; i >= 0; --i)
            {
                const auto& t = reg.get<TransformComponent>(chain[i]);
                pos   = pos + world.transformVectorD(t.position);
                world = t.local() * world;
            }
            outLinear   = world.withTranslation({ 0.0f, 0.0f, 0.0f });
            outWorldPos = pos;
        }

        // Deterministic travelling wind gust matching Cloth.hlsl (uses simTime, no wall clock).
        f32 evalWindGust(const Vec3& worldPos, const Vec3& wind, f32 simTime) noexcept
        {
            const f32 speedSq = wind.x * wind.x + wind.z * wind.z;
            if (speedSq < 1e-6f) return 0.0f;
            const f32 inv = 1.0f / std::sqrt(speedSq);
            const f32 dx = wind.x * inv, dz = wind.z * inv;
            const f32 along  = worldPos.x * dx + worldPos.z * dz;
            const f32 across = worldPos.x * (-dz) + worldPos.z * dx;
            const f32 g = 0.62f
                + 0.22f * std::sin(along * 1.3f - simTime * 2.3f)
                + 0.12f * std::sin(along * 4.1f + across * 2.0f - simTime * 5.9f)
                + 0.09f * std::sin(across * 7.0f + worldPos.y * 5.0f - simTime * 9.7f);
            return sat(g);
        }

        // Closest point parameter t in [0,1] on segment a->b to point p.
        Vec3 closestOnSegment(const Vec3& p, const Vec3& a, const Vec3& b, f32& outT) noexcept
        {
            const Vec3 ab = b - a;
            const f32 lenSq = ab.lengthSq();
            outT = lenSq > 1e-8f ? sat(Vec3::dot(p - a, ab) / lenSq) : 0.0f;
            return a + ab * outT;
        }

        std::string toLowerAscii(std::string_view s)
        {
            std::string out(s);
            for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            return out;
        }

        // Strips trailing digits/underscores/direction suffixes to find a shared prefix for sibling groups.
        std::string commonPrefixOf(std::span<const std::string> names)
        {
            if (names.empty()) return "Chain";
            std::string pre = names[0];
            for (usize i = 1; i < names.size(); ++i)
            {
                usize k = 0;
                const usize lim = (std::min)(pre.size(), names[i].size());
                while (k < lim && pre[k] == names[i][k]) ++k;
                pre.resize(k);
            }
            while (!pre.empty() && (pre.back() == '_' || pre.back() == '-' || pre.back() == ' ')) pre.pop_back();
            return pre.size() >= 2 ? pre : names[0];
        }

        struct SimCapsule
        {
            Vec3 a, b;         // in sim-origin local frame (current)
            Vec3 prevA, prevB; // in sim-origin local frame (previous fixed step)
            f32 radius{ 0.0f };
        };

        struct SimParticle
        {
            i32 boneIndex{ -1 };       // >= 0 for real skeleton bone, -1 for virtual end tip
            i32 parentParticle{ -1 };  // -1 for chain root (pinned)
            i32 childParticle{ -1 };   // primary child particle along chain (-1 for virtual tip)
            i32 chainIndex{ 0 };
            u16 depth{ 0 };
            f32 invMass{ 1.0f };       // 0 for pinned root, 1 for free
            f32 restLenModel{ 0.1f };  // bind/rest length in skeleton model space
            f32 restLenWorld{ 0.1f };  // current scaled length in world space
            Vec3 endLocalOffset{};     // for virtual tip: offset in parent bone local space
            Vec3 restLocalDir{ 0, -1, 0 }; // animated unit dir from parent bone in parent's model frame

            // Pre-evaluated curve properties
            f32 stiffness{ 0.2f };
            f32 damping{ 0.2f };
            f32 gravity{ 1.0f };
            f32 wind{ 0.5f };
            f32 radius{ 0.025f };

            // Simulation state in simOrigin-relative world frame
            Vec3 pos{};
            Vec3 prevStepPos{};   // before last fixed step (for interpolation)
            Vec3 currStepPos{};   // after last fixed step
            Vec3 vel{};
            Vec3 animFrom{};      // animated target at start of frame/step
            Vec3 animTo{};        // animated target at end of frame/step
            Vec3 animPrev{};      // previous frame's animated target (for sleep/delta check)
            Vec3 renderPos{};     // interpolated position used for bone write-back
            Vec3 lastConeAxis{};  // for viewport debug draw
        };

        struct SimSideLink
        {
            u32 a{ 0 }, b{ 0 };
            f32 restLenModel{ 0.1f };
        };

        struct SimChain
        {
            i32 rootBone{ -1 };
            u32 firstParticle{ 0 };
            u32 particleCount{ 0 };
            Vec3 prevRootStep{};
            Vec3 currRootStep{};
            Vec3 currRootFrame{};
        };

        struct SimGroup
        {
            DynamicBoneGroup config;
            usize source{ 0 };         // which of the component's groups
            bool live{ false };        // it moved in the frame before; if not, it starts from the animated pose
            std::vector<SimChain> chains;
            std::vector<SimParticle> particles;
            std::vector<SimSideLink> sideLinks;
            f32 cosConeLimit{ -1.0f };
            f32 sinConeLimit{ 0.0f };
            bool hasConeLimit{ false };
        };
    }

    // ---- Runtime state owned by each DynamicBonesComponent ----
    struct DynamicBonesRuntime
    {
        u64 configHash{ 0 };
        u64 shapeHash{ 0 };                   // of what decides which particles there are
        u64 skeletonId{ 0 };
        usize skeletonBoneCount{ 0 };
        std::vector<SimGroup> groups;
        std::vector<u8> isDynamicBone;        // 1 if bone is controlled by any group (excluded from body capsules)

        bool initialized{ false };
        bool sleeping{ false };
        u32 sleepFrames{ 0 };
        f32 accum{ 0.0f };
        f32 simTime{ 0.0f };
        f32 lodWeight{ 1.0f };

        DVec3 simOrigin{};
        DVec3 prevEntityPos{};
        Mat4 prevEntityLinear{ Mat4::identity() };
        bool hasPrevEntity{ false };

        // Scratch buffers reused every frame (zero heap allocations after first frame)
        Pose animatedPose;
        bool hasAnimatedPose{ false };
        std::vector<Mat4> animModelScratch;
        std::vector<Mat4> simModelScratch;
        std::vector<Quat> settledLocalRotations;  // cached when sleeping near camera
        std::vector<SimCapsule> capsules;
        std::vector<SimCapsule> prevCapsules;
        std::vector<SimCapsule> activeCapsules;   // per-group broadphase-filtered capsules
        bool hasGround{ false };
        Vec3 groundPointLocal{};
        Vec3 groundNormal{ 0, 1, 0 };
    };

    DynamicBonesRuntimeHandle::DynamicBonesRuntimeHandle() noexcept = default;
    DynamicBonesRuntimeHandle::~DynamicBonesRuntimeHandle() noexcept = default;
    DynamicBonesRuntimeHandle::DynamicBonesRuntimeHandle(const DynamicBonesRuntimeHandle&) noexcept : ptr(nullptr) {}
    DynamicBonesRuntimeHandle& DynamicBonesRuntimeHandle::operator=(const DynamicBonesRuntimeHandle&) noexcept { ptr.reset(); return *this; }
    DynamicBonesRuntimeHandle::DynamicBonesRuntimeHandle(DynamicBonesRuntimeHandle&&) noexcept = default;
    DynamicBonesRuntimeHandle& DynamicBonesRuntimeHandle::operator=(DynamicBonesRuntimeHandle&&) noexcept = default;

    // =================================================================================
    // Presets & Serialization
    // =================================================================================
    const char* presetName(DynamicBonePreset preset) noexcept
    {
        switch (preset)
        {
            case DynamicBonePreset::Cape:  return "Cape";
            case DynamicBonePreset::Skirt: return "Skirt";
            case DynamicBonePreset::Coat:  return "Coat";
            case DynamicBonePreset::Hair:  return "Hair";
            case DynamicBonePreset::Tail:  return "Tail";
            case DynamicBonePreset::Strap: return "Strap";
            case DynamicBonePreset::Chain: return "Chain";
            default:                       return "Custom";
        }
    }

    void applyDynamicBonePreset(DynamicBoneGroup& g, DynamicBonePreset preset)
    {
        g.preset = preset;
        switch (preset)
        {
            case DynamicBonePreset::Cape:
                g.tieSideways   = true;  g.closedRing = false; g.sideStiffness = 0.72f;
                g.stiffness     = { 0.22f, 0.06f, 0.015f };
                g.damping       = { 0.18f, 0.14f, 0.12f };
                g.gravity       = { 0.75f, 1.00f, 1.00f };
                g.wind          = { 0.40f, 0.90f, 1.35f };
                g.radiusRoot    = 0.025f; g.radiusTip = 0.022f;
                g.angleLimitDeg = 75.0f; g.drag = 3.5f; g.inertia = 0.92f;
                g.bodyMargin    = 0.030f; g.friction = 0.25f; g.substeps = 4;
                break;
            case DynamicBonePreset::Skirt:
                g.tieSideways   = true;  g.closedRing = true; g.sideStiffness = 0.70f;
                g.stiffness     = { 0.36f, 0.14f, 0.04f };
                g.damping       = { 0.22f, 0.18f, 0.14f };
                g.gravity       = { 0.85f, 1.00f, 1.00f };
                g.wind          = { 0.25f, 0.60f, 0.95f };
                g.radiusRoot    = 0.026f; g.radiusTip = 0.022f;
                g.angleLimitDeg = 65.0f; g.drag = 3.0f; g.inertia = 0.88f;
                g.bodyMargin    = 0.035f; g.friction = 0.30f; g.substeps = 4;
                break;
            case DynamicBonePreset::Coat:
                g.tieSideways   = true;  g.closedRing = false; g.sideStiffness = 0.65f;
                g.stiffness     = { 0.42f, 0.16f, 0.05f };
                g.damping       = { 0.24f, 0.20f, 0.16f };
                g.gravity       = { 0.85f, 1.00f, 1.00f };
                g.wind          = { 0.20f, 0.50f, 0.85f };
                g.radiusRoot    = 0.028f; g.radiusTip = 0.024f;
                g.angleLimitDeg = 68.0f; g.drag = 2.4f; g.inertia = 0.88f;
                g.bodyMargin    = 0.040f; g.friction = 0.32f; g.substeps = 4;
                break;
            case DynamicBonePreset::Hair:
                g.tieSideways   = false; g.closedRing = false; g.sideStiffness = 0.40f;
                g.stiffness     = { 0.50f, 0.20f, 0.05f };
                g.damping       = { 0.24f, 0.20f, 0.16f };
                g.gravity       = { 0.60f, 0.85f, 0.95f };
                g.wind          = { 0.30f, 0.80f, 1.25f };
                g.radiusRoot    = 0.020f; g.radiusTip = 0.015f;
                g.angleLimitDeg = 65.0f; g.drag = 4.0f; g.inertia = 0.90f;
                g.bodyMargin    = 0.018f; g.friction = 0.25f; g.substeps = 4;
                break;
            case DynamicBonePreset::Tail:
                g.tieSideways   = false; g.closedRing = false; g.sideStiffness = 0.0f;
                g.stiffness     = { 0.65f, 0.42f, 0.22f };
                g.damping       = { 0.30f, 0.25f, 0.20f };
                g.gravity       = { 0.30f, 0.50f, 0.60f };
                g.wind          = { 0.10f, 0.25f, 0.45f };
                g.radiusRoot    = 0.030f; g.radiusTip = 0.020f;
                g.angleLimitDeg = 48.0f; g.drag = 1.8f; g.inertia = 0.85f;
                g.bodyMargin    = 0.015f; g.friction = 0.30f; g.substeps = 4;
                break;
            case DynamicBonePreset::Strap:
                g.tieSideways   = false; g.closedRing = false; g.sideStiffness = 0.0f;
                g.stiffness     = { 0.58f, 0.28f, 0.10f };
                g.damping       = { 0.32f, 0.28f, 0.24f };
                g.gravity       = { 0.90f, 1.00f, 1.00f };
                g.wind          = { 0.10f, 0.20f, 0.35f };
                g.radiusRoot    = 0.018f; g.radiusTip = 0.015f;
                g.angleLimitDeg = 42.0f; g.drag = 1.6f; g.inertia = 0.82f;
                g.bodyMargin    = 0.015f; g.friction = 0.40f; g.substeps = 4;
                break;
            case DynamicBonePreset::Chain:
                g.tieSideways   = false; g.closedRing = false; g.sideStiffness = 0.0f;
                g.stiffness     = { 0.08f, 0.02f, 0.00f };
                g.damping       = { 0.08f, 0.06f, 0.05f };
                g.gravity       = { 1.00f, 1.00f, 1.00f };
                g.wind          = { 0.02f, 0.05f, 0.10f };
                g.radiusRoot    = 0.022f; g.radiusTip = 0.020f;
                g.angleLimitDeg = 85.0f; g.drag = 0.8f; g.inertia = 0.95f;
                g.bodyMargin    = 0.015f; g.friction = 0.20f; g.substeps = 6;
                break;
            default:
                break;
        }
    }

    DynamicBonePreset guessPresetForBone(std::string_view boneName) noexcept
    {
        const std::string s = toLowerAscii(boneName);
        if (s.find("cape") != std::string::npos || s.find("cloak") != std::string::npos || s.find("mantle") != std::string::npos) return DynamicBonePreset::Cape;
        if (s.find("skirt") != std::string::npos || s.find("dress") != std::string::npos || s.find("kilt") != std::string::npos) return DynamicBonePreset::Skirt;
        if (s.find("coat") != std::string::npos || s.find("robe") != std::string::npos || s.find("tunic") != std::string::npos || s.find("cloth") != std::string::npos) return DynamicBonePreset::Coat;
        if (s.find("hair") != std::string::npos || s.find("braid") != std::string::npos || s.find("ponytail") != std::string::npos || s.find("bang") != std::string::npos) return DynamicBonePreset::Hair;
        if (s.find("tail") != std::string::npos) return DynamicBonePreset::Tail;
        if (s.find("strap") != std::string::npos || s.find("belt") != std::string::npos || s.find("sash") != std::string::npos || s.find("ribbon") != std::string::npos) return DynamicBonePreset::Strap;
        if (s.find("chain") != std::string::npos || s.find("pendant") != std::string::npos || s.find("link") != std::string::npos) return DynamicBonePreset::Chain;
        return DynamicBonePreset::Coat;
    }

    std::string serializeDynamicBoneGroups(std::span<const DynamicBoneGroup> groups)
    {
        if (groups.empty()) return {};
        auto packCurve = [](const ChainCurve& c) {
            return JsonValue(JsonValue::Array{ JsonValue(c.root), JsonValue(c.mid), JsonValue(c.tip) });
        };
        JsonValue::Array arr;
        arr.reserve(groups.size());
        for (const DynamicBoneGroup& g : groups)
        {
            JsonValue::Object o;
            o["name"]          = g.name;
            o["preset"]        = static_cast<i32>(g.preset);
            o["enabled"]       = g.enabled;
            JsonValue::Array rs;
            rs.reserve(g.roots.size());
            for (const std::string& r : g.roots) rs.emplace_back(r);
            o["roots"]         = JsonValue(std::move(rs));
            o["tie"]           = g.tieSideways;
            o["ring"]          = g.closedRing;
            o["sideStiff"]     = g.sideStiffness;
            o["stiff"]         = packCurve(g.stiffness);
            o["damp"]          = packCurve(g.damping);
            o["grav"]          = packCurve(g.gravity);
            o["wind"]          = packCurve(g.wind);
            o["rRoot"]         = g.radiusRoot;
            o["rTip"]          = g.radiusTip;
            o["angle"]         = g.angleLimitDeg;
            o["str"]           = g.strength;
            o["windMul"]       = g.windMultiplier;
            o["drag"]          = g.drag;
            o["inertia"]       = g.inertia;
            o["margin"]        = g.bodyMargin;
            o["fric"]          = g.friction;
            o["cBody"]         = g.collideBody;
            o["cGround"]       = g.collideGround;
            o["gOff"]          = g.groundOffset;
            o["steps"]         = g.substeps;
            arr.emplace_back(std::move(o));
        }
        return json::write(JsonValue(std::move(arr)), false);
    }

    std::vector<DynamicBoneGroup> deserializeDynamicBoneGroups(std::string_view text)
    {
        std::vector<DynamicBoneGroup> out;
        if (text.empty()) return out;
        auto parsed = JsonValue::parse(text);
        if (!parsed || !parsed->isArray()) return out;

        auto readCurve = [](const JsonValue& v, ChainCurve def) {
            if (v.isArray() && v.size() >= 3)
                return ChainCurve{ v[0].asFloat(def.root), v[1].asFloat(def.mid), v[2].asFloat(def.tip) };
            return def;
        };

        for (const JsonValue& item : parsed->asArray())
        {
            if (!item.isObject()) continue;
            DynamicBoneGroup g{};
            g.name          = item["name"].isString() ? item["name"].asString() : "Chain";
            const i32 p     = item["preset"].asInt(static_cast<i32>(DynamicBonePreset::Coat));
            g.preset        = (p >= 0 && p < static_cast<i32>(DynamicBonePreset::Count)) ? static_cast<DynamicBonePreset>(p) : DynamicBonePreset::Custom;
            g.enabled       = item["enabled"].asBool(true);
            if (item["roots"].isArray())
            {
                for (const JsonValue& r : item["roots"].asArray())
                    if (r.isString() && !r.asString().empty()) g.roots.push_back(r.asString());
            }
            g.tieSideways   = item["tie"].asBool(g.tieSideways);
            g.closedRing    = item["ring"].asBool(g.closedRing);
            g.sideStiffness = item["sideStiff"].asFloat(g.sideStiffness);
            g.stiffness     = readCurve(item["stiff"], g.stiffness);
            g.damping       = readCurve(item["damp"], g.damping);
            g.gravity       = readCurve(item["grav"], g.gravity);
            g.wind          = readCurve(item["wind"], g.wind);
            g.radiusRoot    = item["rRoot"].asFloat(g.radiusRoot);
            g.radiusTip     = item["rTip"].asFloat(g.radiusTip);
            g.angleLimitDeg = item["angle"].asFloat(g.angleLimitDeg);
            g.strength      = item["str"].asFloat(g.strength);
            g.windMultiplier = item["windMul"].asFloat(g.windMultiplier);
            g.drag          = item["drag"].asFloat(g.drag);
            g.inertia       = item["inertia"].asFloat(g.inertia);
            g.bodyMargin    = item["margin"].asFloat(g.bodyMargin);
            g.friction      = item["fric"].asFloat(g.friction);
            g.collideBody   = item["cBody"].asBool(g.collideBody);
            g.collideGround = item["cGround"].asBool(g.collideGround);
            g.groundOffset  = item["gOff"].asFloat(g.groundOffset);
            g.substeps      = std::clamp(item["steps"].asInt(g.substeps), 1, 12);
            out.push_back(std::move(g));
        }
        return out;
    }

    bool setDynamicBoneGroupStrength(DynamicBonesComponent& comp, std::string_view groupName, f32 strength)
    {
        auto groups = deserializeDynamicBoneGroups(comp.groups);
        bool changed = false;
        const f32 clamped = sat(strength);
        for (DynamicBoneGroup& g : groups)
        {
            if (g.name == groupName) { g.strength = clamped; changed = true; }
        }
        if (changed) comp.groups = serializeDynamicBoneGroups(groups);
        return changed;
    }

    f32 getDynamicBoneGroupStrength(const DynamicBonesComponent& comp, std::string_view groupName, f32 fallback)
    {
        for (const DynamicBoneGroup& g : deserializeDynamicBoneGroups(comp.groups))
            if (g.name == groupName) return g.strength;
        return fallback;
    }

    bool setDynamicBoneGroupWind(DynamicBonesComponent& comp, std::string_view groupName, f32 wind)
    {
        auto groups = deserializeDynamicBoneGroups(comp.groups);
        bool changed = false;
        const f32 clamped = std::clamp(wind, 0.0f, 4.0f);
        for (DynamicBoneGroup& g : groups)
        {
            if (g.name == groupName) { g.windMultiplier = clamped; changed = true; }
        }
        if (changed) comp.groups = serializeDynamicBoneGroups(groups);
        return changed;
    }

    f32 getDynamicBoneGroupWind(const DynamicBonesComponent& comp, std::string_view groupName, f32 fallback)
    {
        for (const DynamicBoneGroup& g : deserializeDynamicBoneGroups(comp.groups))
            if (g.name == groupName) return g.windMultiplier;
        return fallback;
    }

    // =================================================================================
    // Sibling-chain detection (Editor "Make Dynamic (Tie N Siblings)" suggestion)
    // =================================================================================
    SiblingChainSuggestion detectSiblingChains(const SkeletonAsset& skel, i32 selectedBone)
    {
        SiblingChainSuggestion out{};
        if (selectedBone < 0 || static_cast<usize>(selectedBone) >= skel.bones.size()) return out;

        const usize n = skel.bones.size();
        std::vector<std::vector<i32>> children(n);
        for (usize i = 0; i < n; ++i)
        {
            const i32 p = skel.bones[i].parentIndex;
            if (p >= 0 && static_cast<usize>(p) < n) children[static_cast<usize>(p)].push_back(static_cast<i32>(i));
        }

        auto chainDepth = [&](auto&& self, i32 b) -> u32 {
            u32 d = 1;
            for (const i32 c : children[static_cast<usize>(b)]) d = (std::max)(d, 1u + self(self, c));
            return d;
        };

        const u32 selDepth = chainDepth(chainDepth, selectedBone);
        const i32 parent   = skel.bones[static_cast<usize>(selectedBone)].parentIndex;
        if (parent < 0 || selDepth < 2) return out;

        Pose rest;
        rest.setRestPose(skel);
        std::vector<Mat4> restModel;
        computeModelMatrices(skel, rest, restModel);

        const Vec3 parentPos = restModel[static_cast<usize>(parent)].getTranslation();
        const Vec3 selRel    = restModel[static_cast<usize>(selectedBone)].getTranslation() - parentPos;
        const f32 selHorizR  = std::sqrt(selRel.x * selRel.x + selRel.z * selRel.z);

        // Extract alphabetic stem of selected bone name (e.g. "CoatFR_1" -> "coat")
        const std::string selLower = toLowerAscii(skel.bones[static_cast<usize>(selectedBone)].name);
        std::string selStem;
        for (const char c : selLower)
        {
            if (c >= 'a' && c <= 'z') selStem.push_back(c);
            else break;
        }
        // Shorten stem to first 3..4 letters if directional suffix is fused (e.g. "coatfr" -> "coat")
        const auto sharePrefix = [&](const std::string& otherName) -> bool {
            const std::string ol = toLowerAscii(otherName);
            usize k = 0;
            const usize lim = (std::min)(selLower.size(), ol.size());
            while (k < lim && selLower[k] == ol[k]) ++k;
            return k >= 3;
        };

        struct Cand { i32 idx; f32 angle; };
        std::vector<Cand> cands;
        for (const i32 sib : children[static_cast<usize>(parent)])
        {
            const u32 d = chainDepth(chainDepth, sib);
            if (d < 2 || std::abs(static_cast<i32>(d) - static_cast<i32>(selDepth)) > 1) continue;
            const Vec3 rel = restModel[static_cast<usize>(sib)].getTranslation() - parentPos;
            const f32 horizR = std::sqrt(rel.x * rel.x + rel.z * rel.z);
            const bool similarRing = std::abs(rel.y - selRel.y) < 0.18f &&
                                     (selHorizR < 0.04f || std::abs(horizR - selHorizR) < (std::max)(0.12f, selHorizR * 0.65f));
            const bool namedAlike  = (sib == selectedBone) || sharePrefix(skel.bones[static_cast<usize>(sib)].name);
            if (sib == selectedBone || (similarRing && namedAlike))
            {
                const f32 ang = std::atan2(rel.x, rel.z);  // -pi..pi around Y
                cands.push_back({ sib, ang });
            }
        }
        if (cands.size() < 2) return out;

        // Sort angularly around parent so adjacent chains in the list are spatial neighbours.
        std::sort(cands.begin(), cands.end(), [](const Cand& a, const Cand& b) { return a.angle < b.angle; });

        // Find the largest angular gap; if there is an open front/back slit, rotate the ordering so the slit is between last and first.
        f32 maxGap = -1.0f;
        usize maxGapAfter = cands.size() - 1;
        for (usize i = 0; i < cands.size(); ++i)
        {
            const f32 a0 = cands[i].angle;
            const f32 a1 = (i + 1 < cands.size()) ? cands[i + 1].angle : (cands[0].angle + kTwoPi);
            const f32 gap = a1 - a0;
            if (gap > maxGap) { maxGap = gap; maxGapAfter = i; }
        }
        std::rotate(cands.begin(), cands.begin() + static_cast<std::ptrdiff_t>((maxGapAfter + 1) % cands.size()), cands.end());

        std::vector<std::string> names;
        out.boneIndices.reserve(cands.size());
        names.reserve(cands.size());
        for (const Cand& c : cands)
        {
            out.boneIndices.push_back(c.idx);
            names.push_back(skel.bones[static_cast<usize>(c.idx)].name);
        }
        out.groupName  = commonPrefixOf(names);
        out.preset     = guessPresetForBone(out.groupName);
        out.closedRing = (cands.size() >= 4 && maxGap < 1.35f);  // < ~77 deg max gap => wraps full circle
        if (out.closedRing && out.preset == DynamicBonePreset::Coat) out.preset = DynamicBonePreset::Skirt;
        return out;
    }

    // =================================================================================
    // Global toggle, stats, reset, debug extraction
    // =================================================================================
    void setDynamicBonesEnabled(bool enabled) noexcept { g_dynamicBonesEnabled.store(enabled, std::memory_order_relaxed); }
    bool dynamicBonesEnabled() noexcept { return g_dynamicBonesEnabled.load(std::memory_order_relaxed); }

    DynamicBonesStats lastDynamicBonesStats() noexcept
    {
        std::lock_guard lock(g_statsMutex);
        return g_lastStats;
    }

    void resetDynamicBones(DynamicBonesComponent& comp)
    {
        if (comp.runtime.ptr)
        {
            comp.runtime.ptr->initialized = false;
            comp.runtime.ptr->sleeping    = false;
            comp.runtime.ptr->sleepFrames = 0;
            comp.runtime.ptr->accum       = 0.0f;
        }
    }

    void saveAnimatedPoseForDynamicBones(DynamicBonesComponent& comp, const Pose& pose)
    {
        if (!comp.runtime.ptr) comp.runtime.ptr = std::make_unique<DynamicBonesRuntime>();
        DynamicBonesRuntime& rt = *comp.runtime.ptr;
        rt.animatedPose.positions = pose.positions;
        rt.animatedPose.rotations = pose.rotations;
        rt.animatedPose.scales    = pose.scales;
        rt.animatedPose.morphs    = pose.morphs;
        rt.hasAnimatedPose        = true;
    }

    bool extractDynamicBoneDebug(const DynamicBonesComponent& comp, DynamicBoneDebugData& out)
    {
        out.segments.clear();
        out.ties.clear();
        out.cones.clear();
        out.capsules.clear();
        out.hasGround = false;
        if (!comp.runtime.ptr || !comp.runtime.ptr->initialized) return false;

        const DynamicBonesRuntime& rt = *comp.runtime.ptr;
        const Vec3 origin = rt.simOrigin.toFloat();
        for (const SimGroup& g : rt.groups)
        {
            if (!g.config.enabled) continue;
            for (const SimParticle& p : g.particles)
            {
                if (p.parentParticle < 0) continue;
                const SimParticle& par = g.particles[static_cast<usize>(p.parentParticle)];
                out.segments.push_back({ origin + par.renderPos, origin + p.renderPos, par.radius, p.radius, rt.sleeping });
                if (g.hasConeLimit && p.lastConeAxis.lengthSq() > 1e-4f)
                {
                    out.cones.push_back({ origin + par.renderPos, p.lastConeAxis, g.config.angleLimitDeg * kDegToRad, p.restLenWorld * 0.7f });
                }
            }
            for (const SimSideLink& link : g.sideLinks)
            {
                out.ties.push_back({ origin + g.particles[link.a].renderPos, origin + g.particles[link.b].renderPos });
            }
        }
        for (const SimCapsule& c : rt.capsules)
            out.capsules.push_back({ origin + c.a, origin + c.b, c.radius });
        if (rt.hasGround)
        {
            out.hasGround    = true;
            out.groundPoint  = origin + rt.groundPointLocal;
            out.groundNormal = rt.groundNormal;
        }
        return !out.segments.empty() || !out.capsules.empty();
    }

    // =================================================================================
    // Runtime compilation (build chain topology once per config/skeleton change)
    // =================================================================================
    namespace
    {
        // What decides which particles and ties there are. Everything else is a value and can change while a chain swings.
        u64 shapeOf(std::span<const DynamicBoneGroup> groups)
        {
            std::string s;
            for (const DynamicBoneGroup& g : groups)
            {
                for (const std::string& r : g.roots) { s += r; s += '\n'; }
                s += g.tieSideways ? 't' : '-';
                s += g.closedRing ? 'r' : '-';
                s += '\n';
            }
            return fnv1a(s);
        }

        void applyValues(SimGroup& sg, const DynamicBoneGroup& cfg)
        {
            sg.config = cfg;
            const f32 limDeg = std::clamp(cfg.angleLimitDeg, 1.0f, 180.0f);
            sg.hasConeLimit  = limDeg < 179.0f;
            sg.cosConeLimit  = std::cos(limDeg * kDegToRad);
            sg.sinConeLimit  = std::sin(limDeg * kDegToRad);
            for (const SimChain& sc : sg.chains)
            {
                u16 maxDepth = 0;
                for (u32 k = sc.firstParticle; k < sc.firstParticle + sc.particleCount; ++k) maxDepth = (std::max)(maxDepth, sg.particles[k].depth);
                // Per-particle curves along normalized chain depth u in [0, 1]
                const f32 invMax = maxDepth > 0 ? 1.0f / static_cast<f32>(maxDepth) : 1.0f;
                for (u32 k = sc.firstParticle; k < sc.firstParticle + sc.particleCount; ++k)
                {
                    SimParticle& p = sg.particles[k];
                    const f32 u = static_cast<f32>(p.depth) * invMax;
                    p.stiffness = sat(cfg.stiffness.evaluate(u));
                    p.damping   = sat(cfg.damping.evaluate(u));
                    p.gravity   = cfg.gravity.evaluate(u);
                    p.wind      = (std::max)(0.0f, cfg.wind.evaluate(u));
                    p.radius    = (std::max)(0.002f, cfg.radiusRoot + (cfg.radiusTip - cfg.radiusRoot) * u);
                }
            }
        }

        void compileRuntime(DynamicBonesRuntime& rt, const DynamicBonesComponent& comp, const SkeletonAsset& skel)
        {
            const u64 cfgHash = fnv1a(comp.groups) ^ (skel.id * 0x9E3779B97F4A7C15ull) ^ (static_cast<u64>(skel.bones.size()) << 32);
            if (rt.configHash == cfgHash && rt.skeletonId == skel.id && rt.skeletonBoneCount == skel.bones.size()) return;

            const auto parsedGroups = deserializeDynamicBoneGroups(comp.groups);
            const u64 shape = shapeOf(parsedGroups);
            if (rt.configHash != 0 && rt.shapeHash == shape && rt.skeletonId == skel.id && rt.skeletonBoneCount == skel.bones.size())
            {
                rt.configHash  = cfgHash;
                rt.sleeping    = false;
                rt.sleepFrames = 0;
                for (SimGroup& g : rt.groups) applyValues(g, parsedGroups[g.source]);
                return;
            }
            rt.shapeHash         = shape;
            rt.configHash        = cfgHash;
            rt.skeletonId        = skel.id;
            rt.skeletonBoneCount = skel.bones.size();
            rt.groups.clear();
            rt.isDynamicBone.assign(skel.bones.size(), 0u);
            rt.initialized       = false;
            rt.sleeping          = false;
            rt.sleepFrames       = 0;
            rt.accum             = 0.0f;
            if (parsedGroups.empty()) return;

            // Build child adjacency once
            const usize bn = skel.bones.size();
            std::vector<std::vector<i32>> children(bn);
            for (usize i = 0; i < bn; ++i)
            {
                const i32 p = skel.bones[i].parentIndex;
                if (p >= 0 && static_cast<usize>(p) < bn) children[static_cast<usize>(p)].push_back(static_cast<i32>(i));
            }

            // Rest pose model matrices for bind distances & virtual end offsets
            Pose rest;
            rest.setRestPose(skel);
            std::vector<Mat4> restModel;
            computeModelMatrices(skel, rest, restModel);

            for (const DynamicBoneGroup& cfg : parsedGroups)
            {
                SimGroup sg{};
                sg.source = static_cast<usize>(&cfg - parsedGroups.data());

                // For each root bone, walk its descendant subtree (linear or branched)
                for (const std::string& rootName : cfg.roots)
                {
                    const i32 rootIdx = skel.findBone(rootName);
                    if (rootIdx < 0) continue;

                    const i32 chainId = static_cast<i32>(sg.chains.size());
                    SimChain sc{};
                    sc.rootBone      = rootIdx;
                    sc.firstParticle = static_cast<u32>(sg.particles.size());

                    // DFS traversal recording parent particle indices
                    auto dfs = [&](auto&& self, i32 boneIdx, i32 parentPartIdx, u16 depth) -> void {
                        const u32 myPartIdx = static_cast<u32>(sg.particles.size());
                        SimParticle sp{};
                        sp.boneIndex      = boneIdx;
                        sp.parentParticle = parentPartIdx;
                        sp.chainIndex     = chainId;
                        sp.depth          = depth;
                        sp.invMass        = (parentPartIdx < 0) ? 0.0f : 1.0f;
                        if (parentPartIdx >= 0)
                        {
                            const i32 pb = sg.particles[static_cast<usize>(parentPartIdx)].boneIndex;
                            const Vec3 diff = restModel[static_cast<usize>(boneIdx)].getTranslation() - restModel[static_cast<usize>(pb)].getTranslation();
                            sp.restLenModel = (std::max)(diff.length(), 1e-3f);
                            const Quat pRestRot = extractRotation(restModel[static_cast<usize>(pb)]);
                            sp.restLocalDir = pRestRot.conjugate().rotate(diff.normalized()).normalized();
                            if (sg.particles[static_cast<usize>(parentPartIdx)].childParticle < 0)
                                sg.particles[static_cast<usize>(parentPartIdx)].childParticle = static_cast<i32>(myPartIdx);
                        }
                        sg.particles.push_back(sp);
                        rt.isDynamicBone[static_cast<usize>(boneIdx)] = 1u;

                        const auto& kids = children[static_cast<usize>(boneIdx)];
                        if (kids.empty())
                        {
                            // Append a virtual end-point particle so the leaf bone rotates properly.
                            const u32 tipPartIdx = static_cast<u32>(sg.particles.size());
                            SimParticle tip{};
                            tip.boneIndex      = -1;
                            tip.parentParticle = static_cast<i32>(myPartIdx);
                            tip.chainIndex     = chainId;
                            tip.depth          = static_cast<u16>(depth + 1);
                            tip.invMass        = 1.0f;

                            Vec3 modelDir{ 0.0f, -1.0f, 0.0f };
                            f32 tipLen = 0.14f;
                            if (parentPartIdx >= 0)
                            {
                                const i32 pb = sg.particles[static_cast<usize>(parentPartIdx)].boneIndex;
                                const Vec3 seg = restModel[static_cast<usize>(boneIdx)].getTranslation() - restModel[static_cast<usize>(pb)].getTranslation();
                                if (seg.length() > 1e-4f)
                                {
                                    modelDir = seg.normalized();
                                    tipLen   = std::clamp(seg.length(), 0.05f, 0.30f);
                                }
                            }
                            else if (skel.bones[static_cast<usize>(boneIdx)].restPosition.length() > 1e-4f)
                            {
                                modelDir = Vec3{ 0.0f, -1.0f, 0.0f };
                                tipLen   = 0.16f;
                            }
                            const Quat bRestRot = extractRotation(restModel[static_cast<usize>(boneIdx)]);
                            tip.restLocalDir   = bRestRot.conjugate().rotate(modelDir).normalized();
                            tip.endLocalOffset = tip.restLocalDir * tipLen;
                            tip.restLenModel   = tipLen;
                            sg.particles[myPartIdx].childParticle = static_cast<i32>(tipPartIdx);
                            sg.particles.push_back(tip);
                        }
                        else
                        {
                            for (const i32 c : kids) self(self, c, static_cast<i32>(myPartIdx), static_cast<u16>(depth + 1));
                        }
                    };
                    dfs(dfs, rootIdx, -1, 0);

                    sc.particleCount = static_cast<u32>(sg.particles.size()) - sc.firstParticle;
                    sg.chains.push_back(sc);
                }

                // Sideways ties between corresponding depths of neighbouring chains
                if (cfg.tieSideways && sg.chains.size() >= 2)
                {
                    auto restPosOf = [&](const SimParticle& p) -> Vec3 {
                        if (p.boneIndex >= 0) return restModel[static_cast<usize>(p.boneIndex)].getTranslation();
                        const SimParticle& par = sg.particles[static_cast<usize>(p.parentParticle)];
                        return restModel[static_cast<usize>(par.boneIndex)].transformPoint(p.endLocalOffset);
                    };
                    auto findAtDepth = [&](const SimChain& ch, u16 depth) -> i32 {
                        for (u32 k = ch.firstParticle; k < ch.firstParticle + ch.particleCount; ++k)
                            if (sg.particles[k].depth == depth) return static_cast<i32>(k);
                        return -1;
                    };

                    const usize pairCount = (cfg.closedRing && sg.chains.size() >= 3) ? sg.chains.size() : (sg.chains.size() - 1);
                    for (usize ci = 0; ci < pairCount; ++ci)
                    {
                        const SimChain& ca = sg.chains[ci];
                        const SimChain& cb = sg.chains[(ci + 1) % sg.chains.size()];
                        for (u16 d = 1; d < 32; ++d)
                        {
                            const i32 pa = findAtDepth(ca, d);
                            const i32 pb = findAtDepth(cb, d);
                            if (pa < 0 || pb < 0) continue;
                            const f32 dist = (restPosOf(sg.particles[static_cast<usize>(pb)]) - restPosOf(sg.particles[static_cast<usize>(pa)])).length();
                            if (dist > 1e-4f)
                                sg.sideLinks.push_back({ static_cast<u32>(pa), static_cast<u32>(pb), dist });
                        }
                    }
                }

                applyValues(sg, cfg);
                if (!sg.chains.empty()) rt.groups.push_back(std::move(sg));
            }
        }

        // =============================================================================
        // Core XPBD solver for one entity (zero heap allocations in steady state)
        // =============================================================================
        struct DynamicBoneJob
        {
            ecs::EntityId entity{ ecs::kNullEntity };
            SkinnedMeshComponent* sk{ nullptr };
            DynamicBonesComponent* comp{ nullptr };
            const SkeletonAsset* skel{ nullptr };
            Mat4 worldLinear{ Mat4::identity() };
            DVec3 worldPos{};
            Vec3 windWorld{};
            bool sharedAir{ false };     // T26.3
            Vec3 windGust{}, push{};     // the wind with the gust that is here now; force zones, blasts and what flies past (m/s)
            f32 dt{ 0.0f };
            bool simulate{ true };
            bool hasCamera{ false };
            f32 cameraDist{ 0.0f };
            bool hasGround{ false };
            f32 groundY{ 0.0f };
            Vec3 groundNormal{ 0, 1, 0 };

            // Read-only body sources gathered on main thread (sibling + self skinned meshes)
            struct BodyRef
            {
                const SkinnedMeshComponent* sk{ nullptr };
                const std::vector<BodyCapsule>* restCapsules{ nullptr };
                Mat4 worldLinear{ Mat4::identity() };
                DVec3 worldPos{};
                bool isSelf{ false };
            };
            u32 firstBody{ 0 };
            u32 bodyCount{ 0 };

            // Output telemetry per job (merged after parallelFor)
            bool wasActive{ false };
            bool wasSleeping{ false };
            u32 chainsRun{ 0 };
            u32 particlesRun{ 0 };
        };

        void stepEntity(DynamicBoneJob& job, std::span<const DynamicBoneJob::BodyRef> allBodies)
        {
            DynamicBonesComponent& comp = *job.comp;
            SkinnedMeshComponent& sk    = *job.sk;
            const SkeletonAsset& skel   = *job.skel;
            if (!comp.runtime.ptr) comp.runtime.ptr = std::make_unique<DynamicBonesRuntime>();
            DynamicBonesRuntime& rt = *comp.runtime.ptr;

            compileRuntime(rt, comp, skel);
            if (rt.groups.empty() || !rt.hasAnimatedPose || rt.animatedPose.boneCount() != skel.bones.size()) return;

            // LOD distance check: beyond lodFarDistance -> sleep & output exact animated pose.
            f32 lodWeight = 1.0f;
            f32 substepScale = 1.0f;
            if (job.hasCamera && comp.lodFarDistance > 0.5f)
            {
                const f32 nearD = (std::max)(0.5f, comp.lodNearDistance);
                const f32 farD  = (std::max)(nearD + 1.0f, comp.lodFarDistance);
                if (job.cameraDist >= farD)
                {
                    rt.initialized = false;
                    rt.sleeping    = true;
                    rt.lodWeight   = 0.0f;
                    job.wasSleeping = true;
                    return;
                }
                if (job.cameraDist > nearD)
                {
                    const f32 t = sat((job.cameraDist - nearD) / (farD - nearD));
                    substepScale = t > 0.65f ? 0.25f : (t > 0.30f ? 0.5f : 1.0f);
                    lodWeight    = 1.0f - smoothstep(0.75f, 1.0f, t);
                }
            }
            rt.lodWeight = lodWeight;

            // Compute animated model matrices into scratch buffer
            computeModelMatrices(skel, rt.animatedPose, rt.animModelScratch);
            const std::vector<Mat4>& animModel = rt.animModelScratch;

            // Maintain local simulation origin for large-world double precision (T10.1)
            if (!rt.initialized)
            {
                rt.simOrigin     = job.worldPos;
                rt.prevEntityPos = job.worldPos;
                rt.prevEntityLinear = job.worldLinear;
                rt.hasPrevEntity = true;
            }
            else if ((job.worldPos - rt.simOrigin).lengthSq() > 64.0 * 64.0)
            {
                const Vec3 shift = (rt.simOrigin - job.worldPos).toFloat();
                for (SimGroup& g : rt.groups)
                {
                    for (SimParticle& p : g.particles)
                    {
                        p.pos         += shift;
                        p.prevStepPos += shift;
                        p.currStepPos += shift;
                        p.animPrev    += shift;
                    }
                    for (SimChain& ch : g.chains)
                    {
                        ch.prevRootStep += shift;
                        ch.currRootStep += shift;
                    }
                }
                for (SimCapsule& c : rt.prevCapsules) { c.a += shift; c.b += shift; c.prevA += shift; c.prevB += shift; }
                rt.simOrigin = job.worldPos;
            }

            const Vec3 entityOriginLocal = (job.worldPos - rt.simOrigin).toFloat();
            const Mat4& W = job.worldLinear;
            const Mat4 invW = W.inverse();
            const f32 entityScale = (std::max)({
                Vec3(W.m._11, W.m._12, W.m._13).length(),
                Vec3(W.m._21, W.m._22, W.m._23).length(),
                Vec3(W.m._31, W.m._32, W.m._33).length(),
                1e-4f
            });

            auto modelToSim = [&](const Vec3& pModel) -> Vec3 { return entityOriginLocal + W.transformVector(pModel); };
            auto simToModel = [&](const Vec3& pSim) -> Vec3 { return invW.transformVector(pSim - entityOriginLocal); };

            // Teleport detection
            const f64 rootJump = rt.hasPrevEntity ? (job.worldPos - rt.prevEntityPos).length() : 0.0;
            const bool teleported = !rt.initialized || (rootJump > static_cast<f64>((std::max)(comp.teleportDistance, 0.25f)));

            // Update animated target positions & world rest lengths
            f32 maxAnimDelta = static_cast<f32>(rootJump);
            for (SimGroup& g : rt.groups)
            {
                const bool live  = g.config.enabled && g.config.strength > 1e-4f;
                const bool fresh = teleported || (live && !g.live);
                g.live = live;
                for (SimParticle& p : g.particles)
                {
                    Vec3 mPos;
                    if (p.boneIndex >= 0) mPos = animModel[static_cast<usize>(p.boneIndex)].getTranslation();
                    else
                    {
                        const SimParticle& par = g.particles[static_cast<usize>(p.parentParticle)];
                        mPos = animModel[static_cast<usize>(par.boneIndex)].transformPoint(p.endLocalOffset);
                    }
                    const Vec3 simPos = modelToSim(mPos);
                    if (fresh)
                    {
                        p.pos = p.prevStepPos = p.currStepPos = p.animFrom = p.animTo = p.animPrev = p.renderPos = simPos;
                        p.vel = {};
                    }
                    else
                    {
                        p.animFrom = p.animPrev;
                        p.animTo   = simPos;
                        maxAnimDelta = (std::max)(maxAnimDelta, (p.animTo - p.animFrom).length());
                    }
                    if (p.parentParticle >= 0)
                    {
                        const SimParticle& par = g.particles[static_cast<usize>(p.parentParticle)];
                        const f32 curWorldLen = (simPos - par.animTo).length();
                        p.restLenWorld = curWorldLen > 1e-4f ? curWorldLen : p.restLenModel * entityScale;
                    }
                }
                for (SimChain& ch : g.chains)
                {
                    ch.currRootFrame = g.particles[ch.firstParticle].animTo;
                    if (fresh) { ch.prevRootStep = ch.currRootStep = ch.currRootFrame; }
                }
            }

            // Build current-frame body capsules in simOrigin-local space (zero allocations once sized)
            rt.prevCapsules.swap(rt.capsules);
            rt.capsules.clear();
            const auto bodies = allBodies.subspan(job.firstBody, job.bodyCount);
            for (const auto& b : bodies)
            {
                if (!b.restCapsules || !b.sk || b.sk->skinMatrices.empty()) continue;
                const Vec3 bOrigin = (b.worldPos - rt.simOrigin).toFloat();
                const f32 bScale = (std::max)({
                    Vec3(b.worldLinear.m._11, b.worldLinear.m._12, b.worldLinear.m._13).length(),
                    Vec3(b.worldLinear.m._21, b.worldLinear.m._22, b.worldLinear.m._23).length(),
                    Vec3(b.worldLinear.m._31, b.worldLinear.m._32, b.worldLinear.m._33).length(),
                    1e-4f
                });
                for (const BodyCapsule& r : *b.restCapsules)
                {
                    if (r.joint >= b.sk->skinMatrices.size() || rt.capsules.size() >= 64) continue;
                    if (b.isSelf && r.joint < rt.isDynamicBone.size() && rt.isDynamicBone[r.joint] != 0u) continue;
                    const f32 rad = r.radius * bScale;
                    if (rad < 0.014f) continue;
                    const Mat4& J = b.sk->skinMatrices[r.joint];
                    const Vec3 a = bOrigin + b.worldLinear.transformVector(J.transformPoint(r.a));
                    const Vec3 c = bOrigin + b.worldLinear.transformVector(J.transformPoint(r.b));
                    rt.capsules.push_back({ a, c, a, c, rad });
                }
            }
            const bool matchedPrevCaps = !teleported && rt.prevCapsules.size() == rt.capsules.size();
            for (usize i = 0; i < rt.capsules.size(); ++i)
            {
                if (matchedPrevCaps) { rt.capsules[i].prevA = rt.prevCapsules[i].a; rt.capsules[i].prevB = rt.prevCapsules[i].b; }
                else { rt.capsules[i].prevA = rt.capsules[i].a; rt.capsules[i].prevB = rt.capsules[i].b; }
            }

            // Ground plane in simOrigin-local space
            rt.hasGround = job.hasGround;
            if (job.hasGround)
            {
                rt.groundPointLocal = Vec3{ entityOriginLocal.x, job.groundY - static_cast<f32>(rt.simOrigin.y), entityOriginLocal.z };
                rt.groundNormal     = job.groundNormal;
            }

            if (teleported)
            {
                rt.initialized = true;
                rt.sleeping    = false;
                rt.sleepFrames = 0;
                rt.accum       = 0.0f;
            }

            // Check wake/sleep condition
            const f32 windMag = job.windWorld.length() + job.push.length();
            if (rt.sleeping)
            {
                if (teleported || maxAnimDelta > 1e-4f || windMag > 0.10f)
                {
                    rt.sleeping    = false;
                    rt.sleepFrames = 0;
                }
                else
                {
                    // Fast path: sleeping character skips all physics substeps!
                    job.wasSleeping = true;
                    rt.prevEntityPos    = job.worldPos;
                    rt.prevEntityLinear = job.worldLinear;
                    if (rt.settledLocalRotations.size() == skel.bones.size())
                    {
                        Pose& pose = rt.animatedPose;
                        for (usize bi = 0; bi < skel.bones.size(); ++bi)
                            if (rt.isDynamicBone[bi]) pose.rotations[bi] = rt.settledLocalRotations[bi];
                        computeModelMatrices(skel, pose, rt.simModelScratch);
                        sk.boneModelPositions.resize(skel.bones.size());
                        sk.skinMatrices.resize(skel.bones.size());
                        for (usize i = 0; i < skel.bones.size(); ++i)
                        {
                            sk.boneModelPositions[i] = rt.simModelScratch[i].getTranslation();
                            sk.skinMatrices[i]       = skel.bones[i].inverseBindMatrix * rt.simModelScratch[i];
                        }
                        sk.boneModelMatrices = rt.simModelScratch;
                        sk.poseRevision = (sk.poseRevision + 1) & ~SkinnedMeshComponent::kOnlyPose;
                    }
                    return;
                }
            }

            // Advance fixed-step accumulator when simulating and dt > 0
            const f32 frameDt = (job.simulate && job.dt > 0.0f) ? (std::min)(job.dt, 0.1f) : 0.0f;
            u32 fixedSteps = 0;
            if (frameDt > 0.0f && !teleported)
            {
                rt.accum += frameDt;
                while (rt.accum >= kFixedDt - 1e-5f && fixedSteps < 4)
                {
                    rt.accum = (std::max)(0.0f, rt.accum - kFixedDt);
                    ++fixedSteps;
                }
                if (rt.accum > kFixedDt * 2.0f) rt.accum = 0.0f;
            }

            // Run fixed 60 Hz steps (with small XPBD substeps inside each fixed step)
            f32 maxSpeed = 0.0f;
            if (fixedSteps > 0)
            {
                for (u32 fs = 0; fs < fixedSteps; ++fs)
                {
                    const f32 f0 = static_cast<f32>(fs) / static_cast<f32>(fixedSteps);
                    const f32 f1 = static_cast<f32>(fs + 1) / static_cast<f32>(fixedSteps);

                    // Save previous fixed-step positions before advancing
                    for (SimGroup& g : rt.groups)
                    {
                        for (SimParticle& p : g.particles) p.prevStepPos = p.currStepPos;
                        for (SimChain& ch : g.chains) ch.prevRootStep = ch.currRootStep;
                    }

                    for (SimGroup& g : rt.groups)
                    {
                        if (!g.config.enabled || g.config.strength <= 1e-4f) continue;

                        const u32 substeps = static_cast<u32>(std::clamp(
                            static_cast<i32>(std::round(static_cast<f32>(g.config.substeps) * substepScale)), 1, 12));
                        const f32 h = kFixedDt / static_cast<f32>(substeps);
                        const f32 inertia = sat(g.config.inertia);
                        const f32 drag = std::clamp(g.config.drag, 0.0f, 30.0f);
                        const f32 margin = (std::max)(0.0f, g.config.bodyMargin) * entityScale;
                        const f32 friction = sat(g.config.friction);
                        const f32 sideStiff = sat(g.config.sideStiffness);
                        const f32 catches = (std::max)(0.0f, g.config.windMultiplier);
                        const Vec3 groupWind = job.windWorld * catches;
                        const Vec3 groupAir = (job.windGust * 0.62f + job.push) * catches;
                        const bool useBody = g.config.collideBody && !rt.capsules.empty();
                        const bool useGround = g.config.collideGround && rt.hasGround;

                        // Broadphase: compute group AABB and gather only nearby capsules
                        rt.activeCapsules.clear();
                        if (useBody)
                        {
                            Vec3 lo{ 1e9f, 1e9f, 1e9f }, hi{ -1e9f, -1e9f, -1e9f };
                            f32 maxR = margin + 0.15f;
                            for (const SimParticle& p : g.particles)
                            {
                                lo = { (std::min)(lo.x, p.pos.x), (std::min)(lo.y, p.pos.y), (std::min)(lo.z, p.pos.z) };
                                hi = { (std::max)(hi.x, p.pos.x), (std::max)(hi.y, p.pos.y), (std::max)(hi.z, p.pos.z) };
                                maxR = (std::max)(maxR, p.radius + margin + 0.15f);
                            }
                            lo -= Vec3{ maxR, maxR, maxR };
                            hi += Vec3{ maxR, maxR, maxR };
                            for (const SimCapsule& c : rt.capsules)
                            {
                                const f32 r = c.radius + maxR;
                                if ((std::max)(c.a.x, c.b.x) + r < lo.x || (std::min)(c.a.x, c.b.x) - r > hi.x) continue;
                                if ((std::max)(c.a.y, c.b.y) + r < lo.y || (std::min)(c.a.y, c.b.y) - r > hi.y) continue;
                                if ((std::max)(c.a.z, c.b.z) + r < lo.z || (std::min)(c.a.z, c.b.z) - r > hi.z) continue;
                                rt.activeCapsules.push_back(c);
                            }
                        }

                        // Substep loop (Macklin et al. 2019: small steps, 1 Gauss-Seidel pass per step)
                        for (u32 sub = 0; sub < substeps; ++sub)
                        {
                            const f32 frac = f0 + (f1 - f0) * (static_cast<f32>(sub + 1) / static_cast<f32>(substeps));
                            const f32 subTime = rt.simTime + h * static_cast<f32>(sub + 1);

                            // 1. Predict & integrate
                            for (SimParticle& p : g.particles)
                            {
                                const Vec3 target = Vec3::lerp(p.animFrom, p.animTo, frac);
                                if (p.invMass == 0.0f)
                                {
                                    const Vec3 oldP = p.pos;
                                    p.pos = target;
                                    p.vel = (p.pos - oldP) * (1.0f / h);
                                    continue;
                                }

                                // If inertia < 1, carry part of the root's frame translation rigidly (less whip during sprints)
                                const SimParticle& rootP = g.particles[g.chains[static_cast<usize>(p.chainIndex)].firstParticle];
                                if (inertia < 0.999f)
                                {
                                    p.pos += rootP.vel * (h * (1.0f - inertia));
                                }

                                const Vec3 oldP = p.pos;
                                const Vec3 gravAccel{ 0.0f, -9.81f * p.gravity, 0.0f };
                                const Vec3 worldAbs = (rt.simOrigin + DVec3(oldP)).toFloat();
                                const f32 flutter = evalWindGust(worldAbs, groupWind, subTime);
                                const Vec3 windForce = job.sharedAir ? (groupAir + groupWind * (0.6f * (flutter - 0.62f))) * p.wind : groupWind * (p.wind * flutter);
                                const Vec3 airAccel  = (windForce - p.vel) * drag;
                                const f32 dampRate   = p.damping * 14.0f;  // 0..1 -> 0..14 / s
                                p.vel = (p.vel + (gravAccel + airAccel) * h) * (1.0f / (1.0f + h * dampRate));
                                p.pos = oldP + p.vel * h;

                                // Stiffness pull toward animated pose (substep-rate invariant)
                                if (p.stiffness > 1e-4f)
                                {
                                    const f32 alpha = p.stiffness >= 0.999f ? 1.0f : (1.0f - std::pow(1.0f - p.stiffness, h * 15.0f));
                                    p.pos = Vec3::lerp(p.pos, target, alpha);
                                }

                                // Stash oldP in animPrev? No — keep oldP in renderPos temporarily during substep!
                                p.renderPos = oldP;
                            }

                            // 2. Top-down distance constraints (exact bone length)
                            auto enforceLengths = [&]() {
                                for (SimParticle& p : g.particles)
                                {
                                    if (p.parentParticle < 0) continue;
                                    const Vec3& parPos = g.particles[static_cast<usize>(p.parentParticle)].pos;
                                    Vec3 d = p.pos - parPos;
                                    const f32 len = d.length();
                                    if (len > 1e-6f) p.pos = parPos + d * (p.restLenWorld / len);
                                    else p.pos = parPos + Vec3{ 0.0f, -p.restLenWorld, 0.0f };
                                }
                            };
                            enforceLengths();

                            // 3. Sideways tie constraints between neighbouring chains
                            if (!g.sideLinks.empty() && sideStiff > 1e-4f)
                            {
                                for (const SimSideLink& link : g.sideLinks)
                                {
                                    SimParticle& pa = g.particles[link.a];
                                    SimParticle& pb = g.particles[link.b];
                                    const Vec3 d = pb.pos - pa.pos;
                                    const f32 len = d.length();
                                    if (len < 1e-6f) continue;
                                    const f32 rest = link.restLenModel * entityScale;
                                    const f32 corr = (len - rest) * sideStiff * 0.5f;
                                    const Vec3 dir = d * (1.0f / len);
                                    pa.pos += dir * corr;
                                    pb.pos -= dir * corr;
                                }
                                enforceLengths();
                            }

                            // 4. Per-joint cone angle limits around animated parent direction
                            if (g.hasConeLimit)
                            {
                                for (SimParticle& p : g.particles)
                                {
                                    if (p.parentParticle < 0) continue;
                                    const SimParticle& par = g.particles[static_cast<usize>(p.parentParticle)];
                                    const Vec3 parTarget   = Vec3::lerp(par.animFrom, par.animTo, frac);
                                    const Vec3 myTarget    = Vec3::lerp(p.animFrom, p.animTo, frac);
                                    Vec3 refDir = myTarget - parTarget;
                                    if (par.parentParticle >= 0)
                                    {
                                        // Rotate animated segment direction by the parent segment's simulated swing
                                        const SimParticle& gp = g.particles[static_cast<usize>(par.parentParticle)];
                                        const Vec3 gpTarget = Vec3::lerp(gp.animFrom, gp.animTo, frac);
                                        const Quat swing = quatFromTo(parTarget - gpTarget, par.pos - gp.pos);
                                        refDir = swing.rotate(refDir);
                                    }
                                    const f32 rLen = refDir.length();
                                    if (rLen < 1e-6f) continue;
                                    refDir *= (1.0f / rLen);
                                    p.lastConeAxis = refDir;

                                    const Vec3 d = p.pos - par.pos;
                                    const f32 dLen = d.length();
                                    if (dLen < 1e-6f) continue;
                                    const Vec3 curDir = d * (1.0f / dLen);
                                    const f32 cosA = Vec3::dot(curDir, refDir);
                                    if (cosA < g.cosConeLimit)
                                    {
                                        Vec3 perp = curDir - refDir * cosA;
                                        const f32 pLen = perp.length();
                                        if (pLen > 1e-6f) perp *= (1.0f / pLen);
                                        else
                                        {
                                            perp = Vec3::cross(refDir, std::abs(refDir.y) < 0.9f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 }).normalized();
                                        }
                                        const Vec3 clamped = refDir * g.cosConeLimit + perp * g.sinConeLimit;
                                        p.pos = par.pos + clamped * p.restLenWorld;
                                    }
                                }
                            }

                            // 5. Body capsule collisions (test particle + parent-segment midpoint against capsules)
                            auto resolveCollisions = [&](bool applyFriction) {
                                if (!rt.activeCapsules.empty())
                                {
                                    for (SimParticle& p : g.particles)
                                    {
                                        if (p.invMass == 0.0f) continue;
                                        const Vec3& parPos = g.particles[static_cast<usize>(p.parentParticle)].pos;
                                        for (const SimCapsule& c : rt.activeCapsules)
                                        {
                                            const Vec3 ca = Vec3::lerp(c.prevA, c.a, frac);
                                            const Vec3 cb = Vec3::lerp(c.prevB, c.b, frac);
                                            const f32 reach = c.radius + p.radius * entityScale + margin;

                                            // Particle vs capsule
                                            f32 tSeg = 0.0f;
                                            const Vec3 cl = closestOnSegment(p.pos, ca, cb, tSeg);
                                            Vec3 d = p.pos - cl;
                                            const f32 distSq = d.lengthSq();
                                            if (distSq < reach * reach)
                                            {
                                                const f32 dist = std::sqrt(distSq);
                                                const Vec3 normal = dist > 1e-5f ? (d * (1.0f / dist)) : Vec3{ 0, 0, 1 };
                                                p.pos = cl + normal * reach;
                                                if (applyFriction && friction > 1e-4f)
                                                {
                                                    const Vec3 limbStep = Vec3::lerp(c.a - c.prevA, c.b - c.prevB, tSeg) * (1.0f / static_cast<f32>(substeps));
                                                    const Vec3 slip = (p.pos - p.renderPos) - limbStep;
                                                    p.pos -= (slip - normal * Vec3::dot(slip, normal)) * friction;
                                                }
                                            }

                                            // Segment midpoint vs capsule (prevents long bone chord clipping through knees/thighs)
                                            const Vec3 mid = (parPos + p.pos) * 0.5f;
                                            f32 tMid = 0.0f;
                                            const Vec3 clM = closestOnSegment(mid, ca, cb, tMid);
                                            Vec3 dm = mid - clM;
                                            const f32 midReach = reach * 0.92f;
                                            const f32 dmsq = dm.lengthSq();
                                            if (dmsq < midReach * midReach)
                                            {
                                                const f32 dmLen = std::sqrt(dmsq);
                                                const Vec3 normal = dmLen > 1e-5f ? (dm * (1.0f / dmLen)) : Vec3{ 0, 0, 1 };
                                                const f32 push = (midReach - dmLen) * 1.4f;
                                                p.pos += normal * push;
                                            }
                                        }
                                    }
                                }

                                // Ground plane collision
                                if (useGround)
                                {
                                    const Vec3& gn = rt.groundNormal;
                                    const Vec3& gp = rt.groundPointLocal;
                                    const f32 gOff = (std::max)(0.0f, g.config.groundOffset);
                                    for (SimParticle& p : g.particles)
                                    {
                                        if (p.invMass == 0.0f) continue;
                                        const f32 minH = p.radius * entityScale + gOff;
                                        const f32 hAbove = Vec3::dot(p.pos - gp, gn);
                                        if (hAbove < minH)
                                        {
                                            p.pos += gn * (minH - hAbove);
                                            if (applyFriction && friction > 1e-4f)
                                            {
                                                const Vec3 slip = p.pos - p.renderPos;
                                                p.pos -= (slip - gn * Vec3::dot(slip, gn)) * friction;
                                            }
                                        }
                                    }
                                }
                            };

                            resolveCollisions(true);

                            // Final length projection + light capsule re-push to satisfy both length <= 2% and non-penetration
                            enforceLengths();
                            if (!rt.activeCapsules.empty() || useGround)
                            {
                                resolveCollisions(false);
                                // Clamp any residual stretch strictly within 1% of rest length
                                for (SimParticle& p : g.particles)
                                {
                                    if (p.parentParticle < 0) continue;
                                    const Vec3& parPos = g.particles[static_cast<usize>(p.parentParticle)].pos;
                                    const Vec3 d = p.pos - parPos;
                                    const f32 len = d.length();
                                    if (len > p.restLenWorld * 1.008f && len > 1e-6f)
                                        p.pos = parPos + d * ((p.restLenWorld * 1.008f) / len);
                                }
                            }

                            // 6. Update velocities (clamped to prevent explosion)
                            const f32 invH = 1.0f / h;
                            for (SimParticle& p : g.particles)
                            {
                                if (p.invMass == 0.0f) continue;
                                p.vel = (p.pos - p.renderPos) * invH;
                                const f32 spd = p.vel.length();
                                if (spd > 35.0f) p.vel *= (35.0f / spd);
                            }
                        }

                        // Commit fixed step state
                        for (SimParticle& p : g.particles)
                        {
                            p.currStepPos = p.pos;
                            if (p.invMass > 0.0f) maxSpeed = (std::max)(maxSpeed, p.vel.length());
                        }
                        for (SimChain& ch : g.chains)
                        {
                            ch.currRootStep = g.particles[ch.firstParticle].currStepPos;
                        }
                    }
                    rt.simTime += kFixedDt;
                }

                // Update sleep counter
                if (maxSpeed < comp.sleepSpeed && maxAnimDelta < 1e-4f && windMag < 0.05f)
                {
                    if (++rt.sleepFrames >= 12) rt.sleeping = true;
                }
                else
                {
                    rt.sleepFrames = 0;
                }
            }

            // Store animPrev for next frame
            for (SimGroup& g : rt.groups)
                for (SimParticle& p : g.particles) p.animPrev = p.animTo;
            rt.prevEntityPos    = job.worldPos;
            rt.prevEntityLinear = job.worldLinear;

            // Interpolate rendered positions between prevStepPos and currStepPos with rigid root anchor (0 root lag!)
            // Keeping the same accum/kFixedDt when paused (dt == 0) guarantees zero pop on pause.
            const f32 interpAlpha = sat(rt.accum / kFixedDt);
            for (SimGroup& g : rt.groups)
            {
                if (!g.config.enabled || g.config.strength <= 1e-4f) continue;
                job.chainsRun    += static_cast<u32>(g.chains.size());
                job.particlesRun += static_cast<u32>(g.particles.size());

                for (const SimChain& ch : g.chains)
                {
                    const Vec3 interpRoot = Vec3::lerp(ch.prevRootStep, ch.currRootStep, interpAlpha);
                    const Vec3 rootDelta  = ch.currRootFrame - interpRoot;
                    for (u32 k = ch.firstParticle; k < ch.firstParticle + ch.particleCount; ++k)
                    {
                        SimParticle& p = g.particles[k];
                        p.renderPos = Vec3::lerp(p.prevStepPos, p.currStepPos, interpAlpha) + rootDelta;
                    }
                }
            }

            // Write back twist-preserving rotations (minimum-arc swing in entity model space, top-down)
            Pose& pose = rt.animatedPose;
            rt.simModelScratch = animModel;
            std::vector<Mat4>& simModel = rt.simModelScratch;

            for (const SimGroup& g : rt.groups)
            {
                if (!g.config.enabled) continue;
                const f32 blend = sat(g.config.strength * lodWeight);
                if (blend <= 1e-4f) continue;

                for (const SimParticle& p : g.particles)
                {
                    if (p.boneIndex < 0 || p.childParticle < 0) continue;
                    const usize bi = static_cast<usize>(p.boneIndex);
                    const i32 parentBone = skel.bones[bi].parentIndex;
                    const Mat4 parentModel = (parentBone >= 0) ? simModel[static_cast<usize>(parentBone)] : Mat4::identity();
                    const Mat4 predModel   = Mat4::trs(pose.positions[bi], pose.rotations[bi], pose.scales[bi]) * parentModel;

                    const SimParticle& childP = g.particles[static_cast<usize>(p.childParticle)];
                    Vec3 predChildModelPos;
                    if (childP.boneIndex >= 0)
                    {
                        const usize ci = static_cast<usize>(childP.boneIndex);
                        const Mat4 predChild = Mat4::trs(pose.positions[ci], pose.rotations[ci], pose.scales[ci]) * predModel;
                        predChildModelPos = predChild.getTranslation();
                    }
                    else
                    {
                        predChildModelPos = predModel.transformPoint(childP.endLocalOffset);
                    }

                    const Vec3 boneModelPos    = predModel.getTranslation();
                    const Vec3 simChildModel   = simToModel(childP.renderPos);
                    const Vec3 fromDir         = predChildModelPos - boneModelPos;
                    const Vec3 toDir           = simChildModel - boneModelPos;

                    if (fromDir.lengthSq() > 1e-8f && toDir.lengthSq() > 1e-8f)
                    {
                        const Quat deltaModel = quatFromTo(fromDir, toDir);  // swing only, preserves twist!
                        const Quat parentRot  = (parentBone >= 0) ? extractRotation(parentModel) : Quat::identity();
                        const Quat predRot    = extractRotation(predModel);
                        const Quat solvedModel = (deltaModel * predRot).normalized();
                        const Quat solvedLocal = (parentRot.conjugate() * solvedModel).normalized();
                        pose.rotations[bi]     = blend >= 0.9999f ? solvedLocal : Quat::slerp(pose.rotations[bi], solvedLocal, blend);
                    }
                    simModel[bi] = Mat4::trs(pose.positions[bi], pose.rotations[bi], pose.scales[bi]) * parentModel;
                }
            }

            // Recompute full model & skinning palette cleanly (handles any non-dynamic children attached under dynamic bones)
            computeModelMatrices(skel, pose, simModel);
            sk.boneModelPositions.resize(skel.bones.size());
            sk.skinMatrices.resize(skel.bones.size());
            for (usize i = 0; i < skel.bones.size(); ++i)
            {
                sk.boneModelPositions[i] = simModel[i].getTranslation();
                sk.skinMatrices[i]       = skel.bones[i].inverseBindMatrix * simModel[i];
            }
            sk.boneModelMatrices = simModel;
            sk.poseRevision = (sk.poseRevision + 1) & ~SkinnedMeshComponent::kOnlyPose;

            if (rt.sleeping) rt.settledLocalRotations = pose.rotations;
            job.wasActive = true;
        }
    }

    // =================================================================================
    // Scene-level parallel update (Phase 2 of AnimSystem::updateSceneAnimations)
    // =================================================================================
    void updateSceneDynamicBones(Scene& scene, const AssetDatabase& assets,
                                 f32 dt, bool advanceTime, bool inPlayMode,
                                 const DVec3* cameraPos, JobSystem* jobs)
    {
        if (!dynamicBonesEnabled())
        {
            std::lock_guard lock(g_statsMutex);
            g_lastStats = {};
            return;
        }

        const auto tStart = std::chrono::steady_clock::now();

        // Sample engine wind from first EnvironmentComponent (matches WorldRenderer.cpp)
        Vec3 windWorld{};
        scene.registry().each<EnvironmentComponent>([&](ecs::EntityId, const EnvironmentComponent& env) {
            const f32 hRad = env.cloudWindHeading * kDegToRad;
            const f32 speed = std::clamp(env.cloudWindSpeed, 0.0f, 36.0f);
            windWorld = Vec3{ std::cos(hRad), 0.0f, std::sin(hRad) } * (speed * 0.28f);  // gentle cloth/garment wind scale
        });

        const AirNow& air = scene.air();  // T26.3
        if (air.shared) windWorld = Vec3{ air.wind.x, 0.0f, air.wind.z } * 0.28f;

        // Persistent scratch vectors -> zero per-frame allocations
        static thread_local std::vector<DynamicBoneJob> jobList;
        static thread_local std::vector<DynamicBoneJob::BodyRef> bodyRefs;
        jobList.clear();
        bodyRefs.clear();

        auto& reg = scene.registry();
        reg.each<DynamicBonesComponent, SkinnedMeshComponent>([&](ecs::EntityId e, DynamicBonesComponent& db, SkinnedMeshComponent& sk) {
            if (!db.enabled || db.suppressedByCloth) return;
            if (!inPlayMode && !db.previewInEdit) return;
            const SkeletonAsset* skel = assets.skeleton(sk.skeleton.id);
            if (!skel || skel->bones.empty()) return;

            DynamicBoneJob job{};
            job.entity    = e;
            job.sk        = &sk;
            job.comp      = &db;
            job.skel      = skel;
            job.windWorld = windWorld;
            job.dt        = advanceTime ? dt : 0.0f;
            job.simulate  = advanceTime;
            computeEntityWorld(scene, e, job.worldLinear, job.worldPos);
            if (air.shared)
            {
                const Vec3 at = job.worldPos.toFloat() + Vec3{ 0.0f, 1.0f, 0.0f };
                job.sharedAir = true;
                job.push      = airPushes(air, at) * 0.5f;
                job.windGust  = (airAt(air, at) - job.push * 2.0f) * 0.28f;
            }

            if (cameraPos)
            {
                job.hasCamera  = true;
                job.cameraDist = static_cast<f32>((job.worldPos - *cameraPos).length());
            }

            // Ground height query on main thread (safe for parallel jobs)
            f32 gh = 0.0f;
            Vec3 gn{ 0, 1, 0 };
            if (groundFor(scene, job.worldPos, gh, gn))
            {
                job.hasGround    = true;
                job.groundY      = gh;
                job.groundNormal = gn;
            }
            else
            {
                job.hasGround    = true;
                job.groundY      = 0.0f;
                job.groundNormal = { 0, 1, 0 };
            }
            // Well below it: in a cellar or a cave. That ground is a ceiling.
            if (job.worldPos.y < static_cast<f64>(job.groundY) - 0.5) job.hasGround = false;

            // Gather body capsule sources: self + sibling skinned meshes under same parent (e.g. Hero Body + Hero Coat)
            job.firstBody = static_cast<u32>(bodyRefs.size());
            auto addBody = [&](ecs::EntityId be, bool isSelf) {
                const auto* bsk = reg.tryGet<SkinnedMeshComponent>(be);
                const auto* bmr = reg.tryGet<MeshRendererComponent>(be);
                if (!bsk || !bmr || bsk->skinMatrices.empty()) return;
                const MeshAsset* mesh = assets.mesh(bmr->mesh.id);
                if (!mesh || !mesh->skinned || mesh->cpuVertices.empty() || mesh->cpuSkinWeights.empty()) return;
                if (reg.has<ClothComponent>(be)) return;
                DynamicBoneJob::BodyRef br{};
                br.sk           = bsk;
                br.restCapsules = &content::bodiesOf(assets, *mesh, bsk->skeleton.id, 0.80f);
                br.isSelf       = isSelf;
                if (isSelf) { br.worldLinear = job.worldLinear; br.worldPos = job.worldPos; }
                else computeEntityWorld(scene, be, br.worldLinear, br.worldPos);
                bodyRefs.push_back(br);
            };
            addBody(e, true);
            const ecs::EntityId parent = scene.parentOf(e);
            if (scene.isValid(parent))
            {
                for (const ecs::EntityId sib : scene.childrenOf(parent))
                {
                    if (sib != e) addBody(sib, false);
                }
            }
            job.bodyCount = static_cast<u32>(bodyRefs.size()) - job.firstBody;
            jobList.push_back(job);
        });

        if (jobList.empty())
        {
            std::lock_guard lock(g_statsMutex);
            g_lastStats = {};
            return;
        }

        const std::span<DynamicBoneJob> spanJobs = jobList;
        const std::span<const DynamicBoneJob::BodyRef> spanBodies = bodyRefs;
        if (jobs && spanJobs.size() > 1)
        {
            jobs->parallelFor(spanJobs.size(), 1, [&](usize begin, usize end) {
                for (usize i = begin; i < end; ++i) stepEntity(spanJobs[i], spanBodies);
            }, jobs->frameThreads());
        }
        else
        {
            for (DynamicBoneJob& j : spanJobs) stepEntity(j, spanBodies);
        }

        const f32 ms = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - tStart).count();
        DynamicBonesStats st{};
        st.lastCpuMs = ms;
        for (const DynamicBoneJob& j : spanJobs)
        {
            if (j.wasActive) ++st.activeComponents;
            if (j.wasSleeping) ++st.sleepingComponents;
            st.activeChains    += j.chainsRun;
            st.activeParticles += j.particlesRun;
        }
        std::lock_guard lock(g_statsMutex);
        g_lastStats = st;
    }

    // =================================================================================
    // Bake to Clip
    // =================================================================================
    AnimClipAsset bakeDynamicBonesToClip(
        Scene& scene, ecs::EntityId entity, const AssetDatabase& assets,
        f32 durationSeconds, u32 sampleRateHz, f32 warmupSeconds)
    {
        AnimClipAsset clip{};
        clip.name     = "Baked Dynamic Bones";
        clip.duration = (std::max)(durationSeconds, 0.1f);
        clip.looping  = true;

        if (!scene.isValid(entity)) return clip;
        auto& reg = scene.registry();
        const auto* skOrig = reg.tryGet<SkinnedMeshComponent>(entity);
        const auto* dbOrig = reg.tryGet<DynamicBonesComponent>(entity);
        if (!skOrig || !dbOrig) return clip;
        const SkeletonAsset* skel = assets.skeleton(skOrig->skeleton.id);
        if (!skel || skel->bones.empty()) return clip;

        const std::string entName = scene.name(entity);
        clip.name = std::format("{} (Baked)", entName);

        // Build isolated temporary scene so baking never mutates live scene state!
        Scene temp;
        const ecs::EntityId e = temp.createEntity(entName);
        Mat4 wLin{};
        DVec3 wPos{};
        computeEntityWorld(scene, entity, wLin, wPos);
        auto& tr = temp.transform(e);
        tr.position = wPos;
        tr.rotation = extractRotation(wLin);
        tr.scale    = {
            Vec3(wLin.m._11, wLin.m._12, wLin.m._13).length(),
            Vec3(wLin.m._21, wLin.m._22, wLin.m._23).length(),
            Vec3(wLin.m._31, wLin.m._32, wLin.m._33).length()
        };

        auto& sk = temp.registry().emplace<SkinnedMeshComponent>(e, *skOrig);
        sk.playing = true;
        sk.animTime = 0.0f;
        auto& db = temp.registry().emplace<DynamicBonesComponent>(e);
        db.groups           = dbOrig->groups;
        db.enabled          = true;
        db.previewInEdit    = true;
        db.lodNearDistance  = 1e6f;
        db.lodFarDistance   = 1e6f;
        db.sleepSpeed       = 0.0f;
        db.teleportDistance = dbOrig->teleportDistance;

        if (const auto* mr = reg.tryGet<MeshRendererComponent>(entity))
            temp.registry().emplace<MeshRendererComponent>(e, *mr);

        // The other parts of the character: the chains collide with its body.
        const ecs::EntityId whole = temp.createEntity("Character");
        temp.setParent(e, whole);
        if (const ecs::EntityId above = scene.parentOf(entity); scene.isValid(above))
            for (const ecs::EntityId sib : scene.childrenOf(above))
            {
                const auto* sibSk = sib == entity ? nullptr : reg.tryGet<SkinnedMeshComponent>(sib);
                const auto* sibMr = reg.tryGet<MeshRendererComponent>(sib);
                if (!sibSk || !sibMr || reg.has<ClothComponent>(sib)) continue;
                const ecs::EntityId copy = temp.createEntity(scene.name(sib), whole);
                Mat4 l{};
                DVec3 at{};
                computeEntityWorld(scene, sib, l, at);
                auto& t = temp.transform(copy);
                t.position = at;
                t.rotation = extractRotation(l);
                t.scale    = { Vec3(l.m._11, l.m._12, l.m._13).length(), Vec3(l.m._21, l.m._22, l.m._23).length(), Vec3(l.m._31, l.m._32, l.m._33).length() };
                auto& s = temp.registry().emplace<SkinnedMeshComponent>(copy, *sibSk);
                s.playing  = true;
                s.animTime = 0.0f;
                temp.registry().emplace<MeshRendererComponent>(copy, *sibMr);
            }

        // Copy EnvironmentComponent so wind matches the scene
        reg.each<EnvironmentComponent>([&](ecs::EntityId, const EnvironmentComponent& env) {
            const ecs::EntityId ee = temp.createEntity("Env");
            temp.registry().emplace<EnvironmentComponent>(ee, env);
        });

        const bool prevGlobal = dynamicBonesEnabled();
        setDynamicBonesEnabled(true);

        const u32 hz = std::clamp(sampleRateHz, 15u, 120u);
        const f32 dt = 1.0f / static_cast<f32>(hz);
        const u32 warmupFrames = static_cast<u32>(std::round((std::max)(0.0f, warmupSeconds) * static_cast<f32>(hz)));
        for (u32 i = 0; i < warmupFrames; ++i)
            updateSceneAnimations(temp, assets, dt, true, nullptr);

        const u32 totalFrames = (std::max)(2u, static_cast<u32>(std::ceil(clip.duration * static_cast<f32>(hz))) + 1u);
        clip.tracks.resize(skel->bones.size());
        for (usize b = 0; b < skel->bones.size(); ++b)
        {
            clip.tracks[b].boneIndex = static_cast<i32>(b);
            clip.tracks[b].boneName  = skel->bones[b].name;
            clip.tracks[b].positions.reserve(totalFrames);
            clip.tracks[b].rotations.reserve(totalFrames);
        }

        for (u32 f = 0; f < totalFrames; ++f)
        {
            const f32 t = (std::min)(static_cast<f32>(f) * dt, clip.duration);
            if (f > 0) updateSceneAnimations(temp, assets, dt, true, nullptr);
            else       updateSceneAnimations(temp, assets, 0.0f, true, nullptr);

            const auto& dbNow = temp.registry().get<DynamicBonesComponent>(e);
            if (dbNow.runtime.ptr && dbNow.runtime.ptr->hasAnimatedPose)
            {
                const Pose& p = dbNow.runtime.ptr->animatedPose;
                for (usize b = 0; b < skel->bones.size(); ++b)
                {
                    clip.tracks[b].positions.push_back({ t, p.positions[b] });
                    clip.tracks[b].rotations.push_back({ t, p.rotations[b] });
                }
            }
        }

        setDynamicBonesEnabled(prevGlobal);
        return clip;
    }

    // =================================================================================
    // T23.1 Demo Garment: 8-chain x 4-bone Skinned Battle Coat for the Hero
    // =================================================================================
    namespace
    {
        constexpr u32 kCoatChains = 8;
        constexpr u32 kCoatBonesPerChain = 4;

        // Clockwise from front-right (+28 deg) around the back (+-180 deg) to front-left (-28 deg).
        // Open at the very front so the striding legs push the coat panels cleanly apart!
        constexpr f32 kCoatAnglesDeg[kCoatChains] = {
            28.0f, 70.0f, 112.0f, 154.0f, -154.0f, -112.0f, -70.0f, -28.0f
        };
        constexpr const char* kCoatChainNames[kCoatChains] = {
            "CoatFR", "CoatR", "CoatBR", "CoatBackR", "CoatBackL", "CoatBL", "CoatL", "CoatFL"
        };

        Vec3 coatPointAt(f32 angleRad, f32 v) noexcept  // v = 0 waist (y=0.86), v = 1 hem (y=0.25)
        {
            const f32 y  = 0.86f - v * 0.61f;
            const f32 rx = 0.156f + v * 0.082f;
            const f32 rz = 0.136f + v * 0.080f;
            // Subtle outward drape at the back so the coat clears the hips and hangs cleanly below the tail
            const f32 backFlare = (std::max)(0.0f, -std::cos(angleRad)) * (0.012f + 0.028f * v);
            return { std::sin(angleRad) * rx, y, std::cos(angleRad) * (rz + backFlare) };
        }
    }

    SkeletonAsset makeHeroCoatSkeleton()
    {
        SkeletonAsset s = world::makeCreatureSkeleton();
        s.name = "Hero Coat Skeleton";
        const i32 hipsIdx = s.findBone("Hips");
        const Vec3 hipsPos = hipsIdx >= 0 ? s.bones[static_cast<usize>(hipsIdx)].restPosition : Vec3{ 0, 0.88f, 0 };

        for (u32 c = 0; c < kCoatChains; ++c)
        {
            const f32 ang = kCoatAnglesDeg[c] * kDegToRad;
            i32 parent = hipsIdx;
            Vec3 parentWorld = hipsPos;
            for (u32 b = 0; b < kCoatBonesPerChain; ++b)
            {
                const f32 v = static_cast<f32>(b) / static_cast<f32>(kCoatBonesPerChain);
                const Vec3 at = coatPointAt(ang, v);
                BoneInfo bi{};
                bi.name              = std::format("{}_{}", kCoatChainNames[c], b + 1);
                bi.parentIndex       = parent;
                bi.restPosition      = at - parentWorld;
                bi.restRotation      = Quat::identity();
                bi.restScale         = { 1, 1, 1 };
                bi.inverseBindMatrix = Mat4::translation(-at);
                parent = static_cast<i32>(s.bones.size());
                parentWorld = at;
                s.bones.push_back(std::move(bi));
            }
        }
        return s;
    }

    MeshData makeHeroCoatMesh(u32 cols, u32 rows)
    {
        const SkeletonAsset skel = makeHeroCoatSkeleton();
        const u32 hipsBone = static_cast<u32>((std::max)(0, skel.findBone("Hips")));
        const u32 firstCoatBone = static_cast<u32>(skel.bones.size()) - kCoatChains * kCoatBonesPerChain;

        // Continuous open-front skirt/coat panel spanning kCoatAnglesDeg[0] (+28) clockwise around +180/-180 to kCoatAnglesDeg[7] (-28).
        // Unwrapped monotonic angle: +28 deg .. +332 deg (span = 304 deg).
        constexpr f32 kAngStartDeg = 28.0f;
        constexpr f32 kAngSpanDeg  = 304.0f;
        const u32 kCols = (std::max)(cols, 8u);
        const u32 kRows = (std::max)(rows, 6u);
        constexpr f32 kHalfThick = 0.0035f;

        MeshData m{};
        const u32 stride = kCols + 1;
        const u32 sideVerts = (kCols + 1) * (kRows + 1);
        m.vertices.resize(sideVerts * 2);
        m.skinWeights.resize(sideVerts * 2);

        auto pointGrid = [&](u32 col, u32 row) -> Vec3 {
            const f32 u = static_cast<f32>(col) / static_cast<f32>(kCols);
            const f32 v = static_cast<f32>(row) / static_cast<f32>(kRows);
            const f32 ang = (kAngStartDeg + u * kAngSpanDeg) * kDegToRad;
            Vec3 p = coatPointAt(ang, v);
            // Subtle tailored pleat wave along hem so folds catch light cleanly
            const f32 pleat = std::sin(u * kTwoPi * 8.0f) * 0.008f * v * v;
            p.x += std::sin(ang) * pleat;
            p.z += std::cos(ang) * pleat;
            // Taper the top waist row slightly inward to hug the hips cleanly
            if (v < 0.05f)
            {
                const f32 t = 1.0f - v / 0.05f;
                p.x *= 1.0f - 0.06f * t;
                p.z *= 1.0f - 0.06f * t;
                p.y += 0.025f * t;
            }
            return p;
        };

        for (u32 r = 0; r <= kRows; ++r)
        {
            const f32 v = static_cast<f32>(r) / static_cast<f32>(kRows);
            // Map v in [0, 1] to chain bone index bf in [0, 3]
            const f32 bf = std::clamp(v * static_cast<f32>(kCoatBonesPerChain) - 0.15f, 0.0f, static_cast<f32>(kCoatBonesPerChain - 1));
            const u32 b0 = static_cast<u32>(std::floor(bf));
            const u32 b1 = (std::min)(b0 + 1u, kCoatBonesPerChain - 1u);
            const f32 bw1 = bf - static_cast<f32>(b0), bw0 = 1.0f - bw1;

            for (u32 c = 0; c <= kCols; ++c)
            {
                const f32 u = static_cast<f32>(c) / static_cast<f32>(kCols);
                const Vec3 p  = pointGrid(c, r);
                const Vec3 pL = pointGrid(c > 0 ? c - 1 : c, r);
                const Vec3 pR = pointGrid(c < kCols ? c + 1 : c, r);
                const Vec3 pU = pointGrid(c, r > 0 ? r - 1 : r);
                const Vec3 pD = pointGrid(c, r < kRows ? r + 1 : r);

                const Vec3 tU = (pR - pL).normalized();
                const Vec3 tV = (pD - pU).normalized();
                Vec3 n = Vec3::cross(tV, tU);
                // Ensure normal points outward from Y axis
                if (n.x * p.x + n.z * p.z < 0.0f) n = -n;
                n = n.lengthSq() > 1e-8f ? n.normalized() : Vec3{ 0, 0, 1 };

                // Smooth bilinear skin weights across 2 adjacent chains x 2 vertical bones
                const f32 cf = u * static_cast<f32>(kCoatChains - 1);
                const u32 c0 = static_cast<u32>(std::floor(cf));
                const u32 c1 = (std::min)(c0 + 1u, kCoatChains - 1u);
                const f32 cw1 = cf - static_cast<f32>(c0), cw0 = 1.0f - cw1;

                SkinWeight sw{};
                if (v <= 0.055f)
                {
                    // Fitted waist belt anchored cleanly to Hips (no seam gap or waist bulge)
                    const f32 hipW = v <= 1e-4f ? 1.0f : std::clamp(1.0f - 0.30f * (v / 0.05f), 0.70f, 1.0f);
                    const u32 j00 = firstCoatBone + c0 * kCoatBonesPerChain;
                    const u32 j10 = firstCoatBone + c1 * kCoatBonesPerChain;
                    sw.joints[0] = hipsBone; sw.weights[0] = hipW;
                    sw.joints[1] = j00;      sw.weights[1] = (1.0f - hipW) * cw0;
                    sw.joints[2] = j10;      sw.weights[2] = (1.0f - hipW) * cw1;
                    sw.joints[3] = hipsBone; sw.weights[3] = 0.0f;
                }
                else
                {
                    const u32 j00 = firstCoatBone + c0 * kCoatBonesPerChain + b0;
                    const u32 j01 = firstCoatBone + c0 * kCoatBonesPerChain + b1;
                    const u32 j10 = firstCoatBone + c1 * kCoatBonesPerChain + b0;
                    const u32 j11 = firstCoatBone + c1 * kCoatBonesPerChain + b1;
                    if (v <= 0.11f)
                    {
                        const f32 hipW = std::clamp(0.70f - 0.45f * ((v - 0.05f) / 0.05f), 0.25f, 0.70f);
                        sw.joints[0] = hipsBone; sw.weights[0] = hipW;
                        sw.joints[1] = j00;      sw.weights[1] = (1.0f - hipW) * cw0;
                        sw.joints[2] = j10;      sw.weights[2] = (1.0f - hipW) * cw1;
                        sw.joints[3] = hipsBone; sw.weights[3] = 0.0f;
                    }
                    else
                    {
                        sw.joints[0] = j00; sw.weights[0] = cw0 * bw0;
                        sw.joints[1] = j01; sw.weights[1] = cw0 * bw1;
                        sw.joints[2] = j10; sw.weights[2] = cw1 * bw0;
                        sw.joints[3] = j11; sw.weights[3] = cw1 * bw1;
                    }
                    const f32 sum = sw.weights[0] + sw.weights[1] + sw.weights[2] + sw.weights[3];
                    if (sum > 1e-6f) for (f32& w : sw.weights) w /= sum;
                }

                const u32 iOut = r * stride + c;
                const u32 iIn  = sideVerts + iOut;
                m.vertices[iOut] = { p + n * kHalfThick,  n, Vec4(tU,  1.0f), { u * 2.0f, v } };
                m.vertices[iIn]  = { p - n * kHalfThick, -n, Vec4(tU, -1.0f), { u * 2.0f, v } };
                m.skinWeights[iOut] = sw;
                m.skinWeights[iIn]  = sw;
            }
        }

        // Front and back faces
        for (u32 r = 0; r < kRows; ++r)
        {
            for (u32 c = 0; c < kCols; ++c)
            {
                const u32 a = r * stride + c, b = a + 1, d = a + stride, e = d + 1;
                // Outer surface (facing outward)
                m.indices.insert(m.indices.end(), { a, b, e, a, e, d });
                // Inner surface (facing inward)
                const u32 a2 = sideVerts + a, b2 = sideVerts + b, d2 = sideVerts + d, e2 = sideVerts + e;
                m.indices.insert(m.indices.end(), { a2, e2, b2, a2, d2, e2 });
            }
        }

        // Close bottom hem and front vertical edges so the coat has visible cloth thickness
        for (u32 c = 0; c < kCols; ++c)
        {
            const u32 a = kRows * stride + c, b = a + 1;
            const u32 a2 = sideVerts + a, b2 = sideVerts + b;
            m.indices.insert(m.indices.end(), { a, b, b2, a, b2, a2 });
        }
        for (u32 r = 0; r < kRows; ++r)
        {
            const u32 a = r * stride, d = a + stride;
            m.indices.insert(m.indices.end(), { a, d, sideVerts + d, a, sideVerts + d, sideVerts + a });
            const u32 b = r * stride + kCols, e = b + stride;
            m.indices.insert(m.indices.end(), { b, sideVerts + e, e, b, sideVerts + b, sideVerts + e });
        }

        fixWindingToNormals(m);
        computeTangents(m);
        return m;
    }

    ecs::EntityId attachHeroCoat(Scene& scene, AssetDatabase& assets, ecs::EntityId heroRoot)
    {
        if (!scene.isValid(heroRoot)) return ecs::kNullEntity;

        const u64 skelId = AssetDatabase::idFromPath(kHeroCoatSkeleton);
        if (!assets.skeleton(skelId)) (void)assets.addSkeleton(kHeroCoatSkeleton, makeHeroCoatSkeleton());

        const u64 meshId = AssetDatabase::idFromPath(kHeroCoatMesh);
        if (!assets.mesh(meshId)) (void)assets.addMesh(kHeroCoatMesh, "Hero Coat", makeHeroCoatMesh(), false);

        const u64 matId = AssetDatabase::idFromPath(kHeroCoatMaterial);
        if (!assets.material(matId))
        {
            MaterialAsset mat{};
            mat.name           = "Hero Coat";
            mat.shadingModel   = ShadingModel::Cloth;
            mat.baseColor      = { 0.22f, 0.018f, 0.022f };
            mat.roughness      = 0.82f;
            mat.metallic       = 0.0f;
            mat.sheenColor     = { 0.44f, 0.11f, 0.09f };
            mat.sheenRoughness = 0.52f;
            (void)assets.addMaterial(kHeroCoatMaterial, std::move(mat));
        }

        auto& reg = scene.registry();
        const ecs::EntityId coat = scene.createEntity("Hero Coat", heroRoot);
        auto& mr = reg.emplace<MeshRendererComponent>(coat);
        mr.mesh.id     = meshId;
        mr.material.id = matId;

        auto& sk = reg.emplace<SkinnedMeshComponent>(coat);
        sk.skeleton.id  = skelId;
        sk.clip.id      = AssetDatabase::idFromPath(world::kCreatureIdle);
        sk.useAnimGraph = false;

        auto& db = reg.emplace<DynamicBonesComponent>(coat);
        DynamicBoneGroup g{};
        g.name = "Coat";
        applyDynamicBonePreset(g, DynamicBonePreset::Coat);
        g.radiusRoot    = 0.016f;
        g.radiusTip     = 0.016f;
        g.bodyMargin    = 0.024f;  // clears body fur + running thighs/shins without waist puffing
        g.stiffness     = { 0.28f, 0.12f, 0.03f };
        g.gravity       = { 0.95f, 1.00f, 1.00f };
        g.angleLimitDeg = 64.0f;
        g.sideStiffness = 0.60f;
        for (u32 c = 0; c < kCoatChains; ++c)
            g.roots.push_back(std::format("{}_1", kCoatChainNames[c]));
        db.groups = serializeDynamicBoneGroups(std::span(&g, 1));
        return coat;
    }

    // =================================================================================
    // Self-tests & CPU Benchmarks (20 chains x 4 bones and 100 chains x 4 bones)
    // =================================================================================
    std::string checkDynamicBones(AssetDatabase& testAssets)
    {
        const bool prevEnabled = dynamicBonesEnabled();
        setDynamicBonesEnabled(true);

        // Build a synthetic skeleton with N chains of 4 bones sticking out horizontally (+X).
        auto makeTestSkeleton = [](u32 chainCount, u32 bonesPerChain, f32 segLen) -> SkeletonAsset {
            SkeletonAsset s{};
            s.name = "DynBoneTestSkel";
            BoneInfo root{};
            root.name              = "Root";
            root.parentIndex       = -1;
            root.restPosition      = { 0, 1.5f, 0 };
            root.inverseBindMatrix = Mat4::translation({ 0, -1.5f, 0 });
            s.bones.push_back(root);

            for (u32 c = 0; c < chainCount; ++c)
            {
                const f32 ang = (static_cast<f32>(c) / static_cast<f32>((std::max)(1u, chainCount))) * kTwoPi;
                const Vec3 dir{ std::cos(ang), 0.0f, std::sin(ang) };
                i32 parent = 0;
                Vec3 parentWorld{ 0, 1.5f, 0 };
                for (u32 b = 0; b < bonesPerChain; ++b)
                {
                    const Vec3 at = parentWorld + (b == 0 ? dir * 0.25f : dir * segLen);
                    BoneInfo bi{};
                    bi.name              = std::format("C{}_{}", c, b);
                    bi.parentIndex       = parent;
                    bi.restPosition      = at - parentWorld;
                    bi.inverseBindMatrix = Mat4::translation(-at);
                    parent               = static_cast<i32>(s.bones.size());
                    parentWorld          = at;
                    s.bones.push_back(std::move(bi));
                }
            }
            return s;
        };

        auto makeRestPose = [&](u64 skelId) -> std::shared_ptr<const Pose> {
            auto p = std::make_shared<Pose>();
            p->setRestPose(*testAssets.skeleton(skelId));
            return p;
        };

        auto runChainOn = [&](Scene& sc, AssetDatabase& adb, u64 skelId, const DynamicBoneGroup& g, f32 dt, u32 steps,
                              std::function<void(u32, ecs::EntityId)> onStep = nullptr) -> ecs::EntityId {
            const ecs::EntityId e = sc.createEntity("TestChar");
            auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = skelId;
            sk.useAnimGraph = false;
            sk.givenPose    = makeRestPose(skelId);
            auto& db = sc.registry().emplace<DynamicBonesComponent>(e);
            db.groups          = serializeDynamicBoneGroups(std::span(&g, 1));
            db.lodNearDistance = 1e6f;
            db.lodFarDistance  = 1e6f;
            db.sleepSpeed      = 0.0f;
            for (u32 i = 0; i < steps; ++i)
            {
                if (onStep) onStep(i, e);
                updateSceneAnimations(sc, adb, dt, true, nullptr);
            }
            return e;
        };

        const f32 kSegLen = 0.20f;
        const u64 skel1Id = testAssets.addSkeleton("test://dynamic_bones/skel1", makeTestSkeleton(1, 4, kSegLen));

        // 1. Serialization round-trip
        {
            DynamicBoneGroup g{};
            g.name = "SkirtGroup";
            applyDynamicBonePreset(g, DynamicBonePreset::Skirt);
            g.roots = { "C0_0", "C1_0" };
            const std::string s = serializeDynamicBoneGroups(std::span(&g, 1));
            const auto back = deserializeDynamicBoneGroups(s);
            if (back.size() != 1 || back[0].name != "SkirtGroup" || back[0].roots.size() != 2 ||
                std::abs(back[0].stiffness.mid - g.stiffness.mid) > 1e-4f || back[0].closedRing != g.closedRing)
            {
                setDynamicBonesEnabled(prevEnabled);
                return "serialization round-trip mismatch";
            }
        }

        // 2. Chain hangs to rest length under gravity, NEVER longer than 2% over on any frame
        {
            Scene sc;
            DynamicBoneGroup g{};
            g.name = "Hang";
            g.roots = { "C0_0" };
            g.stiffness = { 0.0f, 0.0f, 0.0f };
            g.damping   = { 0.30f, 0.30f, 0.30f };
            g.gravity   = { 1.0f, 1.0f, 1.0f };
            g.wind      = { 0.0f, 0.0f, 0.0f };
            g.angleLimitDeg = 180.0f;
            g.collideBody   = false;
            g.collideGround = false;
            g.substeps      = 4;

            f32 maxStretchRatio = 0.0f;
            const ecs::EntityId e = runChainOn(sc, testAssets, skel1Id, g, 1.0f / 60.0f, 180, [&](u32 i, ecs::EntityId id) {
                if (i == 0) return;
                const auto& sk = sc.registry().get<SkinnedMeshComponent>(id);
                if (sk.boneModelPositions.size() < 5) return;
                for (usize b = 1; b + 1 < 5; ++b)
                {
                    const f32 len = (sk.boneModelPositions[b + 1] - sk.boneModelPositions[b]).length();
                    maxStretchRatio = (std::max)(maxStretchRatio, std::abs(len - kSegLen) / kSegLen);
                }
                DynamicBoneDebugData dbg;
                if (extractDynamicBoneDebug(sc.registry().get<DynamicBonesComponent>(id), dbg))
                {
                    for (const auto& seg : dbg.segments)
                    {
                        const f32 len = (seg.b - seg.a).length();
                        maxStretchRatio = (std::max)(maxStretchRatio, std::abs(len - kSegLen) / kSegLen);
                    }
                }
            });
            const auto& sk = sc.registry().get<SkinnedMeshComponent>(e);
            const f32 dropY = sk.boneModelPositions[1].y - sk.boneModelPositions[4].y;  // 3 segments = 0.60 m
            if (dropY < 0.54f)
            {
                setDynamicBonesEnabled(prevEnabled);
                return std::format("chain failed to hang under gravity (drop {:.3f} m, expected >= 0.54 m)", dropY);
            }
            if (maxStretchRatio > 0.02f)
            {
                setDynamicBonesEnabled(prevEnabled);
                return std::format("chain stretched {:.2f}% (> 2%)", maxStretchRatio * 100.0f);
            }
        }

        // 3. Stays outside a body capsule placed directly in the chain's hang path
        {
            Scene sc;
            // Create a synthetic body mesh with a sphere/cylinder of vertices weighted to Root (bone 0) right under (0.25, 1.15, 0)
            MeshData bodyMesh{};
            const Vec3 capCenter{ 0.25f, 1.15f, 0.0f };
            const f32 capR = 0.14f;
            for (u32 lat = 0; lat <= 8; ++lat)
            {
                const f32 theta = (static_cast<f32>(lat) / 8.0f) * kPi;
                for (u32 lon = 0; lon < 16; ++lon)
                {
                    const f32 phi = (static_cast<f32>(lon) / 16.0f) * kTwoPi;
                    Vertex v{};
                    v.position = capCenter + Vec3{ std::sin(theta) * std::cos(phi) * capR,
                                                   std::cos(theta) * (capR * 1.4f),
                                                   std::sin(theta) * std::sin(phi) * capR };
                    v.normal = { 0, 1, 0 };
                    bodyMesh.vertices.push_back(v);
                    SkinWeight sw{};
                    sw.joints[0] = 0; sw.weights[0] = 1.0f;
                    bodyMesh.skinWeights.push_back(sw);
                }
            }
            bodyMesh.indices = { 0, 1, 2 };
            const u64 bodyMeshId = testAssets.addMesh("test://dynamic_bones/cap_body", "TestCapBody", std::move(bodyMesh), false);
            const auto restCaps = world::bodyCapsules(testAssets.mesh(bodyMeshId)->cpuVertices, testAssets.mesh(bodyMeshId)->cpuSkinWeights, 0.80f);
            if (restCaps.empty())
            {
                setDynamicBonesEnabled(prevEnabled);
                return "test body capsule extraction returned empty";
            }

            const ecs::EntityId e = sc.createEntity("CapChar");
            auto& mr = sc.registry().emplace<MeshRendererComponent>(e);
            mr.mesh.id = bodyMeshId;
            auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = skel1Id;
            sk.useAnimGraph = false;
            sk.givenPose    = makeRestPose(skel1Id);
            auto& db = sc.registry().emplace<DynamicBonesComponent>(e);
            DynamicBoneGroup g{};
            g.name = "CapTest";
            g.roots = { "C0_0" };
            g.stiffness = { 0.0f, 0.0f, 0.0f };
            g.damping   = { 0.25f, 0.25f, 0.25f };
            g.gravity   = { 1.0f, 1.0f, 1.0f };
            g.wind      = { 0.0f, 0.0f, 0.0f };
            g.radiusRoot = 0.025f; g.radiusTip = 0.025f;
            g.bodyMargin = 0.015f;
            g.angleLimitDeg = 180.0f;
            g.collideBody   = true;
            g.collideGround = false;
            g.substeps      = 4;
            db.groups          = serializeDynamicBoneGroups(std::span(&g, 1));
            db.lodNearDistance = 1e6f;
            db.lodFarDistance  = 1e6f;
            db.sleepSpeed      = 0.0f;

            for (u32 i = 0; i < 120; ++i)
                updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);

            const BodyCapsule& bc = restCaps[0];
            for (usize b = 2; b < 5; ++b)
            {
                const Vec3 bp = sk.boneModelPositions[b];
                f32 tSeg = 0.0f;
                const Vec3 cl = closestOnSegment(bp, bc.a, bc.b, tSeg);
                const f32 dist = (bp - cl).length();
                if (dist < bc.radius + 0.015f)
                {
                    setDynamicBonesEnabled(prevEnabled);
                    return std::format("bone {} penetrated body capsule (dist {:.4f} < radius {:.4f})", b, dist, bc.radius + 0.015f);
                }
            }
        }

        // 3b. Baked with the body of the character: legs and coat are two entities under one parent (review, 2026-12-23)
        {
            const u64 bodyMeshId = AssetDatabase::idFromPath("test://dynamic_bones/cap_body");
            const MeshAsset* body = testAssets.mesh(bodyMeshId);
            const auto caps = body ? world::bodyCapsules(body->cpuVertices, body->cpuSkinWeights, 0.80f) : std::vector<BodyCapsule>{};
            Scene sc;
            const ecs::EntityId whole = sc.createEntity("Whole");
            const ecs::EntityId legs  = sc.createEntity("Legs", whole);
            const ecs::EntityId coat  = sc.createEntity("Coat", whole);
            for (const ecs::EntityId part : { legs, coat })
            {
                auto& s = sc.registry().emplace<SkinnedMeshComponent>(part);
                s.skeleton.id  = skel1Id;
                s.useAnimGraph = false;
                s.givenPose    = makeRestPose(skel1Id);
            }
            sc.registry().emplace<MeshRendererComponent>(legs).mesh.id = bodyMeshId;
            DynamicBoneGroup g{};
            g.name = "Bake";
            g.roots = { "C0_0" };
            g.stiffness = { 0.0f, 0.0f, 0.0f };
            g.wind      = { 0.0f, 0.0f, 0.0f };
            g.angleLimitDeg = 180.0f;
            g.collideGround = false;
            sc.registry().emplace<DynamicBonesComponent>(coat).groups = serializeDynamicBoneGroups(std::span(&g, 1));
            sc.updateTransforms();
            updateSceneAnimations(sc, testAssets, 0.0f, true, nullptr);
            const AnimClipAsset baked = bakeDynamicBonesToClip(sc, coat, testAssets, 0.5f, 60, 2.0f);
            const SkeletonAsset& skel = *testAssets.skeleton(skel1Id);
            Pose at;
            sampleClip(skel, baked, 0.4f, at);
            std::vector<Mat4> model;
            computeModelMatrices(skel, at, model);
            std::string problem;
            if (caps.empty() || model.size() < 5) problem = "baking: nothing to compare";
            else if (model[1].getTranslation().y - model[4].getTranslation().y < 0.1f) problem = "baking: the baked chain does not hang";
            else for (usize b = 2; b < 5; ++b)
            {
                f32 along = 0.0f;
                const Vec3 p = model[b].getTranslation();
                const f32 dist = (p - closestOnSegment(p, caps[0].a, caps[0].b, along)).length();
                if (dist < caps[0].radius) { problem = std::format("baking: bone {} is inside the body ({:.3f} < {:.3f} m)", b, dist, caps[0].radius); break; }
            }
            if (!problem.empty()) { setDynamicBonesEnabled(prevEnabled); return problem; }
        }

        // 4. Framerate independence: same after 1.0 s at 30 fps vs 144 fps within a few cm
        {
            DynamicBoneGroup g{};
            g.name = "FpsTest";
            applyDynamicBonePreset(g, DynamicBonePreset::Coat);
            g.roots         = { "C0_0" };
            g.collideBody   = false;
            g.collideGround = false;

            auto runAtFps = [&](u32 fps) -> Vec3 {
                Scene sc;
                const f32 dt = 1.0f / static_cast<f32>(fps);
                const ecs::EntityId e = runChainOn(sc, testAssets, skel1Id, g, dt, fps, [&](u32 i, ecs::EntityId id) {
                    const f32 t = static_cast<f32>(i) * dt;
                    sc.transform(id).position = { std::sin(t * 3.0f) * 0.4, 0.0, static_cast<f64>(t) * 1.5 };
                });
                return sc.registry().get<SkinnedMeshComponent>(e).boneModelPositions[4];
            };
            const Vec3 tip30  = runAtFps(30);
            const Vec3 tip144 = runAtFps(144);
            const f32 diff = (tip30 - tip144).length();
            if (diff > 0.03f)
            {
                setDynamicBonesEnabled(prevEnabled);
                return std::format("30 fps vs 144 fps diverged by {:.4f} m (> 0.03 m)", diff);
            }
        }

        // 5. Teleport + large-world coordinates do not explode; pause (dt=0) holds steady
        {
            Scene sc;
            DynamicBoneGroup g{};
            g.name = "TeleportTest";
            applyDynamicBonePreset(g, DynamicBonePreset::Cape);
            g.roots         = { "C0_0" };
            g.collideBody   = false;
            g.collideGround = false;

            const ecs::EntityId e = runChainOn(sc, testAssets, skel1Id, g, 1.0f / 60.0f, 30);
            // Instant teleport to 100 km away!
            sc.transform(e).position = { 100000.0, 0.0, 100000.0 };
            for (u32 i = 0; i < 15; ++i)
                updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);

            const auto& sk = sc.registry().get<SkinnedMeshComponent>(e);
            for (usize b = 1; b < 5; ++b)
            {
                const Vec3 p = sk.boneModelPositions[b];
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || p.length() > 10.0f)
                {
                    setDynamicBonesEnabled(prevEnabled);
                    return "teleport / large-world caused NaN or explosion";
                }
            }
            const std::vector<Mat4> beforePause = sk.skinMatrices;
            updateSceneAnimations(sc, testAssets, 0.0f, false, nullptr);
            if (std::memcmp(beforePause.data(), sk.skinMatrices.data(), beforePause.size() * sizeof(Mat4)) != 0)
            {
                setDynamicBonesEnabled(prevEnabled);
                return "pause (dt = 0) altered bone matrices";
            }
        }

        // 6. Off equals the animated pose bit-for-bit
        {
            Scene scOff, scPlain;
            DynamicBoneGroup g{};
            g.name = "OffTest";
            applyDynamicBonePreset(g, DynamicBonePreset::Coat);
            g.roots = { "C0_0" };

            setDynamicBonesEnabled(false);
            const ecs::EntityId eOff = runChainOn(scOff, testAssets, skel1Id, g, 1.0f / 60.0f, 10);

            const ecs::EntityId ePlain = scPlain.createEntity("Plain");
            auto& skP = scPlain.registry().emplace<SkinnedMeshComponent>(ePlain);
            skP.skeleton.id  = skel1Id;
            skP.useAnimGraph = false;
            skP.givenPose    = makeRestPose(skel1Id);
            for (u32 i = 0; i < 10; ++i) updateSceneAnimations(scPlain, testAssets, 1.0f / 60.0f, true, nullptr);

            const auto& skOff = scOff.registry().get<SkinnedMeshComponent>(eOff);
            if (skOff.skinMatrices.size() != skP.skinMatrices.size() ||
                std::memcmp(skOff.skinMatrices.data(), skP.skinMatrices.data(), skP.skinMatrices.size() * sizeof(Mat4)) != 0)
            {
                setDynamicBonesEnabled(prevEnabled);
                return "global toggle off did not match animated pose bit-for-bit";
            }
            setDynamicBonesEnabled(true);
        }

        // 6b. Values change while a chain swings, groups go and come back, and a cellar has no ground above it (review, 2026-12-23)
        {
            DynamicBoneGroup g{};
            g.name = "Live";
            g.roots = { "C0_0" };
            g.stiffness = { 0.0f, 0.0f, 0.0f };
            g.wind = { 0.0f, 0.0f, 0.0f };
            g.angleLimitDeg = 180.0f;
            g.collideBody = false;
            std::string problem;
            const auto dropOf = [](Scene& sc, ecs::EntityId e) {
                const auto& sk = sc.registry().get<SkinnedMeshComponent>(e);
                return sk.boneModelPositions[1].y - sk.boneModelPositions[4].y;
            };
            {
                Scene sc;
                const ecs::EntityId e = runChainOn(sc, testAssets, skel1Id, g, 1.0f / 60.0f, 180);
                const f32 hangs = dropOf(sc, e);
                auto& db = sc.registry().get<DynamicBonesComponent>(e);
                for (i32 i = 0; i < 20; ++i)
                {
                    (void)setDynamicBoneGroupWind(db, "Live", 1.0f + 0.01f * static_cast<f32>(i));
                    updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);
                    if (dropOf(sc, e) < hangs * 0.9f) { problem = "changing a value every frame throws the chain back into the animated pose"; break; }
                }
                // Off, moved along for a while, on again: it begins at the animated pose, not where it was left.
                (void)setDynamicBoneGroupStrength(db, "Live", 0.0f);
                for (i32 i = 0; i < 30; ++i) { sc.transform(e).position.x += 0.05; updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr); }
                (void)setDynamicBoneGroupStrength(db, "Live", 1.0f);
                updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);
                if (problem.empty() && std::abs(dropOf(sc, e)) > 0.05f) problem = std::format("a group that comes back starts {:.2f} m away from the animated pose", dropOf(sc, e));
            }
            {
                Scene sc;
                const ecs::EntityId e = runChainOn(sc, testAssets, skel1Id, g, 1.0f / 60.0f, 180, [&](u32, ecs::EntityId id) { sc.transform(id).position.y = -20.0; });
                if (problem.empty() && dropOf(sc, e) < 0.54f) problem = "a chain in a cellar is lifted by the ground above it";
            }
            if (!problem.empty()) { setDynamicBonesEnabled(prevEnabled); return problem; }
        }

        // 7. CPU benchmark: 20 chains of 4 bones and 100 chains of 4 bones (with 8 body capsules + sideways ties + ground)
        MeshData benchBody{};
        for (u32 cap = 0; cap < 8; ++cap)
        {
            const f32 ang = (static_cast<f32>(cap) / 8.0f) * kTwoPi;
            const Vec3 ctr{ std::cos(ang) * 0.18f, 1.05f - 0.12f * static_cast<f32>(cap % 3), std::sin(ang) * 0.18f };
            for (u32 k = 0; k < 32; ++k)
            {
                const f32 a = (static_cast<f32>(k) / 32.0f) * kTwoPi;
                Vertex v{};
                v.position = ctr + Vec3{ std::cos(a) * 0.08f, (k & 1 ? 0.16f : -0.16f), std::sin(a) * 0.08f };
                v.normal   = { 0, 1, 0 };
                benchBody.vertices.push_back(v);
                SkinWeight sw{};
                sw.joints[0] = 0; sw.weights[0] = 1.0f;
                benchBody.skinWeights.push_back(sw);
            }
        }
        benchBody.indices = { 0, 1, 2 };
        const u64 benchBodyId = testAssets.addMesh("test://dynamic_bones/bench_body", "BenchBody", std::move(benchBody), false);

        auto benchChains = [&](u32 chainCount) -> f32 {
            const u64 sid = testAssets.addSkeleton(std::format("test://dynamic_bones/bench_{}", chainCount), makeTestSkeleton(chainCount, 4, kSegLen));
            Scene sc;
            const ecs::EntityId root = sc.createEntity("BenchRoot");
            const ecs::EntityId body = sc.createEntity("BenchBody", root);
            sc.registry().emplace<MeshRendererComponent>(body).mesh.id = benchBodyId;
            auto& bsk = sc.registry().emplace<SkinnedMeshComponent>(body);
            bsk.skeleton.id  = skel1Id;
            bsk.useAnimGraph = false;
            bsk.givenPose    = makeRestPose(skel1Id);

            const ecs::EntityId e = sc.createEntity("Bench", root);
            auto& sk = sc.registry().emplace<SkinnedMeshComponent>(e);
            sk.skeleton.id  = sid;
            sk.useAnimGraph = false;
            sk.givenPose    = makeRestPose(sid);
            auto& db = sc.registry().emplace<DynamicBonesComponent>(e);
            DynamicBoneGroup g{};
            g.name = "BenchGroup";
            applyDynamicBonePreset(g, DynamicBonePreset::Coat);
            g.tieSideways   = true;
            g.closedRing    = true;
            g.collideBody   = true;
            g.collideGround = true;
            g.substeps      = 4;
            for (u32 c = 0; c < chainCount; ++c) g.roots.push_back(std::format("C{}_0", c));
            db.groups          = serializeDynamicBoneGroups(std::span(&g, 1));
            db.lodNearDistance = 1e6f;
            db.lodFarDistance  = 1e6f;
            db.sleepSpeed      = 0.0f;

            // Warm up 10 frames
            for (u32 i = 0; i < 10; ++i)
            {
                sc.transform(root).position.z += 0.05;
                updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);
            }

            constexpr u32 kFrames = 200;
            f64 totalMs = 0.0;
            for (u32 i = 0; i < kFrames; ++i)
            {
                sc.transform(root).position.z += 0.05;
                updateSceneAnimations(sc, testAssets, 1.0f / 60.0f, true, nullptr);
                totalMs += lastDynamicBonesStats().lastCpuMs;
            }
            return static_cast<f32>(totalMs / static_cast<f64>(kFrames));
        };

        const f32 ms20  = benchChains(20);
        const f32 ms100 = benchChains(100);
        ACH_LOG_INFO("DynamicBones", "CPU benchmark (4 bones/chain, 4 substeps, ties + body + ground): 20 chains = {:.4f} ms, 100 chains = {:.4f} ms", ms20, ms100);

        setDynamicBonesEnabled(prevEnabled);
        if (ms20 > 0.20f)
            return std::format("20 chains cost {:.4f} ms CPU (budget <= 0.20 ms)", ms20);

        return {};
    }
}

#include <Acheron/Render/WorldRenderer.h>
#include "WorldViewConstants.h"
#include "AtmosphereRenderer.h"
#include "ShortRangeGi.h"
#include "ImpostorSystem.h"
#include "TerrainSystem.h"
#include "BiomeSystem.h"
#include "FurSystem.h"
#include "ClothSystem.h"
#include <Acheron/World/LightPattern.h>
#include <Acheron/World/Combat.h>
#include <Acheron/World/Morph.h>
#include "AirSystem.h"
#include "GrassSystem.h"
#include "GroundDeform.h"
#include "ManyLights.h"
#include "HybridReflections.h"
#include "OceanSystem.h"
#include <Acheron/World/LargeTerrain.h>
#include "MotionBlur.h"
#include "DepthOfField.h"
#include "ColorGrading.h"
#include <Acheron/Render/WeatherSystem.h>
#include <Acheron/Content/LtcFit.h>
#include <Acheron/Content/ClusterStreamer.h>
#include <Acheron/Content/MaterialGraph.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <chrono>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Core/JobSystem.h>
#include <Acheron/Core/Profiler.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <span>
#include <tuple>

namespace acheron::render
{
    using namespace gfx;
    using namespace world;

    namespace
    {
        using detail::kMaxViews;
        using detail::kMaxCascades;
        using detail::WorldViewCB;

        struct GpuInstance
        {
            Vec4 world[3];
            Vec4 normal[3];
            u32 mesh, material, entityId, flags;
            Vec4 sphere;
            Vec4 prevWorld[3];
        };
        static_assert(sizeof(GpuInstance) == 176);

        constexpr u32 kMaxLights           = 16384;  // reservoirs store 16-bit light indices: lights + emissive triangles < 65535
        constexpr u32 kMaxEmissiveTriangles = 16384;
        constexpr u32 kMaxEmissiveMeshTriangles = 256;  // T9.7: denser emissive meshes keep lighting through GI only
        constexpr u32 kClusterTile         = 64;   // pixels
        constexpr u32 kClusterSlices       = 24;
        constexpr u32 kMaxLightsPerCluster = 128;
        constexpr f32 kClusterNear         = 0.5f;
        constexpr f32 kClusterFar          = 400.0f;
        constexpr u32 kMaxBloomLevels      = 6;

        f32 halton(u32 index, u32 base)
        {
            f32 f = 1.0f, r = 0.0f;
            while (index > 0)
            {
                f /= static_cast<f32>(base);
                r += f * static_cast<f32>(index % base);
                index /= base;
            }
            return r;
        }

        void packRows(const Mat4& w, Vec4 out[3])
        {
            const auto& M = w.m;
            out[0] = { M._11, M._21, M._31, M._41 };
            out[1] = { M._12, M._22, M._32, M._42 };
            out[2] = { M._13, M._23, M._33, M._43 };
        }

        struct GpuLight
        {
            Vec3 position; f32 range;
            Vec3 color; u32 type;
            Vec3 direction; f32 spotScale;
            f32 spotOffset; u32 shadowSlot; f32 pad[2];  // shadowSlot: T9.1 local VSM slot, kNoShadowSlot = unshadowed
        };
        static_assert(sizeof(GpuLight) == 64);

        struct GpuLightPattern  // T26.8, LightPattern in WorldShared.hlsli
        {
            Vec3 right; u32 picture;
            Vec3 up; u32 profile;
            Vec2 scroll; f32 repeats, tanOuter;
            f32 blur, texels, firstMip; u32 square;
        };
        static_assert(sizeof(GpuLightPattern) == 64);

        // T26.1: the kind of weather that is asked for: by hand, by a cycle while the game runs, or by the scene.
        WeatherGoal weatherAskedFor(Scene& scene, content::AssetDatabase& assets, const EnvironmentComponent& env, const RenderSettings& settings, u64 ofZone)
        {
            const bool still = scene.playTime() <= 0.0;
            const auto of = [&assets, still](u64 id) -> WeatherGoal {
                const content::WeatherAsset* a = id != 0 ? assets.weather(id) : nullptr;
                return a && a->kind ? WeatherGoal{ a->kind.get(), id, still } : WeatherGoal{ nullptr, 0, still };
            };
            if (const WeatherGoal g = of(settings.weatherKind); g.kind) return g;
            if (const WeatherGoal g = of(ofZone); g.kind) return g;  // T26.2
            if (!still)
            {
                WeatherGoal g{};
                scene.registry().each<WeatherCycleComponent>([&](ecs::EntityId, WeatherCycleComponent& c) {
                    if (!g.kind && c.enabled && !c.kinds.empty()) g = of(c.kinds[weatherOfCycle(c.kinds.size(), scene.playTime(), c.minutes)].id);
                });
                if (g.kind) return g;
            }
            return of(env.weatherEnabled ? env.weatherKind.id : 0);
        }

        // T9.9: Shaders/World/AreaLights.hlsli. False = not an area light.
        bool areaLight(const LightComponent& l) { return l.type == LightType::Rect || l.type == LightType::Disk; }

        void packAreaLight(GpuLight& g, const LightComponent& l, const Mat4& world)
        {
            const auto& M = world.m;
            const Vec3 x{ M._11, M._12, M._13 }, y{ M._21, M._22, M._23 };
            const f32 hw = (std::max)(l.width * x.length() * 0.5f, 0.005f), hh = (std::max)(l.height * y.length() * 0.5f, 0.005f);
            g.type       = l.type == LightType::Rect ? 4u : 5u;  // 3 = emissive triangle
            g.range      = (std::max)(g.range, std::sqrt(hw * hw + hh * hh));
            g.spotScale  = l.twoSided ? -hw : hw;
            g.spotOffset = hh;
            const Vec3 r = x.normalized();  // octahedral, as OctEncode in WorldShared.hlsli
            const f32 s = 1.0f / (std::abs(r.x) + std::abs(r.y) + std::abs(r.z));
            const f32 u = r.x * s, v = r.y * s;
            g.pad[0] = r.z >= 0.0f ? u : (1.0f - std::abs(v)) * (u >= 0.0f ? 1.0f : -1.0f);
            g.pad[1] = r.z >= 0.0f ? v : (1.0f - std::abs(u)) * (v >= 0.0f ? 1.0f : -1.0f);
        }

        // T9.7: appends a mesh's triangles as area lights (type 3: centroid + two edges, normal = cross(edges) outwards).
        // All or nothing, so the instance's emission is either sampled or left to GI, never both.
        bool appendEmissiveTriangles(const content::MeshAsset& mesh, const Mat4& world, const Vec3& radiance, std::vector<GpuLight>& out)
        {
            const usize triangles = mesh.cpuIndices.size() / 3;
            const f32 luminance = radiance.x * 0.2126f + radiance.y * 0.7152f + radiance.z * 0.0722f;
            if (triangles == 0 || triangles > kMaxEmissiveMeshTriangles || out.size() + triangles > kMaxEmissiveTriangles || luminance < 0.01f) return false;
            const usize first = out.size();
            f32 area = 0.0f;
            for (usize i = 0; i < triangles; ++i)
            {
                const content::Vertex& a = mesh.cpuVertices[mesh.cpuIndices[i * 3]];
                const content::Vertex& b = mesh.cpuVertices[mesh.cpuIndices[i * 3 + 1]];
                const content::Vertex& c = mesh.cpuVertices[mesh.cpuIndices[i * 3 + 2]];
                const Vec3 pa = world.transformPoint(a.position);
                Vec3 e1 = world.transformPoint(b.position) - pa, e2 = world.transformPoint(c.position) - pa;
                const Vec3 n = Vec3::cross(e1, e2);
                const f32 twiceArea = n.length();
                if (twiceArea < 1e-8f) continue;
                const Vec3 centroid = pa + (e1 + e2) * (1.0f / 3.0f);
                if (Vec3::dot(n, world.transformVector(a.normal + b.normal + c.normal)) < 0.0f) std::swap(e1, e2);
                area += 0.5f * twiceArea;
                GpuLight g{};
                g.position   = centroid;
                g.color      = radiance;
                g.type       = 3;
                g.direction  = e1;
                g.spotScale  = e2.x;
                g.spotOffset = e2.y;
                g.shadowSlot = 0xFFFFFFFFu;
                g.pad[0]     = e2.z;
                out.push_back(g);
            }
            if (out.size() == first) return false;
            // Reach: where the whole mesh, seen face on, gives an irradiance of 0.05.
            const f32 range = std::clamp(std::sqrt(luminance * area / 0.05f), 1.0f, 64.0f);
            for (usize i = first; i < out.size(); ++i) out[i].range = range;
            return true;
        }

        // T9.1 local-light virtual shadow slots. owners[s] = light key (0 = free). A light keeps its
        // slot while it stays a candidate, so a reorder of the light list does not drop cached pages.
        constexpr u32 kMaxLocalShadows = 64;
        constexpr u32 kNoShadowSlot    = ~0u;
        constexpr u32 assignShadowSlots(std::array<u64, kMaxLocalShadows>& owners, std::span<const u64> keys, std::span<u32> slots)
        {
            u64 kept = 0;
            for (size_t i = 0; i < keys.size(); ++i)
            {
                slots[i] = kNoShadowSlot;
                for (u32 s = 0; s < kMaxLocalShadows; ++s)
                    if (owners[s] == keys[i]) { slots[i] = s; kept |= 1ull << s; break; }
            }
            for (u32 s = 0; s < kMaxLocalShadows; ++s)
                if (((kept >> s) & 1ull) == 0) owners[s] = 0;
            u32 used = static_cast<u32>(std::popcount(kept)), next = 0;
            // shortcut: first-come for new lights, not sorted by projected size; upgrade when > 64 shadowed lights are common.
            for (size_t i = 0; i < keys.size() && used < kMaxLocalShadows; ++i)
            {
                if (slots[i] != kNoShadowSlot) continue;
                while (owners[next] != 0) ++next;
                owners[next] = keys[i];
                slots[i] = next;
                ++used;
            }
            return used;
        }
        static_assert([] {
            std::array<u64, kMaxLocalShadows> owners{};
            const u64 a[2] = { 5, 7 }, b[2] = { 7, 9 };
            u32 s[2]{};
            if (assignShadowSlots(owners, a, s) != 2 || s[0] != 0 || s[1] != 1) return false;
            if (assignShadowSlots(owners, b, s) != 2 || s[0] != 1 || s[1] != 0) return false;  // 7 keeps slot 1, 9 reuses 0
            return owners[0] == 9 && owners[1] == 7 && owners[2] == 0;
        }());

        struct GpuDecal  // == Decal in WorldShared.hlsli (T8.4)
        {
            Vec4 sphere;
            Vec4 toLocal[3];
            Vec4 color;
            Vec4 emissive;
            Vec4 params;
        };
        static_assert(sizeof(GpuDecal) == 112);
        constexpr u32 kMaxDecals = 1024;  // == kMaxDecalWords * 32 in Cluster.hlsl


        // Heightfield of one terrain in map uv space: shared by the T7.4 sun-horizon and T9.5 sky-visibility marches.
        struct TerrainHeights
        {
            const f32* heights;
            u32 res;
            f32 sy;          // vertical scale of the entity
            Vec4 placement;  // world xz min corner, xz extent (m)
            u64 key;         // changes when the terrain is regenerated, sculpted, moved or rescaled
            f32 firstTexels{ 1.0f };  // map texels from the start to the first step

            TerrainHeights(const TerrainComponent& tc, const Mat4& world) : heights(tc.heights.data()), res(tc.resolution)
            {
                const auto& M = world.m;
                const f32 sx = Vec3(M._11, M._12, M._13).length(), sz = Vec3(M._31, M._32, M._33).length();
                sy = Vec3(M._21, M._22, M._23).length();
                const Vec3 o = world.getTranslation();
                placement = Vec4(o.x - 0.5f * tc.worldSize * sx, o.z - 0.5f * tc.worldSize * sz, tc.worldSize * sx, tc.worldSize * sz);
                key = hashCombine(tc.generatedHash, std::bit_cast<u32>(sy));
                for (const f32 f : { placement.x, placement.y, placement.z, placement.w }) key = hashCombine(key, std::bit_cast<u32>(f));
            }

            // T11.1: a low-resolution copy of the large terrain. Its near hills cast shadow maps, so the march starts further out.
            TerrainHeights(const detail::TerrainSystem& t) : heights(t.coarseHeights().data()), res(detail::TerrainSystem::kCoarseSide), sy(1.0f), firstTexels(3.0f)
            {
                const f32 size = t.store()->worldSize();
                placement = Vec4(static_cast<f32>(t.corner().x), static_cast<f32>(t.corner().z), size, size);
                key = t.coarseKey();
                for (const f32 f : { placement.x, placement.y, placement.z, placement.w }) key = hashCombine(key, std::bit_cast<u32>(f));
            }

            [[nodiscard]] f32 height(f32 u, f32 v) const  // bilinear, metres (without the entity's y offset)
            {
                const f32 fx = u * (res - 1), fz = v * (res - 1);
                const u32 x0 = (std::min)(static_cast<u32>(fx), res - 2), z0 = (std::min)(static_cast<u32>(fz), res - 2);
                const f32 tx = fx - x0, tz = fz - z0;
                const f32* r0 = heights + z0 * res + x0;
                const f32* r1 = r0 + res;
                return ((r0[0] + (r0[1] - r0[0]) * tx) * (1.0f - tz) + (r1[0] + (r1[1] - r1[0]) * tx) * tz) * sy;
            }

            // Max tan(elevation) of the terrain seen from (u0, v0) along the unit world direction (dx, dz).
            // 32 steps growing x1.12: ~300 texels of reach (the whole map at 256^2).
            [[nodiscard]] f32 horizonTan(f32 u0, f32 v0, f32 dx, f32 dz, f32 texel) const
            {
                const f32 du = dx / placement.z, dv = dz / placement.w;
                const f32 h0 = height(u0, v0);
                f32 maxTan = -100.0f;
                f32 t = texel * firstTexels, ds = texel;
                for (u32 k = 0; k < 32; ++k)
                {
                    const f32 u = u0 + du * t, v = v0 + dv * t;
                    if (u < 0.0f || v < 0.0f || u > 1.0f || v > 1.0f) break;
                    maxTan = (std::max)(maxTan, (height(u, v) - h0) / t);
                    ds *= 1.12f;
                    t += ds;
                }
                return maxTan;
            }
        };

        constexpr u32 kDdgiDimX = 12, kDdgiDimY = 6, kDdgiDimZ = 12;
        constexpr u32 kDdgiProbes = kDdgiDimX * kDdgiDimY * kDdgiDimZ;
        constexpr usize kMaxRtInstances = 65536;  // TLAS budget (nearest instances kept beyond it)
        constexpr u32 kDdgiRaysPerProbe = 64;
        constexpr u32 kDdgiIrrTile = 10, kDdgiVisTile = 18;

        // Virtual shadow maps (must match VsmCommon.hlsli / Vsm.hlsl)
        constexpr u32 kVsmLevels        = 10;
        constexpr f32 kVsmLevel0Extent  = 16.0f;    // metres covered by the finest level
        constexpr u32 kVsmEntries       = kVsmLevels * 128 * 128;
        constexpr u32 kVsmPoolPages     = 64 * 32;  // 8192 x 4096 texels
        constexpr u32 kVsmMaxDirty      = 512;
        constexpr u32 kVsmMaxCommands   = 65536;
        constexpr f32 kVsmDepthRange    = 2400.0f;  // +- metres around the snapped camera depth
        constexpr f32 kVsmDepthSlack    = 512.0f;   // T16.8: the camera may go this far before the range follows: every page is drawn again then
        constexpr f32 kVsmSoftChange    = 65536.0f * 32.0f;  // T16.8: added to a changed sphere's radius: its pages may stay a few frames old (Vsm.hlsl)
        constexpr u32 kVsmEvictFrames   = 240;
        constexpr u32 kMoverFrames      = 60;
        constexpr f64 kOriginGrid       = 256.0;    // T10.1: the render origin snaps to this grid (xz), so data relative to it rarely changes       // T9.10: a caster that kept still this long joins the static layer
        // T9.1 local lights: [slot][face][mip 16Â², 8Â², 4Â², 2Â² pages] after the sun entries (VsmCommon.hlsli).
        constexpr u32 kVsmLocalFaces          = 6;
        constexpr u32 kVsmLocalEntriesPerFace = 16 * 16 + 8 * 8 + 4 * 4 + 2 * 2;
        static_assert(kVsmLocalEntriesPerFace == 340, "VsmCommon.hlsli hard-codes the mip offsets 0/256/320/336");
        constexpr u32 kVsmTotalEntries        = kVsmEntries + kMaxLocalShadows * kVsmLocalFaces * kVsmLocalEntriesPerFace;

        struct GpuLocalShadowView  // == LocalShadowView in VsmCommon.hlsli
        {
            Vec3 position; f32 range;
            Vec3 forward; f32 tanHalfFov;
            Vec3 up; u32 faces;
        };
        static_assert(sizeof(GpuLocalShadowView) == 48);

        struct CullCB
        {
            Vec4 planes[kMaxViews * 6];
            u32 viewCount, instanceCount, maxPerView, pad0;
            u32 viewFlags[8];
        };
        static_assert(sizeof(CullCB) == 528);

        constexpr u32 kDrawCommandStride = 24;

        // Planes (inside: dot(n, p) + d >= 0) from a row-vector view-projection.
        void extractPlanes(const Mat4& vp, Vec4 out[6])
        {
            const auto& m = vp.m;
            const Vec4 c0{ m._11, m._21, m._31, m._41 }, c1{ m._12, m._22, m._32, m._42 };
            const Vec4 c2{ m._13, m._23, m._33, m._43 }, c3{ m._14, m._24, m._34, m._44 };
            auto add = [](Vec4 a, Vec4 b) { return Vec4{ a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w }; };
            auto sub = [](Vec4 a, Vec4 b) { return Vec4{ a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w }; };
            out[0] = add(c3, c0);
            out[1] = sub(c3, c0);
            out[2] = add(c3, c1);
            out[3] = sub(c3, c1);
            out[4] = sub(c3, c2);  // reversed-Z near: z <= w
            out[5] = c2;           // reversed-Z far:  z >= 0
            for (int i = 0; i < 6; ++i)
            {
                const f32 len = std::sqrt(out[i].x * out[i].x + out[i].y * out[i].y + out[i].z * out[i].z);
                if (len > 1e-8f) out[i] = out[i] * (1.0f / len);
                else out[i] = Vec4{ 0, 0, 0, 1 };  // degenerate (infinite far plane): always inside
            }
        }
    }

    const char* debugViewName(DebugView v)
    {
        switch (v)
        {
            case DebugView::Lit:            return "Lit";
            case DebugView::Albedo:         return "Base Color";
            case DebugView::Normals:        return "World Normals";
            case DebugView::Roughness:      return "Roughness";
            case DebugView::Metallic:       return "Metallic";
            case DebugView::ShadowCascades: return "Shadow Cascades";
            case DebugView::ShadowFactor:   return "Shadow Factor";
            case DebugView::LightComplexity: return "Light Complexity";
            case DebugView::MotionVectors:  return "Motion Vectors";
            case DebugView::Meshlets:       return "Meshlets";
            case DebugView::TextureStreaming: return "Texture Streaming";
            case DebugView::MeshLod:        return "Mesh LOD";
            case DebugView::DdgiIrradiance: return "DDGI Irradiance";
            case DebugView::RtReflections:  return "RT Reflections";
            case DebugView::AmbientOcclusion: return "Ambient Occlusion";
            case DebugView::IndirectDiffuse: return "Indirect Diffuse";
            case DebugView::ShadingRate:     return "Shading Rate";
            default:                        return "?";
        }
    }

    Mat4 RenderView::makeProjection(f32 fovY, f32 aspect, f32 nearPlane)
    {
        const f32 f = 1.0f / std::tan(fovY * 0.5f);
        return Mat4(DirectX::XMMATRIX(f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, 0, 1, 0, 0, nearPlane, 0));
    }

    Mat4 RenderView::makeOrthoProjection(f32 width, f32 height, f32 nearPlane, f32 farPlane)
    {
        // Reversed-Z orthographic: nearPlane -> 1.0, farPlane -> 0.0
        return Mat4(DirectX::XMMatrixOrthographicLH((std::max)(width, 0.01f), (std::max)(height, 0.01f), farPlane, nearPlane));
    }

    void EditorOverlay::box(const AABB& bb, const Mat4& world, u32 color)
    {
        if (!bb.isValid()) return;
        Vec3 c[8];
        for (int i = 0; i < 8; ++i)
        {
            c[i] = world.transformPoint({ (i & 1) ? bb.max.x : bb.min.x, (i & 2) ? bb.max.y : bb.min.y, (i & 4) ? bb.max.z : bb.min.z });
        }
        const int e[12][2] = { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 }, { 0, 2 }, { 1, 3 }, { 4, 6 }, { 5, 7 }, { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 } };
        for (const auto& k : e) line(c[k[0]], c[k[1]], color);
    }

    void EditorOverlay::circle(const Vec3& center, const Vec3& a, const Vec3& b, f32 radius, u32 color, bool onTop, u32 segments)
    {
        Vec3 prev = center + a * radius;
        for (u32 i = 1; i <= segments; ++i)
        {
            const f32 t = kTwoPi * static_cast<f32>(i) / segments;
            const Vec3 p = center + (a * std::cos(t) + b * std::sin(t)) * radius;
            line(prev, p, color, onTop);
            prev = p;
        }
    }

    // T15.1: what the threads work out for each object before the instances are put together in order.
    struct WorldRenderer::InstancePrep
    {
        const MeshRendererComponent* mr{ nullptr };
        const TransformComponent* t{ nullptr };
        const content::MeshAsset* mesh{ nullptr };          // null: draws nothing
        const content::MaterialAsset* mat{ nullptr };
        const SkinnedMeshComponent* sk{ nullptr };
        SkinSlice* slice{ nullptr };                        // its own, if it is known already; they stay where they are until the end of the frame
        u64 from{ 0 };                                      // T26.12: whose vertices it is drawn with, 0 = its own
        u64 poseHash{ 0 };
        Vec3 centre{};                                      // of the mesh's sphere
        f32 scale{ 1.0f };                                  // largest axis
        i32 lod{ -1 };                                      // last frame's, -1 = none
        u32 limbCount{ 0 };
        bool known{ false }, worldMoved{ false };           // drawn last frame; moved since
        // T26.12: of the pose, in the space of the mesh; kept = as in the frame before
        bool kept{ false };
        Vec4 ball{};
        std::array<Vec4, 8> ownLimbs{};
    };

    struct WorldRenderer::FrameScratch
    {
        std::vector<InstancePrep> preps;
        std::vector<GpuInstance> instances;
        std::vector<RtInstanceDesc> rtInstances;
    };

    WorldRenderer::WorldRenderer(GfxDevice& device, content::AssetDatabase& assets)
        : m_device(device), m_assets(assets), m_scratch(std::make_unique<FrameScratch>())
    {
        m_terrainVram = device.vram().addPool("Terrain cache", 2);
        createPipelines();
        const auto ltcTable = [&](std::span<const u16> texels, const char* name) {
            TextureDesc td{};
            td.width = td.height = content::kLtcSize;
            td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.usage  = TextureUsage::ShaderResource;
            td.name   = name;
            const gfx::TextureHandle t = m_device.createTexture(td);
            const gfx::SubresourceData sub{ texels.data(), u64{ content::kLtcSize } * 8, u64{ content::kLtcSize } * content::kLtcSize * 8 };
            m_device.uploads().uploadTexture(t, { &sub, 1 });
            return t;
        };
        m_ltcMatrix    = ltcTable(content::ltcMatrixTable(), "Ltc.Matrix");
        m_ltcMagnitude = ltcTable(content::ltcMagnitudeTable(), "Ltc.Magnitude");
        BufferDesc ed{};
        ed.size   = 80;  // [0..2] meshlets per phase, [3] coverage, [4..6] triangles per phase (T10.3), [16] holes (T11.1)
        ed.stride = 0;
        ed.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        ed.name   = "MeshletStats";
        m_meshletStats = device.createBuffer(ed);
        for (auto& rb : m_statsReadback)
        {
            BufferDesc bd{};
            bd.size   = 256;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "MeshletStatsReadback";
            rb = device.createBuffer(bd);
        }
        m_rt        = std::make_unique<RaytracingWorld>(device, assets);
        m_particles = std::make_unique<ParticleSystem>(device);
        m_atmosphere = std::make_unique<detail::AtmosphereRenderer>(device);
        m_shortRangeGi = std::make_unique<detail::ShortRangeGi>(device);
        m_manyLights = std::make_unique<detail::ManyLights>(device);
        m_impostors = std::make_unique<detail::ImpostorSystem>(device, assets);
        m_terrain = std::make_unique<detail::TerrainSystem>(device, assets);
        m_biomes  = std::make_unique<detail::BiomeSystem>(device, assets);
        m_grass   = std::make_unique<detail::GrassSystem>(device, assets);
        m_deform  = std::make_unique<detail::GroundDeform>(device, assets);
        m_fur     = std::make_unique<detail::FurSystem>(device, assets);
        m_cloth   = std::make_unique<detail::ClothSystem>(device, assets);
        m_hybridReflections = std::make_unique<detail::HybridReflections>(device);
        m_motionBlur = std::make_unique<detail::MotionBlur>(device);
        m_depthOfField = std::make_unique<detail::DepthOfField>(device);
        m_colorGrading = std::make_unique<detail::ColorGrading>(device);
        m_weather      = std::make_unique<detail::WeatherSystem>(device);
        m_air          = std::make_unique<detail::AirSystem>(device);
        (void)viewportState(0);
    }

    bool WorldRenderer::oceanSelfTest()
    {
        if (!m_ocean) m_ocean = std::make_unique<detail::OceanSystem>(m_device);
        return m_ocean->selfTest();
    }

    std::string WorldRenderer::clothSelfTest(std::string& report)
    {
        if (!m_cloth || !m_cloth->ready()) return "cloth shaders not ready";
        return m_cloth->runGpuSelfTest(report);
    }

    WorldRenderer::~WorldRenderer()
    {
        m_device.destroy(m_ltcMatrix);
        m_device.destroy(m_ltcMagnitude);
        for (auto& [k, sl] : m_skinSlices) m_assets.freeDynamicVertices(sl.alloc);
        m_skinSlices.clear();
        m_particles.reset();
        m_atmosphere.reset();
        m_shortRangeGi.reset();
        m_manyLights.reset();
        m_impostors.reset();
        m_grass.reset();
        m_fur.reset();
        m_cloth.reset();
        m_deform.reset();
        m_biomes.reset();
        m_terrain.reset();
        m_hybridReflections.reset();
        m_ocean.reset();
        m_motionBlur.reset();
        m_depthOfField.reset();
        m_colorGrading.reset();
        m_weather.reset();
        m_rt.reset();
        if (m_ddgiIrradiance.isValid()) m_device.destroy(m_ddgiIrradiance);
        if (m_ddgiVisibility.isValid()) m_device.destroy(m_ddgiVisibility);
        if (m_ddgiProbeData.isValid()) m_device.destroy(m_ddgiProbeData);
        for (auto& rb : m_ddgiProbeReadback) if (rb.isValid()) m_device.destroy(rb);
        for (auto& [id, vp] : m_viewports)
        {
            for (auto& rb : vp->pickReadback) if (rb.isValid()) m_device.destroy(rb);
            for (auto& h : vp->history) if (h.isValid()) m_device.destroy(h);
            for (auto h : vp->wakes) if (h.isValid()) m_device.destroy(h);
            for (auto& d : vp->historyDepth) if (d.isValid()) m_device.destroy(d);
            if (vp->prevSceneDepth.isValid()) m_device.destroy(vp->prevSceneDepth);
            if (vp->oceanFoam.isValid()) m_device.destroy(vp->oceanFoam);
            if (vp->exposureState.isValid()) m_device.destroy(vp->exposureState);
            if (vp->histogramBuffer.isValid()) m_device.destroy(vp->histogramBuffer);
            if (vp->meshletVisibility.isValid()) m_device.destroy(vp->meshletVisibility);
            if (vp->instanceVisibility.isValid()) m_device.destroy(vp->instanceVisibility);
            if (vp->clusterTable.isValid()) m_device.destroy(vp->clusterTable);
            if (vp->clusterCut.isValid()) m_device.destroy(vp->clusterCut);
            if (vp->swVis.isValid()) m_device.destroy(vp->swVis);
            if (vp->swTiles.isValid()) m_device.destroy(vp->swTiles);
            if (vp->cascadeAtlas.isValid()) m_device.destroy(vp->cascadeAtlas);
            if (vp->cascadeStaticAtlas.isValid()) m_device.destroy(vp->cascadeStaticAtlas);
        }
        m_viewports.clear();
        m_device.destroy(m_meshletStats);
        for (auto& rb : m_statsReadback) m_device.destroy(rb);
        if (m_vsmPool.isValid()) m_device.destroy(m_vsmPool);
        if (m_vsmStaticPool.isValid()) m_device.destroy(m_vsmStaticPool);
        if (m_horizonTex.isValid()) m_device.destroy(m_horizonTex);
        if (m_skyVisTex.isValid()) m_device.destroy(m_skyVisTex);
        for (BufferHandle h : { m_vsmTable, m_vsmTags, m_vsmRequests, m_vsmStack, m_vsmFreeCount })
        {
            if (h.isValid()) m_device.destroy(h);
        }
        for (auto& rb : m_vsmReadback) if (rb.isValid()) m_device.destroy(rb);
        auto& pc = m_device.pipelines();
        for (PipelineHandle h : { m_swRaster, m_swMerge, m_swClear, m_swArgs, m_clusterLodSelect, m_clearCounts, m_cull, m_shadow, m_cascadeCopy, m_forward, m_sky, m_forwardSss, m_skySss, m_forwardDepth, m_composite, m_lines, m_linesOnTop, m_visibility, m_visibilityFade, m_shadowMesh, m_resolve[0], m_resolve[1], m_hzbCopy, m_hzbReduce, m_geomCoverage, m_clearBuffer, m_shadingContrast, m_shadingTiles, m_shadingTilesReset, m_shadingRateImage, m_resolveCoarse[0], m_resolveCoarse[1], m_matClassify, m_matScatter, m_sssHorizontal, m_sssVertical, m_translucent, m_refractionCopy, m_refractionDown, m_vsmResetPso, m_vsmMark, m_vsmMarkAir, m_vsmMarkLocal, m_vsmFree, m_vsmInvalidate,
                                  m_vsmAlloc, m_vsmFinalize, m_vsmCull, m_vsmClear, m_vsmCopy, m_vsmRender, m_visibilityCut, m_shadowCut, m_shadowMeshCut, m_vsmRenderCut, m_forwardDepthCut, m_cluster, m_temporal, m_temporalLegacy,
                                  m_histogramClear, m_histogram, m_exposure, m_bloomDown, m_bloomUp, m_localDown, m_localBlur,
                                  m_ddgiTrace, m_ddgiUpdateIrr, m_ddgiUpdateVis, m_ddgiProbeUpdate, m_rtReflectTrace, m_rtReflectDenoise, m_skinning, m_skinBounds })
        {
            pc.destroy(h);
        }
        for (auto& row : m_matShade) for (PipelineHandle h : row) pc.destroy(h);
        for (auto& area : m_shadeLean) for (auto& row : area) for (PipelineHandle h : row) if (h.isValid()) pc.destroy(h);
        for (auto& row : m_fwdBin) for (PipelineHandle h : row) pc.destroy(h);
    }

    // kind: 0 = whole screen, 1 = calm tiles (T15.4), 2 + p = the bins of permutation p, last = the bin of all simple materials
    // (which has no full version: invalid until it is compiled).
    gfx::PipelineHandle WorldRenderer::shadePipeline(u32 area, u32 features, u32 kind)
    {
        constexpr u32 kSimple = 2 + content::kShadePermCount;
        const gfx::PipelineHandle full = kind == 0 ? m_resolve[area] : kind == 1 ? m_resolveCoarse[area] : kind < kSimple ? m_matShade[area][kind - 2] : gfx::PipelineHandle{};
        if (kind == kSimple) features &= ~8u;
        else if (kind >= 2) features |= 8u;  // a bin's shader has one model anyway
        if (features >= kShadeFeaturesAll) return full;
        gfx::PipelineHandle& lean = m_shadeLean[area][features][kind];
        if (!lean.isValid())
        {
            std::vector<std::string> defines{ std::format("AREA_LIGHTS={}", area), std::format("SHADE_FEATURES={}", features) };
            if (kind == 1) defines.push_back("COARSE_SHADING=1");
            if (kind >= 2 && kind < kSimple)
            {
                const u32 p = kind - 2;
                defines.push_back(std::format("SHADE_TEXTURES={}", p == 0 ? 0 : 1));
                defines.push_back(std::format("SHADE_MODEL={}", p == 0 ? 0 : p - 1));
            }
            lean = m_device.pipelines().createCompute({ std::format("World.MaterialShadeLean{}.{}.{}", kind, features, area),
                { "World/Meshlet.hlsl", kind >= 2 ? "MaterialShadeCS" : "ResolveCS", "cs_6_6", std::move(defines) } }, true);
        }
        // T16.6: at the first start on a computer the driver needs seconds for one of these. The frame does not stop for it: a version that
        // can do more shows the same picture, one that can do less is closer to it than a frozen one.
        auto& pc = m_device.pipelines();
        if (m_device.framesShown() > 0 && pc.isPending(lean))
        {
            pc.hurry(lean);
            const auto made = [&](gfx::PipelineHandle h) { return h.isValid() && !pc.isPending(h) && pc.get(h) != nullptr; };
            for (u32 f = features + 1; f < kShadeFeaturesAll; ++f)
                if ((f & features) == features && made(m_shadeLean[area][f][kind])) return m_shadeLean[area][f][kind];
            if (made(full)) return full;
            for (u32 f = features; f-- > 0;)
                if ((f & features) == f && made(m_shadeLean[area][f][kind])) return m_shadeLean[area][f][kind];
        }
        return pc.get(lean) ? lean : full;
    }

    WorldRenderer::ViewportState& WorldRenderer::viewportState(u32 viewportId)
    {
        auto it = m_viewports.find(viewportId);
        if (it != m_viewports.end()) return *it->second;
        auto vp = std::make_unique<ViewportState>();
        for (auto& rb : vp->pickReadback)
        {
            BufferDesc bd{};
            bd.size   = 256;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = std::format("PickReadback_{}", viewportId);
            rb = m_device.createBuffer(bd);
        }
        BufferDesc ed{};
        ed.size   = 16;
        ed.stride = 0;
        ed.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        ed.name   = std::format("ExposureState_{}", viewportId);
        vp->exposureState = m_device.createBuffer(ed);
        ed.size = 256 * 4;
        ed.name = std::format("LuminanceHistogram_{}", viewportId);
        vp->histogramBuffer = m_device.createBuffer(ed);
        ViewportState& ref = *vp;
        m_viewports.emplace(viewportId, std::move(vp));
        return ref;
    }

    namespace
    {
        // The forward (indexed, vertex-shader) pipeline state; T17.1 shares it between the
        // built-in permutations and the per-graph MaterialGraph pixel shaders.
        gfx::GraphicsPipelineDesc makeForwardDesc(bool sss)
        {
            gfx::GraphicsPipelineDesc d{};
            d.vs = { "World/Forward.hlsl", "ForwardVS", "vs_6_6" };
            d.ps = { "World/Forward.hlsl", "ForwardPS", "ps_6_6" };
            if (sss) d.ps.defines.push_back("FORWARD_SSS=1");
            d.renderTargetCount      = sss ? 6u : 3u;
            d.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            d.renderTargetFormats[1] = DXGI_FORMAT_R32_UINT;
            d.renderTargetFormats[2] = DXGI_FORMAT_R16G16_FLOAT;
            if (sss)
            {
                d.renderTargetFormats[3] = DXGI_FORMAT_R16G16B16A16_FLOAT;
                d.renderTargetFormats[4] = DXGI_FORMAT_R8G8B8A8_UNORM;
                d.renderTargetFormats[5] = DXGI_FORMAT_R8G8B8A8_UNORM;
            }
            d.depthFormat = DXGI_FORMAT_D32_FLOAT;
            return d;
        }
    }

    PipelineHandle WorldRenderer::forwardCut(bool sss, u32 perm)
    {
        PipelineHandle& h = m_fwdCut[sss ? 1 : 0][perm];
        if (h.isValid()) return h;
        GraphicsPipelineDesc d = makeForwardDesc(sss);
        d.name     = std::format("World.Forward{}Cut{}", sss ? "Sss" : "", perm);
        d.cullMode = D3D12_CULL_MODE_NONE;
        d.ps.defines.push_back("CUTOUTS=1");
        if (perm < content::kShadePermCount)
        {
            d.ps.defines.push_back(std::format("SHADE_TEXTURES={}", perm == 0 ? 0 : 1));
            d.ps.defines.push_back(std::format("SHADE_MODEL={}", perm == 0 ? 0 : perm - 1));
        }
        return h = m_device.pipelines().createGraphics(d);
    }

    void WorldRenderer::createPipelines()
    {
        PipelineCache& pc = m_device.pipelines();
        m_clearCounts = pc.createCompute({ "World.ClearCounts", { "World/Cull.hlsl", "ClearCountsCS", "cs_6_6" } });
        m_cull        = pc.createCompute({ "World.Cull", { "World/Cull.hlsl", "CullCS", "cs_6_6" } });
        m_clusterLodSelect = pc.createCompute({ "World.ClusterLodSelect", { "World/ClusterLod.hlsl", "ClusterLodSelectCS", "cs_6_6" } });

        GraphicsPipelineDesc shadow{};
        shadow.name                 = "World.Shadow";
        shadow.vs                   = { "World/Shadow.hlsl", "ShadowVS", "vs_6_6" };
        shadow.cullMode             = D3D12_CULL_MODE_NONE;
        shadow.depthFormat          = DXGI_FORMAT_D32_FLOAT;
        shadow.slopeScaledDepthBias = -1.5f;
        shadow.depthClip            = false;  // pancaking: casters behind the near plane still cast
        m_shadow = pc.createGraphics(shadow);
        shadow.name = "World.ShadowCut";  // T16.7
        shadow.vs   = { "World/Shadow.hlsl", "ShadowCutVS", "vs_6_6" };
        shadow.ps   = { "World/Shadow.hlsl", "ShadowCutPS", "ps_6_6" };
        m_shadowCut = pc.createGraphics(shadow);

        // T17.3: exact D32 depth copy between the cached static CSM atlas and the composed atlas.
        GraphicsPipelineDesc ccopy{};
        ccopy.name        = "World.CascadeCopy";
        ccopy.vs          = { "World/Shadow.hlsl", "CascadeCopyVS", "vs_6_6" };
        ccopy.ps          = { "World/Shadow.hlsl", "CascadeCopyPS", "ps_6_6" };
        ccopy.cullMode    = D3D12_CULL_MODE_NONE;
        ccopy.depthFormat = DXGI_FORMAT_D32_FLOAT;
        ccopy.depthTest   = true;
        ccopy.depthWrite  = true;
        ccopy.depthFunc   = D3D12_COMPARISON_FUNC_ALWAYS;
        m_cascadeCopy = pc.createGraphics(ccopy);

        GraphicsPipelineDesc fwd = makeForwardDesc(false);
        fwd.name = "World.Forward";
        m_forward = pc.createGraphics(fwd);

        // T17.1: depth-only prepass for the forward path (no pixel shader, depth write only).
        GraphicsPipelineDesc fwdDepth = fwd;
        fwdDepth.name              = "World.ForwardDepth";
        fwdDepth.vs                = { "World/Forward.hlsl", "ForwardDepthVS", "vs_6_6" };
        fwdDepth.ps                = {};
        fwdDepth.renderTargetCount = 0;
        m_forwardDepth = pc.createGraphics(fwdDepth);
        fwdDepth.name     = "World.ForwardDepthCut";  // T16.7
        fwdDepth.vs       = { "World/Forward.hlsl", "ForwardDepthCutVS", "vs_6_6" };
        fwdDepth.ps       = { "World/Forward.hlsl", "ForwardDepthCutPS", "ps_6_6" };
        fwdDepth.cullMode = D3D12_CULL_MODE_NONE;
        m_forwardDepthCut = pc.createGraphics(fwdDepth);

        GraphicsPipelineDesc sky = fwd;
        sky.name       = "World.Sky";
        sky.vs         = { "World/Post.hlsl", "FullscreenVS", "vs_6_6" };
        sky.ps         = { "World/Post.hlsl", "SkyPS", "ps_6_6" };
        sky.cullMode   = D3D12_CULL_MODE_NONE;
        sky.depthWrite = false;
        m_sky = pc.createGraphics(sky);

        // Forward path with SSS irradiance/mask/albedo targets (Phase 8, T8.2)
        GraphicsPipelineDesc fwdSss = makeForwardDesc(true);
        fwdSss.name                   = "World.ForwardSss";
        m_forwardSss = pc.createGraphics(fwdSss);

        // T8.6 forward binning: same permutations as m_matShade (perm 0 untextured standard,
        // 1 textured standard, 2..7 = shading model 1..6), plain and SSS-target variants.
        for (u32 sss = 0; sss < 2; ++sss)
        {
            for (u32 p = 0; p < content::kShadePermCount; ++p)
            {
                GraphicsPipelineDesc d = sss ? fwdSss : fwd;
                d.name = std::format("World.Forward{}Perm{}", sss ? "Sss" : "", p);
                d.ps.defines = { std::format("SHADE_TEXTURES={}", p == 0 ? 0 : 1), std::format("SHADE_MODEL={}", p == 0 ? 0 : p - 1) };
                if (sss) d.ps.defines.push_back("FORWARD_SSS=1");
                m_fwdBin[sss][p] = pc.createGraphics(d);
            }
        }

        GraphicsPipelineDesc skySss = fwdSss;
        skySss.name       = "World.SkySss";
        skySss.vs         = { "World/Post.hlsl", "FullscreenVS", "vs_6_6" };
        skySss.ps         = { "World/Post.hlsl", "SkyPS", "ps_6_6", { "FORWARD_SSS=1" } };
        skySss.cullMode   = D3D12_CULL_MODE_NONE;
        skySss.depthWrite = false;
        m_skySss = pc.createGraphics(skySss);

        GraphicsPipelineDesc comp{};
        comp.name                   = "World.Composite";
        comp.vs                     = { "World/Post.hlsl", "FullscreenVS", "vs_6_6" };
        comp.ps                     = { "World/Post.hlsl", "CompositePS", "ps_6_6" };
        comp.cullMode               = D3D12_CULL_MODE_NONE;
        comp.depthTest              = true;   // writes the resampled scene depth (SV_Depth)
        comp.depthWrite             = true;
        comp.depthFunc              = D3D12_COMPARISON_FUNC_ALWAYS;
        comp.renderTargetCount      = 1;
        comp.renderTargetFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        comp.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_composite = pc.createGraphics(comp);

        GraphicsPipelineDesc lines = comp;
        lines.name       = "World.Lines";
        lines.vs         = { "World/Post.hlsl", "LineVS", "vs_6_6" };
        lines.ps         = { "World/Post.hlsl", "LinePS", "ps_6_6" };
        lines.topology   = D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;
        lines.depthTest  = true;
        lines.depthWrite = false;
        lines.depthFunc  = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
        lines.blend[0]   = BlendState::alpha();
        m_lines = pc.createGraphics(lines);

        GraphicsPipelineDesc onTop = lines;
        onTop.name      = "World.LinesOnTop";
        onTop.depthTest = false;
        m_linesOnTop = pc.createGraphics(onTop);

        if (m_device.caps().supportsMeshShaders())
        {
            GraphicsPipelineDesc vis{};
            vis.name                   = "World.Visibility";
            vis.as                     = { "World/Meshlet.hlsl", "MeshletAS", "as_6_6" };
            vis.ms                     = { "World/Meshlet.hlsl", "MeshletMS", "ms_6_6" };
            vis.ps                     = { "World/Meshlet.hlsl", "MeshletPS", "ps_6_6" };
            vis.renderTargetCount      = 1;
            vis.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
            vis.depthFormat            = DXGI_FORMAT_D32_FLOAT;
            m_visibility = pc.createGraphics(vis);
            vis.name         = "World.VisibilityFade";  // T10.6
            vis.ps           = { "World/Meshlet.hlsl", "MeshletFadePS", "ps_6_6" };
            m_visibilityFade = pc.createGraphics(vis);
            vis.name         = "World.VisibilityCut";  // T16.7
            vis.ms           = { "World/Meshlet.hlsl", "MeshletCutMS", "ms_6_6" };
            vis.ps           = { "World/Meshlet.hlsl", "MeshletCutPS", "ps_6_6" };
            vis.cullMode     = D3D12_CULL_MODE_NONE;
            m_visibilityCut  = pc.createGraphics(vis);

            GraphicsPipelineDesc sm{};
            sm.name                 = "World.ShadowMeshlets";
            sm.as                   = { "World/Meshlet.hlsl", "ShadowAS", "as_6_6" };
            sm.ms                   = { "World/Meshlet.hlsl", "ShadowMS", "ms_6_6" };
            sm.cullMode             = D3D12_CULL_MODE_NONE;
            sm.depthFormat          = DXGI_FORMAT_D32_FLOAT;
            sm.slopeScaledDepthBias = -1.5f;
            sm.depthClip            = false;
            m_shadowMesh = pc.createGraphics(sm);
            sm.name         = "World.ShadowMeshletsCut";  // T16.7
            sm.ms           = { "World/Meshlet.hlsl", "ShadowCutMS", "ms_6_6" };
            sm.ps           = { "World/Meshlet.hlsl", "ShadowCutPS", "ps_6_6" };
            m_shadowMeshCut = pc.createGraphics(sm);

            // T10.4: software rasterizer for micro-triangles (SwRaster.hlsl).
            m_swRaster = pc.createCompute({ "World.SwRaster", { "World/SwRaster.hlsl", "SwRasterCS", "cs_6_6" } });
            m_swClear  = pc.createCompute({ "World.SwClear", { "World/SwRaster.hlsl", "SwClearCS", "cs_6_6" } });
            m_swArgs   = pc.createCompute({ "World.SwArgs", { "World/SwRaster.hlsl", "SwArgsCS", "cs_6_6" } });
            GraphicsPipelineDesc merge{};
            merge.name                   = "World.SwMerge";
            merge.vs                     = { "World/SwRaster.hlsl", "SwTileVS", "vs_6_6" };
            merge.ps                     = { "World/SwRaster.hlsl", "SwMergePS", "ps_6_6" };
            merge.cullMode               = D3D12_CULL_MODE_NONE;
            merge.depthClip              = false;
            merge.renderTargetCount      = 1;
            merge.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
            merge.depthFormat            = DXGI_FORMAT_D32_FLOAT;
            m_swMerge = pc.createGraphics(merge);
            // T15.4: adaptive shading
            m_shadingContrast   = pc.createCompute({ "World.ShadingContrast", { "World/CoarseShading.hlsl", "ShadingContrastCS", "cs_6_6" } });
            m_shadingTiles      = pc.createCompute({ "World.ShadingTiles", { "World/Meshlet.hlsl", "ShadingTilesCS", "cs_6_6" } });
            m_shadingTilesReset = pc.createCompute({ "World.ShadingTilesReset", { "World/CoarseShading.hlsl", "ShadingTilesResetCS", "cs_6_6" } });
            m_shadingRateImage  = pc.createCompute({ "World.ShadingRateImage", { "World/CoarseShading.hlsl", "ShadingRateCS", "cs_6_6" } });
            m_matClassify = pc.createCompute({ "World.MaterialClassify", { "World/Meshlet.hlsl", "MaterialClassifyCS", "cs_6_6" } });
            m_matScatter  = pc.createCompute({ "World.MaterialScatter", { "World/Meshlet.hlsl", "MaterialScatterCS", "cs_6_6" } });
            // [1]: with the code for rectangle / disk lights (T9.9), used only when the scene has some; it costs the others 0.2 ms.
            static constexpr const char* kShadeNames[content::kShadePermCount] = { "Untextured", "Textured", "ClearCoat", "Cloth", "Anisotropic", "Subsurface", "Foliage", "Hair" };
            for (u32 area = 0; area < 2; ++area)
            {
                const std::string areaDefine = std::format("AREA_LIGHTS={}", area);
                m_resolve[area] = pc.createCompute({ std::format("World.MaterialResolve{}", area ? "Area" : ""), { "World/Meshlet.hlsl", "ResolveCS", "cs_6_6", { areaDefine } } });
                m_resolveCoarse[area] = pc.createCompute({ std::format("World.MaterialResolveCoarse{}", area ? "Area" : ""), { "World/Meshlet.hlsl", "ResolveCS", "cs_6_6", { areaDefine, "COARSE_SHADING=1" } } });
                for (u32 p = 0; p < content::kShadePermCount; ++p)
                    m_matShade[area][p] = pc.createCompute({ std::format("World.MaterialShade{}{}", kShadeNames[p], area ? "Area" : ""), { "World/Meshlet.hlsl", "MaterialShadeCS", "cs_6_6",
                        { std::format("SHADE_TEXTURES={}", p == 0 ? 0 : 1), std::format("SHADE_MODEL={}", p == 0 ? 0 : p - 1), areaDefine } } });
            }
            m_hzbCopy    = pc.createCompute({ "World.HzbCopy", { "World/Meshlet.hlsl", "HzbCopyCS", "cs_6_6" } });
            m_hzbReduce  = pc.createCompute({ "World.HzbReduce", { "World/Meshlet.hlsl", "HzbReduceCS", "cs_6_6" } });
            m_geomCoverage = pc.createCompute({ "World.GeometryCoverage", { "World/Meshlet.hlsl", "GeometryCoverageCS", "cs_6_6" } });
            m_clearBuffer = pc.createCompute({ "World.ClearBuffer", { "World/Meshlet.hlsl", "ClearBufferCS", "cs_6_6" } });

            // Virtual shadow maps
            m_vsmResetPso   = pc.createCompute({ "Vsm.Reset", { "World/Vsm.hlsl", "VsmResetCS", "cs_6_6" } });
            m_vsmMark       = pc.createCompute({ "Vsm.Mark", { "World/Vsm.hlsl", "VsmMarkCS", "cs_6_6" } });
            m_vsmMarkAir    = pc.createCompute({ "Vsm.MarkAir", { "World/Vsm.hlsl", "VsmMarkAirCS", "cs_6_6" } });
            m_vsmMarkLocal  = pc.createCompute({ "Vsm.MarkLocal", { "World/Vsm.hlsl", "VsmMarkLocalCS", "cs_6_6" } });
            m_vsmFree       = pc.createCompute({ "Vsm.Free", { "World/Vsm.hlsl", "VsmFreeCS", "cs_6_6" } });
            m_vsmInvalidate = pc.createCompute({ "Vsm.Invalidate", { "World/Vsm.hlsl", "VsmInvalidateCS", "cs_6_6" } });
            m_vsmAlloc      = pc.createCompute({ "Vsm.Alloc", { "World/Vsm.hlsl", "VsmAllocCS", "cs_6_6" } });
            m_vsmFinalize   = pc.createCompute({ "Vsm.Finalize", { "World/Vsm.hlsl", "VsmFinalizeCS", "cs_6_6" } });
            m_vsmCull       = pc.createCompute({ "Vsm.Cull", { "World/Vsm.hlsl", "VsmCullCS", "cs_6_6" } });
            GraphicsPipelineDesc vc{};
            vc.name        = "Vsm.ClearPages";
            vc.ms          = { "World/Vsm.hlsl", "VsmClearMS", "ms_6_6" };
            vc.cullMode    = D3D12_CULL_MODE_NONE;
            vc.depthFormat = DXGI_FORMAT_D32_FLOAT;
            vc.depthTest   = true;
            vc.depthWrite  = true;
            vc.depthFunc   = D3D12_COMPARISON_FUNC_ALWAYS;
            m_vsmClear = pc.createGraphics(vc);
            vc.name    = "Vsm.CopyStatic";  // T9.10
            vc.ps      = { "World/Vsm.hlsl", "VsmCopyPS", "ps_6_6" };
            m_vsmCopy  = pc.createGraphics(vc);
            GraphicsPipelineDesc vr{};
            vr.name        = "Vsm.RenderPages";
            vr.as          = { "World/Vsm.hlsl", "VsmAS", "as_6_6" };
            vr.ms          = { "World/Vsm.hlsl", "VsmMS", "ms_6_6" };
            vr.cullMode    = D3D12_CULL_MODE_NONE;
            vr.depthFormat = DXGI_FORMAT_D32_FLOAT;
            vr.depthTest   = true;
            vr.depthWrite  = true;
            vr.depthFunc   = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
            vr.depthClip   = false;  // casters beyond the depth range clamp instead of vanishing
            m_vsmRender = pc.createGraphics(vr);
            vr.name        = "Vsm.RenderPagesCut";  // T16.7
            vr.ms          = { "World/Vsm.hlsl", "VsmCutMS", "ms_6_6" };
            vr.ps          = { "World/Vsm.hlsl", "VsmCutPS", "ps_6_6" };
            m_vsmRenderCut = pc.createGraphics(vr);
        }
        m_cluster        = pc.createCompute({ "World.Cluster", { "World/Cluster.hlsl", "ClusterCS", "cs_6_6" } });
        m_decalCluster   = pc.createCompute({ "World.DecalCluster", { "World/Cluster.hlsl", "DecalClusterCS", "cs_6_6" } });
        m_temporal       = pc.createCompute({ "World.TemporalUpscale", { "World/Temporal.hlsl", "TemporalUpscaleCS", "cs_6_6" } });
        m_temporalLegacy = pc.createCompute({ "World.Temporal", { "World/Temporal.hlsl", "TemporalCS", "cs_6_6" } });
        m_histogramClear = pc.createCompute({ "World.HistogramClear", { "World/Exposure.hlsl", "ClearHistogramCS", "cs_6_6" } });
        m_histogram      = pc.createCompute({ "World.Histogram", { "World/Exposure.hlsl", "HistogramCS", "cs_6_6" } });
        m_exposure       = pc.createCompute({ "World.Exposure", { "World/Exposure.hlsl", "ExposureCS", "cs_6_6" } });
        m_bloomDown      = pc.createCompute({ "World.BloomDown", { "World/Bloom.hlsl", "DownCS", "cs_6_6" } });
        m_bloomUp        = pc.createCompute({ "World.BloomUp", { "World/Bloom.hlsl", "UpCS", "cs_6_6" } });
        m_localDown      = pc.createCompute({ "World.LocalExposureDown", { "World/LocalExposure.hlsl", "DownCS", "cs_6_6" } });
        m_localBlur      = pc.createCompute({ "World.LocalExposureBlur", { "World/LocalExposure.hlsl", "BlurCS", "cs_6_6" } });
        m_skinning       = pc.createCompute({ "World.Skinning", { "World/Skinning.hlsl", "SkinningCS", "cs_6_6" } });
        m_skinBounds     = pc.createCompute({ "World.SkinBounds", { "World/Skinning.hlsl", "SkinBoundsCS", "cs_6_6" } });
        m_sssHorizontal  = pc.createCompute({ "World.SssHorizontal", { "World/SubsurfaceScattering.hlsl", "SssHorizontalCS", "cs_6_6" } });
        m_sssVertical    = pc.createCompute({ "World.SssVertical", { "World/SubsurfaceScattering.hlsl", "SssVerticalCS", "cs_6_6" } });
        m_refractionCopy = pc.createCompute({ "World.RefractionCopy", { "World/Translucent.hlsl", "RefractionCopyCS", "cs_6_6" } });
        m_refractionDown = pc.createCompute({ "World.RefractionDown", { "World/Translucent.hlsl", "RefractionDownCS", "cs_6_6" } });
        {
            // T8.3: sorted forward translucents + T14.7 reactive mask on RT1.
            GraphicsPipelineDesc tr{};
            tr.name                   = "World.Translucent";
            tr.vs                     = { "World/Translucent.hlsl", "ForwardVS", "vs_6_6" };
            tr.ps                     = { "World/Translucent.hlsl", "TranslucentPS", "ps_6_6" };
            tr.renderTargetCount      = 2;
            tr.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
            tr.renderTargetFormats[1] = DXGI_FORMAT_R8_UNORM;
            tr.blend[1]               = { true, D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX,
                                          D3D12_BLEND_ONE, D3D12_BLEND_ONE, D3D12_BLEND_OP_MAX, D3D12_COLOR_WRITE_ENABLE_ALL };
            tr.depthTest              = false;
            tr.depthWrite             = false;
            m_translucent = pc.createGraphics(tr);
        }
        if (m_device.caps().supportsRaytracing())
        {
            m_ddgiTrace        = pc.createCompute({ "World.DdgiTrace", { "World/Ddgi.hlsl", "DdgiTraceCS", "cs_6_6" } });
            m_ddgiUpdateIrr    = pc.createCompute({ "World.DdgiUpdateIrr", { "World/Ddgi.hlsl", "DdgiUpdateIrrCS", "cs_6_6" } });
            m_ddgiUpdateVis    = pc.createCompute({ "World.DdgiUpdateVis", { "World/Ddgi.hlsl", "DdgiUpdateVisCS", "cs_6_6" } });
            m_ddgiProbeUpdate  = pc.createCompute({ "World.DdgiProbeUpdate", { "World/Ddgi.hlsl", "DdgiProbeUpdateCS", "cs_6_6" } });
            m_rtReflectTrace   = pc.createCompute({ "World.RtReflectTrace", { "World/RtReflections.hlsl", "RtReflectTraceCS", "cs_6_6" } });
            m_rtReflectDenoise = pc.createCompute({ "World.RtReflectDenoise", { "World/RtReflections.hlsl", "RtReflectDenoiseCS", "cs_6_6" } });
        }
    }

    void WorldRenderer::ensureDdgi(u32 cascades)
    {
        if (m_ddgiIrradiance.isValid() && m_ddgiCascadeCount == cascades) return;
        // T9.5: the atlases stack the cascades, so switching them on or off re-creates everything and restarts.
        if (m_ddgiIrradiance.isValid()) m_device.destroy(m_ddgiIrradiance);
        if (m_ddgiVisibility.isValid()) m_device.destroy(m_ddgiVisibility);
        if (m_ddgiProbeData.isValid()) m_device.destroy(m_ddgiProbeData);
        for (auto& rb : m_ddgiProbeReadback) if (rb.isValid()) m_device.destroy(rb);
        for (auto& meta : m_ddgiProbeMeta) meta.pending = false;
        std::memset(m_ddgiCounts, 0, sizeof(m_ddgiCounts));
        m_ddgiProbeDebug.clear();
        m_ddgiCascadeCount = cascades;
        TextureDesc irr{};
        irr.width  = kDdgiDimX * kDdgiDimY * kDdgiIrrTile;
        irr.height = kDdgiDimZ * cascades * kDdgiIrrTile;
        irr.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        irr.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        irr.name   = "DDGI.Irradiance";
        m_ddgiIrradiance = m_device.createTexture(irr);

        TextureDesc vis{};
        vis.width  = kDdgiDimX * kDdgiDimY * kDdgiVisTile;
        vis.height = kDdgiDimZ * cascades * kDdgiVisTile;
        vis.format = DXGI_FORMAT_R16G16_FLOAT;
        vis.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
        vis.name   = "DDGI.Visibility";
        m_ddgiVisibility = m_device.createTexture(vis);

        // T9.4: relocation offset + state per probe (by storage slot), and its stats / debug-view readback.
        BufferDesc pd{};
        pd.size   = u64{ kDdgiProbes } * cascades * 16;
        pd.stride = 16;
        pd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
        pd.name   = "DDGI.ProbeData";
        m_ddgiProbeData = m_device.createBuffer(pd);
        for (auto& rb : m_ddgiProbeReadback)
        {
            BufferDesc bd{};
            bd.size   = u64{ kDdgiProbes } * cascades * 16;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "DDGI.ProbeReadback";
            rb = m_device.createBuffer(bd);
        }
        m_ddgiReset = true;
        m_ddgiProbeReset = true;
    }

    void WorldRenderer::ensureVsm()
    {
        if (m_vsmPool.isValid()) return;
        TextureDesc td{};
        td.width      = 8192;
        td.height     = 4096;
        td.format     = DXGI_FORMAT_D32_FLOAT;
        td.usage      = TextureUsage::DepthStencil | TextureUsage::ShaderResource;
        td.clearDepth = 0.0f;
        td.name       = "Vsm.PhysicalPool";
        m_vsmPool = m_device.createTexture(td);
        auto raw = [this](u64 bytes, const char* name) {
            BufferDesc bd{};
            bd.size   = bytes;
            bd.stride = 0;
            bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            bd.name   = name;
            return m_device.createBuffer(bd);
        };
        m_vsmTable     = raw(u64{ kVsmTotalEntries } * 4, "Vsm.PageTable");
        m_vsmTags      = raw(u64{ kVsmTotalEntries } * 4, "Vsm.PageTags");
        m_vsmRequests  = raw(u64{ kVsmTotalEntries } * 4, "Vsm.Requests");
        m_vsmStack     = raw(u64{ kVsmPoolPages } * 4, "Vsm.FreeStack");
        m_vsmFreeCount = raw(16, "Vsm.FreeCount");
        for (auto& rb : m_vsmReadback)
        {
            BufferDesc bd{};
            bd.size   = 256;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "Vsm.StatsReadback";
            rb = m_device.createBuffer(bd);
        }
        m_vsmNeedsReset = true;
    }

    void WorldRenderer::ensureHistory(ViewportState& vp, u32 width, u32 height)
    {
        if (vp.history[0].isValid() && vp.historyDepth[0].isValid() && vp.historyWidth == width && vp.historyHeight == height) return;
        for (auto& h : vp.history)
        {
            if (h.isValid()) m_device.destroy(h);
            TextureDesc td{};
            td.width  = width;
            td.height = height;
            td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            td.name   = "TemporalHistory";
            h = m_device.createTexture(td);
        }
        for (auto& d : vp.historyDepth)
        {
            if (d.isValid()) m_device.destroy(d);
            TextureDesc td{};
            td.width  = width;
            td.height = height;
            td.format = DXGI_FORMAT_R16_FLOAT;
            td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            td.name   = "TemporalHistoryDepth";
            d = m_device.createTexture(td);
        }
        vp.historyWidth      = width;
        vp.historyHeight     = height;
        vp.historyValid      = false;
        vp.historyDepthValid = false;
    }

    void WorldRenderer::requestPick(u32 x, u32 y, u32 viewportId)  // output-resolution pixel
    {
        ViewportState& vp = viewportState(viewportId);
        if (!vp.pickInFlight) vp.pickRequest = std::make_pair(x, y);
    }

    std::optional<u32> WorldRenderer::takePickResult(u32 viewportId)
    {
        ViewportState& vp = viewportState(viewportId);
        if (!vp.pickInFlight || m_device.frameIndex() < vp.pickFrame + kMaxFramesInFlight) return std::nullopt;
        vp.pickInFlight = false;
        u32 v = 0;
        std::memcpy(&v, m_device.get(vp.pickReadback[vp.pickSlot]).mapped, sizeof(u32));
        return v;
    }

    // T10.1: editor lines arrive in world space (float); the GPU wants them relative to the render origin.
    const LineVertex* WorldRenderer::relativeLines(const std::vector<LineVertex>& lines, const DVec3& origin)
    {
        if (origin == DVec3{}) return lines.data();
        m_lineScratch.assign(lines.begin(), lines.end());
        const Vec3 o = origin.toFloat();
        for (LineVertex& v : m_lineScratch) v.position = v.position - o;
        return m_lineScratch.data();
    }

    // T15.5: what the picture gives up, step by step, when the pools at their minimum still do not fit.
    static void reduceForMemory(RenderSettings& s, u32 step)
    {
        if (step >= 1) { s.shadowStaticCache = false; s.cascadeCache = false; }  // 128 MiB: the second layer of the shadow pages
        if (step >= 2)
        {
            s.renderScale = (std::max)(0.5f, s.renderScale * 0.75f);  // render targets and histories
            s.fogQuality  = (std::min)(s.fogQuality, 1u);
        }
        if (step >= 3)
        {
            s.renderScale = 0.5f;
            s.rtReflections = false;  // its histories
        }
    }

    void WorldRenderer::addPasses(RenderGraph& graph, Scene& scene, const RenderView& view, const RenderSettings& wantedSettings,
                                  const EditorOverlay* overlay, RGTexture output, u32 viewportId)
    {
        ViewportState& vp = viewportState(viewportId);
        const u64 frameIdx = m_device.frameIndex();
        const bool isPrimary = (m_cachedFrame != frameIdx);
        if (isPrimary)
        {
            m_device.vram().setEnabled(wantedSettings.vramBudget);
            m_device.vram().setForced(static_cast<u64>(wantedSettings.vramBudgetMB) << 20);
        }
        std::optional<RenderSettings> reduced;
        if (const u32 step = m_device.vram().pressure(); step > 0)
        {
            reduced = wantedSettings;
            reduceForMemory(*reduced, step);
        }
        const RenderSettings& settings = reduced ? *reduced : wantedSettings;
        ScopedCpuTimer lap("Render: frame setup");  // T15.1
        JobSystem* const jobs = settings.multithreadedFrame ? m_device.jobSystem() : nullptr;
        const auto runParallel = [jobs](usize count, usize chunk, auto&& body) {
            if (jobs) jobs->parallelFor(count, chunk, body, jobs->frameThreads());
            else if (count) body(usize{ 0 }, count);
        };
        if (isPrimary) graph.setSplitRecording(settings.multithreadedFrame);
        const u32 pageWishesBefore = isPrimary ? std::exchange(m_pageWishes, 0u) : 0u;  // T26.9
        if (isPrimary) m_framePageWishes = m_frameTextureWishes = {};
        // T10.1: everything the GPU sees is relative to this origin (xz near the camera, height absolute).
        // One origin per frame (the primary view's), so per-frame shared GPU state (particles) suits every viewport.
        if (isPrimary)
            m_renderOrigin = settings.cameraRelative ? DVec3{ std::round(view.position.x / kOriginGrid) * kOriginGrid, 0.0, std::round(view.position.z / kOriginGrid) * kOriginGrid } : DVec3{};
        const DVec3 renderOrigin = m_renderOrigin;
        const auto rel = [&renderOrigin](const DVec3& p) { return (p - renderOrigin).toFloat(); };
        const auto relWorld = [&renderOrigin](const TransformComponent& t) { return t.world.withTranslation((t.worldPosition - renderOrigin).toFloat()); };
        const Vec3 camPos = rel(view.position);
        // Meshlet counters written kMaxFramesInFlight frames ago (this slot's fence has passed).
        const u32 statsSlot = m_device.frameSlot();
        if (isPrimary)
        {
            const auto prevCounters = std::make_tuple(m_stats.meshletsDrawn, m_stats.meshletsPhase1, m_stats.meshletsPhase2);
            const auto prevVsm = std::make_tuple(m_stats.vsmPagesRendered, m_stats.vsmCommands, m_stats.vsmPagesResident, m_stats.vsmPagesAllocated,
                                                 m_stats.vsmStaticCommands, m_stats.vsmPagesBuilt, m_stats.vsmPagesReused);
            const u32 prevImpostorsDrawn = m_stats.impostorsDrawn, prevImpostorPairs = m_stats.impostorShadowPairs;
            const auto prevShading = std::make_tuple(m_stats.coarseTiles, m_stats.shadingTiles);
            m_stats = {};
            m_stats.impostorsDrawn = prevImpostorsDrawn;
            m_stats.impostorShadowPairs = prevImpostorPairs;
            m_translucentDraws.clear();
            std::tie(m_stats.meshletsDrawn, m_stats.meshletsPhase1, m_stats.meshletsPhase2) = prevCounters;
            if (m_statsPending[statsSlot])
            {
                u32 c[32]{};
                std::memcpy(c, m_device.get(m_statsReadback[statsSlot]).mapped, sizeof(c));
                m_gpuCounters[0] = c[4] + c[5] + c[6] + c[10];  // mesh shader + T10.4 software raster
                m_gpuCounters[1] = c[7];
                for (u32 i = 0; i < 6; ++i) m_gpuCounters[8 + i] = c[16 + i];  // cut header, copied to byte 64 (0 without cluster LOD)
                m_gpuCounters[14] = c[8] + c[9];  // T10.4: software-rasterized clusters (phase 0/1 + phase 2), may exceed the list
                m_gpuCounters[15] = c[10];
                // T10.4: software raster on above swRasterMinTriangles qualifying triangles, off below half of it.
                const u32 minTris = settings.swRasterMinTriangles;
                m_swAutoOn = c[10] >= minTris || (m_swAutoOn && c[10] >= minTris / 2);
                m_stats.meshletsDrawn  = c[0] + c[1] + c[2];
                m_stats.meshletsPhase1 = c[1];
                m_stats.meshletsPhase2 = c[2];
                m_stats.impostorsDrawn = c[11];
                m_stats.holePixels     = c[24];
                m_stats.holeAt         = c[25];
                if (const u32 tiles = m_shadingTilesPending[statsSlot]; tiles > 0)  // T15.4: worth it from 10% on, no longer below 5%
                {
                    m_stats.coarseTiles  = c[26];
                    m_stats.shadingTiles = tiles;
                    m_adaptiveShadingPays = c[26] * 100ull >= tiles * (m_adaptiveShadingPays ? 5ull : 10ull);
                }
                else std::tie(m_stats.coarseTiles, m_stats.shadingTiles) = prevShading;
                m_geomCoverage01 = static_cast<f32>(c[3]) / (64.0f * 32.0f);  // GeometryCoverageCS grid
                m_cutView = m_cutViews[statsSlot];
                m_statsPending[statsSlot] = false;
            }
            else m_geomCoverage01 = -1.0f;  // no visibility pass that frame (forward path): unknown -> async
            // T7.5: hysteresis band 15-25% so the queue doesn't flip every frame near the 20% mark.
            m_cloudsOnGraphics = m_geomCoverage01 >= 0.0f && (m_cloudsOnGraphics ? m_geomCoverage01 < 0.25f : m_geomCoverage01 < 0.15f);
            m_stats.geometryCoverage = m_geomCoverage01;
            m_stats.trianglesDrawn         = m_gpuCounters[0];
            m_stats.coveredPixels          = m_gpuCounters[1];
            m_stats.clusterCutClusters     = m_gpuCounters[9];
            m_stats.clusterCutTriangles    = m_gpuCounters[10];
            m_stats.clusterShadowClusters  = m_gpuCounters[11];
            m_stats.clusterShadowTriangles = m_gpuCounters[12];
            m_stats.clusterOverflow        = m_gpuCounters[13];
            m_stats.swClusters             = m_gpuCounters[14];
            m_stats.swTriangles            = m_gpuCounters[15];
            std::tie(m_stats.vsmPagesRendered, m_stats.vsmCommands, m_stats.vsmPagesResident, m_stats.vsmPagesAllocated,
                     m_stats.vsmStaticCommands, m_stats.vsmPagesBuilt, m_stats.vsmPagesReused) = prevVsm;
            if (m_vsmPending[statsSlot])
            {
                u32 c[8]{};
                std::memcpy(c, m_device.get(m_vsmReadback[statsSlot]).mapped, sizeof(c));
                m_stats.vsmPagesRendered  = c[0];
                m_stats.vsmCommands       = (std::min)(c[1], kVsmMaxCommands);
                m_stats.vsmPagesResident  = kVsmPoolPages - (std::min)(c[2], kVsmPoolPages);
                m_stats.vsmPagesAllocated = c[3];
                m_stats.vsmStaticCommands = (std::min)(c[4], kVsmMaxCommands);
                m_stats.vsmPagesBuilt     = c[5];
                m_stats.vsmPagesReused    = c[6];
                m_stats.impostorShadowPairs = c[7];
                m_vsmPending[statsSlot] = false;
            }
            m_stats.vsmPoolPages = kVsmPoolPages;
            // T9.4: probe states written kMaxFramesInFlight frames ago -> counts + probe debug view.
            if (m_ddgiProbeMeta[statsSlot].pending)
            {
                const DdgiReadbackMeta& pm = m_ddgiProbeMeta[statsSlot];
                const auto* src = reinterpret_cast<const f32*>(m_device.get(m_ddgiProbeReadback[statsSlot]).mapped);
                m_ddgiProbeDebug.resize(kDdgiProbes * pm.cascades);
                std::memset(m_ddgiCounts, 0, sizeof(m_ddgiCounts));
                const u32 dims[3] = { kDdgiDimX, kDdgiDimY, kDdgiDimZ };
                for (u32 i = 0; i < kDdgiProbes * pm.cascades; ++i)
                {
                    const u32 c = i / kDdgiProbes, j = i % kDdgiProbes;
                    const u32 coord[3] = { j % kDdgiDimX, (j / kDdgiDimX) % kDdgiDimY, j / (kDdgiDimX * kDdgiDimY) };
                    u32 s[3];
                    for (int k = 0; k < 3; ++k) s[k] = (coord[k] + static_cast<u32>(pm.scroll[c][k])) % dims[k];
                    const f32* p = src + 4 * (c * kDdgiProbes + (s[2] * kDdgiDimY + s[1]) * kDdgiDimX + s[0]);
                    const f32 spacing = pm.origin[c].w;
                    const Vec3 offset{ p[0], p[1], p[2] };
                    DdgiProbeDebug& d = m_ddgiProbeDebug[i];
                    d.gridPosition = pm.origin[c].xyz() + Vec3(static_cast<f32>(coord[0]), static_cast<f32>(coord[1]), static_cast<f32>(coord[2])) * spacing;
                    d.position     = d.gridPosition + offset;
                    d.state        = (std::min)(static_cast<u32>(p[3]) & 3u, 2u);
                    d.cascade      = c;
                    ++m_ddgiCounts[c][d.state];
                    if ((offset - Vec3(0.0f, 0.02f * spacing, 0.0f)).lengthSq() > 1e-4f) ++m_ddgiCounts[c][3];  // beyond the start nudge
                }
                m_ddgiProbeMeta[statsSlot].pending = false;
            }
            m_atmosphere->beginFrame();
            scene.updateTransforms(jobs);
            m_assets.fileReader().setDirect(settings.directStorage);
            m_assets.clusterStreamer().settings().streaming = settings.clusterStreaming;
            m_assets.clusterStreamer().settings().budgetMB  = settings.clusterPoolMB;
            m_assets.streamer().settings().tiles            = settings.textureTiles;
            m_assets.setCutouts(settings.cutouts);
            m_cachedTables = m_assets.buildFrameTables();
            m_cachedFrame  = frameIdx;
            if (settings.impostors)
            {
                m_impostors->updateAssets(scene, m_cachedTables, settings.impostorBake);
                m_impostors->updateFoliage(scene);
                m_stats.impostorsWaiting = m_impostors->stats().waiting;
                m_stats.impostorsBaked   = m_impostors->stats().baked;
                m_stats.impostorsLoaded  = m_impostors->stats().loaded;
            }
        }
        ecs::Registry& reg = scene.registry();

        lap.next("Render: lights, sky, decals");
        // ---- environment -------------------------------------------------------------
        EnvironmentComponent env{};
        reg.each<EnvironmentComponent>([&](ecs::EntityId, EnvironmentComponent& e) { env = e; });

        // T26.2: the zones the viewer is in. What the weather sets too comes after the weather.
        LookSun lookSun{};
        const bool looks = settings.lookZones && !view.orthographic;
        if (looks)
        {
            f32 hour = settings.timeOverride >= 0.0f ? settings.timeOverride : env.timeOfDay;
            if (settings.timeOfDay && (env.timeOfDayEnabled || settings.timeOverride >= 0.0f))  // the clock of T7.1 below
                hour += (scene.playTime() > 0.0 ? static_cast<f32>(scene.playTime()) : m_animTime) * 24.0f / ((std::max)(env.dayLengthMinutes, 0.1f) * 60.0f) * settings.daySpeed;
            const bool playing = scene.playTime() > 0.0;
            vp.looks.update(scene, view.position.toFloat(), hour, view.deltaTime, view.cameraCut || !playing, playing, overlay ? overlay->selectedEntity : 0u);
            vp.looks.apply(env, lookSun, false);
            if (vp.looks.weather() != 0) env.weatherTransitionSeconds = (std::max)(vp.looks.weatherSeconds(), 0.25f);
        }
        if (isPrimary) m_stats.lookZones = looks ? vp.looks.active() : 0u;

        // T7.7, T26.1: the weather of this moment. A strike of lightning is one of the lights, so this comes before them.
        const WeatherValues weather = !m_weather ? WeatherValues{} : !isPrimary ? m_weather->values() :
            m_weather->update(env, settings, view.deltaTime, view.cameraCut, settings.weather ? weatherAskedFor(scene, m_assets, env, settings, looks ? vp.looks.weather() : 0) : WeatherGoal{});
        WeatherNow& weatherNow = scene.weatherNow();
        const bool mayStrike = m_weather && settings.lightning && ((weather.active && weather.lightning > 0.0f) || !weatherNow.strikes.empty());  // a script may ask for one in any weather
        if (isPrimary)
        {
            if (mayStrike)
                stepStrikes(weatherNow.strikes, { weather.active ? weather.lightning : 0.0f, weather.lightningNearest, weather.lightningFarthest, weather.lightningBolts, env.cloudBase - static_cast<f32>(view.position.y) },
                            view.position, std::clamp(view.deltaTime, 0.0f, 0.1f), weatherNow.random);
            else weatherNow.strikes.clear();
            tellWeather(weatherNow, weather, env, m_assets);
        }
        // The brightest strike of the moment.
        const WeatherStrike* strike = nullptr;
        f32 strikeLight = 0.0f;
        for (const WeatherStrike& s : weatherNow.strikes)
            if (const f32 near1 = s.light() / (1.0f + s.distance * s.distance * 1e-6f); mayStrike && !s.dark() && near1 > strikeLight) { strike = &s; strikeLight = near1; }

        // ---- lights ------------------------------------------------------------------
        bool hasSun = false;
        Vec3 sunDir{ 0.4f, 0.8f, 0.3f };
        Vec3 sunColor{ 0, 0, 0 };
        bool sunShadows = false;
        std::vector<GpuLight> lights;
        u64 lightLayout = 0x9E3779B97F4A7C15ull;  // T9.7: identity and order of the lights (ReSTIR reservoirs keep indices)
        std::vector<std::pair<ecs::EntityId, u32>> areaLightIndex;  // T9.9: rectangle / disk lights and their index in `lights`
        std::vector<u64> shadowKeys;   // T9.1: shadow-casting local lights (primary view, setting on)
        std::vector<u32> shadowLights; //       their index in `lights`
        std::vector<DVec3> shadowPositions;  // T10.1: their absolute position
        const bool wantLocalShadows = isPrimary && settings.localLightShadows;
        std::vector<GpuLightPattern> lightPatterns;  // T26.8
        const f64 lightClock = scene.playTime() > 0.0 ? scene.playTime() : static_cast<f64>(m_animTime);
        if (isPrimary) m_lightPicturesNow.clear();
        const auto patternOf = [&](const LightComponent& l, const TransformComponent& t, GpuLight& g) {
            GpuLightPattern p{};
            p.picture = p.profile = kInvalidIndex;
            const bool spot = l.type == LightType::Spot;
            if (const content::TextureAsset* a = l.profile.isValid() ? m_assets.texture(l.profile.id) : nullptr; a && a->streamSlot == kInvalidIndex) p.profile = a->srv;
            if (const content::TextureAsset* a = l.pattern.isValid() ? m_assets.texture(l.pattern.id) : nullptr)
            {
                p.texels = static_cast<f32>((std::max)(a->width, a->height));
                if (a->streamSlot == kInvalidIndex) p.picture = a->srv;
                else
                {
                    u32 mip = 0;
                    while ((static_cast<u32>(p.texels) >> mip) > 1024u) ++mip;
                    if (isPrimary)
                    {
                        m_assets.streamer().pinMip(a->streamSlot, mip);
                        m_lightPicturesNow.push_back(a->streamSlot);
                    }
                    const i32 here = m_assets.streamer().residentMip(a->streamSlot);
                    if (here >= 0) { p.picture = a->srv; p.firstMip = static_cast<f32>(here); }
                }
            }
            p.square = spot && l.wholePicture ? 1u : 0u;
            if (p.picture == kInvalidIndex && p.profile == kInvalidIndex && !p.square) return;
            const auto& M = t.world.m;
            const Vec3 up = Vec3{ M._21, M._22, M._23 };
            p.right   = Vec3::cross(up, g.direction).normalized();
            p.up      = Vec3::cross(g.direction, p.right);
            p.scroll  = { -static_cast<f32>(std::fmod(static_cast<f64>(l.patternRight) * lightClock, 1.0)), static_cast<f32>(std::fmod(static_cast<f64>(l.patternUp) * lightClock, 1.0)) };
            p.repeats = (std::max)(l.patternScale, 0.01f);
            p.blur    = std::clamp(l.patternBlur, 0.0f, 1.0f) * 0.35f;
            if (spot)
            {
                p.tanOuter = std::tan(std::clamp(l.outerConeDegrees, 0.5f, 88.0f) * kDegToRad);
                if (p.square)  // its shadow map goes around the corners, however it is turned
                {
                    const f32 cosOuter = std::clamp(std::cos(std::atan(p.tanOuter * 1.42f)), 0.02f, 1.0f);
                    g.spotScale  = 1.0f / (std::max)(1.0f - cosOuter, 1e-3f);
                    g.spotOffset = -cosOuter * g.spotScale;
                }
            }
            const u32 at = static_cast<u32>(lightPatterns.size());
            g.pad[0] = 2.0f;
            std::memcpy(&g.pad[1], &at, 4);
            lightPatterns.push_back(p);
        };
        reg.each<LightComponent, TransformComponent>([&](ecs::EntityId id, LightComponent& l, TransformComponent& t) {
            const Vec3 forward = t.world.transformVector({ 0, 0, 1 }).normalized();
            if (l.type == LightType::Directional)
            {
                if (hasSun) return;
                hasSun     = true;
                sunDir     = -forward;
                sunColor   = l.color * l.intensity;
                sunShadows = l.castShadows;
                return;
            }
            if (lights.size() >= kMaxLights) return;
            GpuLight g{};
            g.position  = rel(t.worldPosition);
            g.range     = (std::max)(l.range, 0.01f);
            g.color     = l.color * l.intensity;
            const bool area = areaLight(l);
            g.type      = static_cast<u32>(area ? LightType::Spot : l.type);
            g.direction = forward;
            const f32 outer = area ? 80.0f : l.outerConeDegrees, inner = area ? 0.0f : l.innerConeDegrees;
            const f32 cosOuter = std::cos(outer * kDegToRad);
            const f32 cosInner = std::cos((std::min)(inner, outer - 0.1f) * kDegToRad);
            g.spotScale  = 1.0f / (std::max)(cosInner - cosOuter, 1e-3f);
            g.spotOffset = -cosOuter * g.spotScale;
            g.shadowSlot = kNoShadowSlot;
            Vec3 sway{};
            if (settings.lightPatterns)  // T26.8
            {
                if (l.life != LightLife::Steady)
                {
                    const u64 key = scene.uuid(id);
                    g.color    = g.color * lightLife(l, lightClock, key);
                    sway       = lightSway(l, lightClock, key);
                    g.position = g.position + sway;
                }
                if (!area && (l.pattern.isValid() || l.profile.isValid() || l.wholePicture)) patternOf(l, t, g);
            }
            if (area && settings.areaLights)
            {
                packAreaLight(g, l, relWorld(t));
                areaLightIndex.emplace_back(id, static_cast<u32>(lights.size()));
            }
            if (wantLocalShadows && l.castShadows)
            {
                shadowKeys.push_back(((u64{ id.generation } << 32) | id.index) + 1);
                shadowLights.push_back(static_cast<u32>(lights.size()));
                shadowPositions.push_back(t.worldPosition + DVec3(sway));
            }
            lightLayout = lightLayout * 1099511628211ull + ((u64{ id.generation } << 32) | id.index);
            lights.push_back(g);
        });
        if (isPrimary)  // pictures nobody throws any more may leave the memory
        {
            for (const u32 slot : m_lightPictures) if (std::ranges::find(m_lightPicturesNow, slot) == m_lightPicturesNow.end()) m_assets.streamer().pinMip(slot, content::kCookedMaxMips);
            std::swap(m_lightPictures, m_lightPicturesNow);
        }
        sunColor = sunColor * lookSun.sunTint * lookSun.sunIntensity;  // T26.2
        // T26.1: as bright as this many suns one kilometre away. Its place in the list stays while it may strike, so the others keep theirs.
        const f32 strikePower = hasSun ? (std::max)(sunColor.x * 0.2126f + sunColor.y * 0.7152f + sunColor.z * 0.0722f, 1.0f) * 0.16f : 0.7f;
        u32 strikeIndex = kInvalidIndex;
        if (mayStrike && lights.size() < kMaxLights)
        {
            strikeIndex = static_cast<u32>(lights.size());
            GpuLight g{};
            g.position   = { -1e7f, -1e7f, -1e7f };
            g.type       = static_cast<u32>(LightType::Spot);
            g.direction  = { 0, -1, 0 };
            g.spotOffset = 1.0f;  // to all sides
            g.shadowSlot = kNoShadowSlot;
            g.pad[0]     = 1.0f;
            if (strike)
            {
                const f32 high = strike->bolt ? (std::min)(strike->top * 0.5f, (std::max)(strike->distance * 0.6f, 15.0f)) : strike->top;  // the piece of it that is not far
                const DVec3 at = strike->foot + DVec3{ 0.0, high, 0.0 };
                const Vec3 way = (view.position - at).toFloat();
                const f32 distance = (std::max)(way.length(), 50.0f);
                g.position  = rel(at);
                g.range     = 2.2f * distance;
                g.direction = way * (1.0f / distance);
                g.pad[1]    = std::clamp(320.0f / distance, 0.02f, 2.0f);  // half the width of its shadow map (tangent): so many metres around the camera
                g.color     = weather.lightningColor * (strikePower * strikeLight * (strike->bolt ? 1.0f : 0.4f) * distance * distance);
            }
            lightLayout = lightLayout * 1099511628211ull + 0x5712u;
            lights.push_back(g);
        }
        // T9.7: with many lights ReSTIR traces the shadows, so the 64 local VSM slots stay empty.
        const bool manyLightsWanted = settings.manyLights && settings.meshletPipeline && !view.orthographic && settings.debugView == DebugView::Lit &&
                                      m_rt && m_rt->isSupported() && lights.size() >= settings.manyLightsThreshold && m_manyLights->ready();
        if (manyLightsWanted)
        {
            shadowKeys.clear();
            shadowLights.clear();
            shadowPositions.clear();
        }
        if (strike && strikeIndex != kInvalidIndex && wantLocalShadows)
        {
            shadowKeys.push_back(0x5712571257125712ull);
            shadowLights.push_back(strikeIndex);
            shadowPositions.push_back(strike->foot + DVec3{ 0.0, strike->top, 0.0 });
        }
        u32 localShadowViewSrv = kInvalidIndex;
        u64 localResetMask = 0;
        if (isPrimary)
        {
            // Stable slots (assignShadowSlots) + per-slot views, read by the VSM page passes (Vsm.hlsl).
            std::vector<u32> slots(shadowKeys.size());
            m_stats.vsmLocalLights = assignShadowSlots(m_localShadowOwner, shadowKeys, slots);
            std::array<GpuLocalShadowView, kMaxLocalShadows> views{};  // faces = 0: slot unused
            std::array<DVec3, kMaxLocalShadows> positions{};
            for (size_t i = 0; i < slots.size(); ++i)
            {
                if (slots[i] == kNoShadowSlot) continue;
                GpuLight& g = lights[shadowLights[i]];
                g.shadowSlot = slots[i];
                GpuLocalShadowView& v = views[slots[i]];
                v.position = g.position;
                positions[slots[i]] = shadowPositions[i];
                v.range    = g.range;
                v.forward  = g.direction;
                const Vec3 helper = std::abs(g.direction.y) < 0.99f ? Vec3{ 0, 1, 0 } : Vec3{ 1, 0, 0 };
                v.up = (helper - g.direction * Vec3::dot(g.direction, helper)).normalized();
                if (g.pad[0] == 1.0f && shadowLights[i] == strikeIndex)
                {
                    v.tanHalfFov = g.pad[1];
                    v.faces = 1;
                }
                else if (g.type == static_cast<u32>(LightType::Spot))
                {
                    const f32 cosOuter = std::clamp(-g.spotOffset / g.spotScale, 0.02f, 1.0f);  // outer cone <= ~89 degrees
                    v.tanHalfFov = std::sqrt(1.0f - cosOuter * cosOuter) / cosOuter;
                    v.faces = 1;
                }
                else
                {
                    v.tanHalfFov = 1.0f;
                    v.faces = 6;
                }
            }
            if (m_stats.vsmLocalLights > 0) localShadowViewSrv = m_device.uploadFrameStructured(views.data(), kMaxLocalShadows);
            // A slot whose view changed (light moved / turned / resized, or slot handed to another light)
            // re-renders all its mapped pages: the page -> view mapping is derived from this frame's view.
            // T10.1: compared with the absolute position, so a render-origin move doesn't re-render them.
            static_assert(sizeof(views) == sizeof(m_prevLocalViews));
            std::array<GpuLocalShadowView, kMaxLocalShadows> keyViews = views;
            for (auto& k : keyViews) k.position = {};
            for (u32 s = 0; s < kMaxLocalShadows; ++s)
                if (views[s].faces != 0 && (std::memcmp(&keyViews[s], m_prevLocalViews.data() + s * sizeof(GpuLocalShadowView), sizeof(GpuLocalShadowView)) != 0 ||
                                            positions[s] != m_prevLocalPositions[s]))
                    localResetMask |= u64{ 1 } << s;
            std::memcpy(m_prevLocalViews.data(), keyViews.data(), sizeof(keyViews));
            for (u32 s = 0; s < kMaxLocalShadows; ++s) m_prevLocalPositions[s] = positions[s];
        }

        // ---- time of day (T7.1): astronomical sun (declination + hour angle), +x east, +z north ----
        if (isPrimary) m_stats.timeOfDayHours = -1.0f;
        const bool timeOfDayActive = hasSun && settings.timeOfDay && (env.timeOfDayEnabled || settings.timeOverride >= 0.0f);
        Vec3 moonDir{ 0, 1, 0 }, moonColor{ 0, 0, 0 };
        const bool night = timeOfDayActive && settings.nightLight;  // T20.2
        Vec3 trueSun = sunDir, moonDisk{ 0, 0, 0 }, nightSky{ 0, 0, 0 };
        f32 directFade = 1.0f;                                      // of the main light on the ground; the sky goes on after sunset
        bool moonIsMain = false;
        f32 moonLit = 0.0f;
        if (timeOfDayActive)
        {
            const f32 clock = scene.playTime() > 0.0 ? static_cast<f32>(scene.playTime()) : m_animTime;
            const f32 start = settings.timeOverride >= 0.0f ? settings.timeOverride : env.timeOfDay;
            const f32 hoursPerSecond = 24.0f / ((std::max)(env.dayLengthMinutes, 0.1f) * 60.0f) * settings.daySpeed;
            const f32 hours = std::fmod(std::fmod(start + clock * hoursPerSecond, 24.0f) + 24.0f, 24.0f);
            const f32 decl = -23.44f * kDegToRad * std::cos(2.0f * 3.14159265f * (env.dayOfYear + 10.0f) / 365.0f);
            const f32 hourAngle = (hours - 12.0f) * 15.0f * kDegToRad;
            const f32 lat = std::clamp(env.latitude, -90.0f, 90.0f) * kDegToRad;
            const f32 up = std::sin(lat) * std::sin(decl) + std::cos(lat) * std::cos(decl) * std::cos(hourAngle);
            sunDir = Vec3(-std::cos(decl) * std::sin(hourAngle),
                          up,
                          std::cos(lat) * std::sin(decl) - std::sin(lat) * std::cos(decl) * std::cos(hourAngle)).normalized();
            // Moon on the ecliptic: elongation from the synodic month, lags the sun's hour angle by it
            const f32 elong = 2.0f * 3.14159265f * std::fmod(env.dayOfYear / 29.53f + 0.5f, 1.0f);
            const f32 mDecl = -23.44f * kDegToRad * std::cos(2.0f * 3.14159265f * (env.dayOfYear + 10.0f) / 365.0f + elong);
            const f32 mHa = hourAngle - elong;
            const f32 mUp = std::sin(lat) * std::sin(mDecl) + std::cos(lat) * std::cos(mDecl) * std::cos(mHa);
            moonDir = Vec3(-std::cos(mDecl) * std::sin(mHa), mUp,
                           std::cos(lat) * std::sin(mDecl) - std::sin(lat) * std::cos(mDecl) * std::cos(mHa)).normalized();
            moonLit = 0.5f * (1.0f - std::cos(elong));
            const f32 mFade = std::clamp((mUp + 0.02f) / 0.07f, 0.0f, 1.0f);
            // art-directed, not physical (~1/400000 of the sun): auto exposure has a min luminance floor
            moonColor = sunColor * Vec3(0.55f, 0.65f, 1.0f) * (0.004f * moonLit * mFade * mFade * (3.0f - 2.0f * mFade));
            const f32 fade = std::clamp((up + 0.02f) / 0.07f, 0.0f, 1.0f);
            trueSun  = sunDir;
            moonDisk = moonColor * (40.0f / (std::max)(moonLit, 1e-3f));
            if (night)
            {
                // The sky keeps the whole sun and sees by itself that it is behind the horizon. When that is over, the moon takes
                // the place of the sun everywhere: shadows, fog, rays, indirect light. Then both give nothing yet, so nothing jumps.
                constexpr f32 kMoonTakesOver = -0.15f, kNight = -0.22f;  // sine of 9 and 13 degrees below the horizon
                const auto ramp = [](f32 x) { x = std::clamp(x, 0.0f, 1.0f); return x * x * (3.0f - 2.0f * x); };
                const Vec3 sun = sunColor;
                nightSky   = sun * Vec3(0.45f, 0.62f, 1.0f) * (3e-4f * env.nightSkyGlow * ramp(up / -0.07f));
                moonDisk   = sun * Vec3(0.92f, 0.95f, 1.0f) * 0.02f;
                moonColor  = { 0, 0, 0 };
                directFade = ramp((up + 0.02f) / 0.07f);
                sunColor   = sun * ramp((up - kMoonTakesOver) / 0.06f);  // the last of the afterglow goes before that
                moonIsMain = up < kMoonTakesOver;
                if (moonIsMain)
                {
                    sunDir     = moonDir;
                    sunColor   = sun * Vec3(0.62f, 0.76f, 1.0f) * (0.012f * moonLit * env.moonBrightness * ramp((up - kMoonTakesOver) / (kNight - kMoonTakesOver)));
                    directFade = ramp((mUp + 0.02f) / 0.07f);
                }
            }
            else sunColor = sunColor * (fade * fade * (3.0f - 2.0f * fade));
            if (isPrimary) m_stats.timeOfDayHours = hours;
        }
        // ---- weather system (T7.7): blends cloud, fog, sun, wind, wetness and rain onto local env copy ----
        if (weather.active) detail::WeatherSystem::applyToEnvironment(weather, env, sunColor);
        if (looks) vp.looks.apply(env, lookSun, true);
        if (isPrimary)  // T26.3
        {
            const f32 heading = env.cloudWindHeading * kDegToRad, speed = std::clamp(env.cloudWindSpeed, 0.0f, 36.0f);
            if (settings.sharedAir) m_air->beginFrame(scene, Vec3{ std::cos(heading) * speed, 0.0f, std::sin(heading) * speed }, view.position, renderOrigin, view.deltaTime, view.cameraCut);
            else m_air->off(scene);
            m_stats.airPushes = m_air->pushes();
            m_stats.airBodies = m_air->bodies();
        }
        if (isPrimary)
        {
            m_stats.weatherActive       = weather.active;
            m_stats.weatherStateValue   = weather.stateValue;
            m_stats.weatherWetness      = weather.wetness;
            m_stats.weatherRain         = weather.rainIntensity;
            m_stats.weatherFlakes       = 0;
            m_stats.weatherStrikes      = static_cast<u32>(weatherNow.strikes.size());
            m_stats.weatherSnow         = weather.snowCover;
            m_stats.weatherDust         = weather.dustCover;
            m_stats.rainDropCount       = 0;
            m_stats.rainOcclusionActive = false;
        }
        // ---- decals (T8.4): sorted by sortOrder, then entity, so cluster lists keep the order ----
        struct DecalSrc { i32 order; u32 entity; GpuDecal g; };
        std::vector<DecalSrc> decalSrc;
        if (settings.decals && !view.orthographic)
        {
            reg.each<DecalComponent, TransformComponent>([&](ecs::EntityId e, DecalComponent& dc, TransformComponent& t) {
                if (!dc.enabled || decalSrc.size() >= kMaxDecals) return;
                const Mat4 W = relWorld(t);
                const auto& M = W.m;
                const Mat4 inv = W.inverse();
                DecalSrc d{ dc.sortOrder, e.index, {} };
                const Vec3 half = Vec3(Vec3(M._11, M._12, M._13).length(), Vec3(M._21, M._22, M._23).length(), Vec3(M._31, M._32, M._33).length()) * 0.5f;
                d.g.sphere = Vec4(W.getTranslation(), half.length());
                packRows(inv, d.g.toLocal);
                d.g.color    = Vec4(dc.baseColor, std::clamp(dc.opacity, 0.0f, 1.0f));
                d.g.emissive = Vec4(dc.emissiveColor * dc.emissiveIntensity, std::clamp(dc.roughness, 0.03f, 1.0f));
                const u32 flags = (dc.blendMode == DecalBlendMode::Multiply ? 1u : 0u) | (dc.affectDynamic ? 2u : 0u) |
                                  (settings.terrainVt && m_terrain->vt() && m_terrain->vt()->holdsDecal(e.index) ? 4u : 0u) |  // T11.2: already in the ground's pages
                                  (settings.combatVfx && dc.pattern == DecalPattern::RadialCracks ? 8u : 0u);  // T16.3: scorch + cooling glowing radial cracks
                d.g.params = Vec4(dc.normalStrength, std::cos(std::clamp(dc.maxAngleDegrees, 0.0f, 89.0f) * kDegToRad), dc.edgeFade, std::bit_cast<f32>(flags));
                decalSrc.push_back(d);
            });
            std::sort(decalSrc.begin(), decalSrc.end(), [](const DecalSrc& a, const DecalSrc& b) { return a.order != b.order ? a.order < b.order : a.entity < b.entity; });
        }
        std::vector<GpuDecal> decals;
        decals.reserve(decalSrc.size());
        for (const DecalSrc& d : decalSrc) decals.push_back(d.g);
        if (isPrimary) m_stats.decals = static_cast<u32>(decals.size());

        if (isPrimary)
        {
            m_stats.hasSun      = hasSun;
            m_stats.localLights = static_cast<u32>(lights.size());
            m_stats.areaLights  = static_cast<u32>(areaLightIndex.size());
        }

        lap.next("Render: asset tables");
        // ---- per-frame asset tables (cached once per frame across all viewports) ------
        const auto& tables = m_cachedTables;
        const bool useMeshlets = settings.meshletPipeline && m_visibility.isValid() && tables.meshletSrv != kInvalidIndex &&
                                 m_device.pipelines().get(m_visibility) != nullptr && m_device.pipelines().canUse(m_resolve[0]) && m_device.pipelines().canUse(m_resolve[1]);  // T16.6: canUse, or a first start waits 30 s for shaders nobody draws with
        // Virtual shadow maps need the meshlet pipeline and primary perspective viewport;
        // secondary/orthographic viewports fall back cleanly to cascaded shadows.
        auto ready = [this](PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
        const bool vsmActive = isPrimary && !view.orthographic && settings.shadowTechnique == ShadowTechnique::Virtual && useMeshlets &&
                               settings.shadows && ((hasSun && sunShadows) || localShadowViewSrv != kInvalidIndex) &&  // T9.9: local lights keep their shadows without a sun
                               ready(m_vsmResetPso) && ready(m_vsmMark) && ready(m_vsmMarkLocal) && ready(m_vsmFree) && ready(m_vsmInvalidate) && ready(m_vsmAlloc) &&
                               ready(m_vsmFinalize) && ready(m_vsmCull) && ready(m_vsmClear) && ready(m_vsmRender) && ready(m_clearBuffer);

        lap.next("Render: terrain view");
        // ---- instances (with last frame's transform for motion vectors + GPU skinning) ------
        struct SkinJob
        {
            u32 srcVertexOffset{ 0 };
            u32 dstVertexOffset{ 0 };
            u32 skinOffset{ 0 };
            u32 vertexCount{ 0 };
            u32 bonePaletteSrv{ kInvalidIndex };
            u32 firstMeshlet{ 0 }, meshletCount{ 0 };
            u32 skinCount{ 0 }, freshFrom{ 0 };  // T13.7
            u32 morphSrv{ kInvalidIndex }, morphWeightSrv{ kInvalidIndex };
            u32 coatSrv{ kInvalidIndex };  // T13.8
            f32 coatLift{ 0.0f };
        };
        u32 furCoats = 0;
        std::vector<SkinJob> skinJobs;
        std::pair<u64, u32> lastPalette{ 0, kInvalidIndex };  // T26.12
        usize lastPaletteSize = 0;
        std::vector<f32> morphWeights;
        std::vector<GpuInstance>& instances = m_scratch->instances;  // T15.1: kept, so that no frame touches fresh memory
        bool usesGraphMaterial = false;  // any instance in this view shaded by a MaterialGraph?
        bool usesSssMaterial   = false;  // any instance in this view shaded with Subsurface?
        std::vector<RtInstanceDesc>& rtInstances = m_scratch->rtInstances;
        rtInstances.clear();
        const bool rtUsed = m_rt && m_rt->isSupported() && (settings.ddgi || settings.rtReflections || (settings.shortRangeGi && settings.shortRangeGiRays) || manyLightsWanted);
        const bool wantRt = isPrimary && rtUsed;
        const bool rtOriginChanged = isPrimary && m_prevRtOriginValid && (renderOrigin != m_prevRtOrigin);
        const bool gatherEmissive = manyLightsWanted && useMeshlets && settings.emissiveLights;
        std::vector<GpuLight> emissiveTriangles;
        bool areaSources = false;  // T9.9: some emissive mesh shows an area light
        if (wantRt) rtInstances.reserve((std::min<usize>)(reg.entityCount(), kMaxRtInstances));
        // LOD selection: projected geometric error (pixels at output resolution).
        const f32 focalPx = view.orthographic
            ? static_cast<f32>((std::max)(view.height, 1u)) / (std::max)(view.orthoHeight, 0.1f)
            : static_cast<f32>((std::max)(view.height, 1u)) * 0.5f / std::tan(view.fovY * 0.5f);
        const f32 lodThreshold = (std::max)(settings.lodErrorPixels, 0.05f);
        std::vector<Vec4> movedCasters;  // old + new bounds of shadow casters that moved (VSM invalidation); w < 0: static casters changed (T9.10)
        bool movedOverflow = false;      // more changes than fit: rebuild every page
        const bool softChanges = settings.shadowTurnSpread && !settings.deterministic;  // T16.8: tiles that arrive refresh their shadow pages in turns
        const auto casterChanged = [&](Vec4 sphere, bool staticLayer) {
            if (movedCasters.size() >= 8192) { movedOverflow = true; return; }
            if (staticLayer) sphere.w = -(std::max)(sphere.w, 1e-4f);
            movedCasters.push_back(sphere);
        };
        if (isPrimary) ++m_casterFrame;
        // T11.1: tiles of the large terrain around the cameras. A tile's arrival changes the shadow pages of the clipmap
        // levels that use its level (Terrain.hlsl); the highest one travels in the sphere's w (VsmInvalidateCS).
        const f32 terrainFocalPx = focalPx * (settings.taa && !view.orthographic ? std::clamp(settings.renderScale, 0.5f, 1.0f) : 1.0f);
        const DVec3 groundEye = view.groundFromNear ? view.position + DVec3(view.forward * view.clear) : view.position;  // T26.15
        if (isPrimary)
        {
            m_terrain->update(scene, groundEye, terrainFocalPx, settings.largeTerrain && m_terrain->ready(useMeshlets), settings.deterministic, settings.terrainHoles,
                [&](const DVec3& centre, f32 radius, u32 level) {
                    if (!m_terrain->castShadows()) return;
                    const Vec3 c = (m_terrain->corner() - renderOrigin + centre).toFloat();
                    casterChanged(Vec4(c, std::ceil(radius) + 65536.0f * static_cast<f32>(level + 7) + (softChanges ? kVsmSoftChange : 0.0f)), true);
                });
            // T15.5: the cache takes 160 KiB per page and starts over with a new size, so it changes in steps of 256 pages.
            const bool vtOn = settings.largeTerrain && settings.terrainVt && m_terrain->ready(useMeshlets) && m_terrain->store() != nullptr;
            constexpr u64 kVtPageBytes = 160ull << 10;
            const u32 vtMost = std::clamp(settings.terrainVtPages, 256u, 2048u), vtLeast = (std::min)(vtMost, 512u);
            m_device.vram().report(m_terrainVram, vtOn ? m_vtPages * kVtPageBytes : 0, vtOn ? vtLeast * kVtPageBytes : 0, vtOn ? vtMost * kVtPageBytes : 0, vtOn ? vtMost * kVtPageBytes : 0);
            const u64 vtShare = m_device.vram().limit(m_terrainVram) / kVtPageBytes;
            m_vtPages = vtShare >= vtMost ? vtMost : (std::max)(vtLeast, static_cast<u32>(vtShare) / 256u * 256u);
            if (m_terrain->vt()) m_terrain->vt()->textured = settings.groundTextures;
            m_terrain->updateVt(scene, view.position, view.deltaTime, settings.largeTerrain && settings.terrainVt && m_terrain->ready(useMeshlets), settings.deterministic, m_vtPages, settings.rivers, settings.terrainAntiTiling);
            m_stats.terrainVt = m_terrain->vt() ? m_terrain->vt()->stats() : TerrainVtStats{};
            m_biomes->update(scene, m_terrain->sharedStore(), m_terrain->corner(), view.position, settings.biomes && settings.largeTerrain, settings.deterministic,
                [&](const Vec3& centre, f32 radius) {
                    const bool layer = settings.shadowStaticCache && settings.shadowPlantLayer;
                    casterChanged(Vec4((m_terrain->corner() - renderOrigin).toFloat() + centre, std::ceil(radius) + (layer && softChanges ? kVsmSoftChange : 0.0f)), layer);
                });
            m_biomes->publishTrunks(scene, view.position);  // T16.2
            m_stats.biomes = m_biomes->stats();
        }
        // T10.6: objects with an impostor turn into it at a distance; `imp` collects this view's groups and records.
        const bool impostorsOn = useMeshlets && settings.impostors && !view.orthographic && m_impostors->ready() && ready(m_visibilityFade);
        detail::ImpostorFrame imp{};
        if (impostorsOn) imp = m_impostors->beginView(scene, renderOrigin, focalPx * (settings.taa ? std::clamp(settings.renderScale, 0.5f, 1.0f) : 1.0f));
        imp.cards = settings.impostorCards;
        const bool furOn = useMeshlets && settings.fur && !view.orthographic && m_fur->ready();  // T13.3
        const bool coatOn = useMeshlets && settings.fur && settings.furCoat && m_fur->ready();  // T13.8
        if (furOn || coatOn) m_fur->beginCoats();
        if (isPrimary)
        {
            // T13.7: there is a limit; those near the camera get strands. T13.8: they thin out towards the distance of the first one
            // without, over a coat that grows by as much. When two change places both wear nothing but the coat.
            m_furShares.clear();
            std::vector<std::pair<f32, ecs::EntityId>> found;
            if (furOn)
                reg.each<FurComponent, TransformComponent>([&](ecs::EntityId e, const FurComponent& f, const TransformComponent& t) {
                    if (f.enabled) found.emplace_back((rel(t.worldPosition) - camPos).length(), e);
                });
            const usize most = coatOn || settings.characterLod ? (std::min)(settings.furStrandCharacters, detail::FurSystem::kMaxFurs) : found.size();
            const usize keep = (std::min)(found.size(), most);
            f32 next = 1e9f;
            if (keep < found.size())
            {
                std::nth_element(found.begin(), found.begin() + static_cast<std::ptrdiff_t>(keep), found.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
                next = found[keep].first;
            }
            for (usize i = 0; i < keep; ++i)
            {
                const f32 share = coatOn ? std::clamp((next / (std::max)(found[i].first, 0.01f) - 1.0f) / 0.12f, 0.0f, 1.0f) : 1.0f;
                if (const f32 steps = std::round(share * 32.0f) / 32.0f; steps > 0.0f) m_furShares.emplace_back(found[i].second, steps);
            }
        }
        std::vector<detail::FurSystem::Source> furSources;
        const bool clothOn = settings.cloth && m_cloth->ready();  // T13.5
        if (isPrimary) m_cloth->evaluateLods(scene, view.position, view.deltaTime, settings.maxActiveCloths, clothOn);  // T23.2
        u32 visibilityBits = 0;     // running base of each instance's meshlet visibility bits
        // T10.3: meshes with a cluster hierarchy draw a cut of it (meshlet path, perspective views).
        const bool clusterLodOn = useMeshlets && settings.clusterLod && !view.orthographic && tables.dagGroupSrv != kInvalidIndex &&
                                  m_device.pipelines().get(m_clusterLodSelect) != nullptr && m_device.pipelines().get(m_clearBuffer) != nullptr;
        const f32 clusterTau = (std::max)(settings.clusterLodPixels, 0.05f) / (std::max)(focalPx, 1e-3f);  // allowed error per metre of distance
        // T16.8: plants count rendered pixels, not output ones: leaves are noise that the upscaler cannot sharpen.
        const f32 foliageTau = clusterTau * std::clamp(settings.foliageLodScale, 0.25f, 32.0f) / (settings.taa && !view.orthographic ? std::clamp(settings.renderScale, 0.5f, 1.0f) : 1.0f);
        u32 clusterInstances = 0;
        u64 clusterCutNeed = 0;
        u64 visibilityLayout = 0x9E3779B97F4A7C15ull;
        u64 biomeLayout = visibilityLayout, biomeCasters = visibilityLayout;  // T16.8: the biomes' part, and what of it changes shadow maps
        const usize translucentBegin = m_translucentDraws.size();  // this view's range (T8.3)
        lap.next("Render: instances");
        // T15.1: first what every object needs and nothing else depends on, on several threads: lookups, matrices, bounds of
        // the pose, last frame's place. The loop behind it goes through them in order and decides the rest.
        const std::span<const ecs::EntityId> candidates = reg.candidates<MeshRendererComponent, TransformComponent>();
        std::vector<InstancePrep>& preps = m_scratch->preps;
        if (preps.size() < candidates.size()) preps.resize(candidates.size());
        if (instances.size() < candidates.size()) instances.resize(candidates.size());
        if (const usize n = reg.candidates<SkinnedMeshComponent, MeshRendererComponent>().empty() ? 0 : candidates.size(); m_prepLimbs.size() < n) m_prepLimbs.resize(n);
        if (m_history.size() < reg.indexCapacity()) m_history.resize(reg.indexCapacity());
        const u32 historyFrame = isPrimary ? m_casterFrame - 1 : m_casterFrame;  // other views come after the primary one has written its own
        const content::MaterialAsset* const defaultMaterial = m_assets.material(m_assets.defaultMaterial);
        const auto prepare = [&](usize index) {
            InstancePrep& p = preps[index];
            p.mesh = nullptr;
            const ecs::EntityId e = candidates[index];
            p.mr = reg.tryGet<MeshRendererComponent>(e);
            p.t  = reg.tryGet<TransformComponent>(e);
            if (!p.mr || !p.t || !p.mr->visible || p.mr->hiddenHere) return;
            p.mesh = m_assets.mesh(p.mr->shown ? p.mr->shown : (p.mr->garmentBody ? p.mr->garmentBody : p.mr->mesh.id));  // T23.2 / T23.3
            if (!p.mesh) return;
            const content::MeshAsset* mesh = p.mesh;
            p.mat = m_assets.material(p.mr->materialShown ? p.mr->materialShown : p.mr->material.id);
            if (!p.mat) p.mat = defaultMaterial;

            const Mat4 W = relWorld(*p.t);
            const auto& M = W.m;
            const Mat4 inv = W.inverse();
            const auto& I = inv.m;
            GpuInstance& g = instances[index];
            g = {};
            packRows(W, g.world);
            g.normal[0] = { I._11, I._12, I._13, 0 };
            g.normal[1] = { I._21, I._22, I._23, 0 };
            g.normal[2] = { I._31, I._32, I._33, 0 };
            g.mesh      = mesh->tableIndex;
            g.material  = p.mat ? p.mat->tableIndex : 0;
            g.entityId  = e.index + 1;
            g.flags     = (p.mr->castShadows ? 1u : 0u) | ((overlay && overlay->selectedEntity == e.index + 1) ? 2u : 0u);
            if (mesh->windHierarchy) { g.normal[2].w = -0.65f; g.flags |= 4u | 8u | 4096u; }  // T11.5: a single tree sways too
            if (settings.translucency && p.mat && p.mat->translucent) g.flags |= 256u;  // bit8: translucent, Cull.hlsl drops it from the camera view (VB + forward)
            // bit9: dynamic (skinned or non-static rigid body), decals skip it unless affectDynamic (T8.4)
            const auto* sk = reg.tryGet<SkinnedMeshComponent>(e);
            p.from = 0;
            if (sk && sk->poseFrom != ecs::kNullEntity && !view.stage)  // T26.12
                if (const SkinnedMeshComponent& other = anim::poseShown(scene, *sk); &other != sk) { p.from = sk->poseFrom.pack(); sk = &other; }
            p.sk = sk;
            if (const auto* rb = reg.tryGet<RigidBodyComponent>(e); sk || (rb && rb->bodyType != RigidBodyType::Static)) g.flags |= 512u;
            const f32 scale = p.scale = (std::max)({ Vec3(M._11, M._12, M._13).length(), Vec3(M._21, M._22, M._23).length(), Vec3(M._31, M._32, M._33).length() });
            p.centre = W.transformPoint(mesh->sphere.xyz());
            g.sphere = Vec4(p.centre, mesh->sphere.w * scale);

            const PrevInstance& h = m_history[e.index];
            p.known      = !view.stage && h.generation == e.generation && h.frame == historyFrame;
            p.lod        = !view.stage && h.generation == e.generation && h.lodFrame == historyFrame ? static_cast<i32>(h.lod) : -1;
            p.worldMoved = p.known && (std::memcmp(&h.world.m, &p.t->world.m, sizeof(h.world.m)) != 0 || h.position != p.t->worldPosition);
            packRows(p.known && !view.cameraCut ? h.world.withTranslation(rel(h.position)) : W, g.prevWorld);

            p.limbCount = 0;
            p.poseHash  = 0;
            p.kept = false;
            p.slice = nullptr;
            if (sk && !mesh->jointBounds.empty() && !sk->skinMatrices.empty())
            {
                const bool wantLimbs = settings.characterLod && isPrimary && p.mr->castShadows &&
                                       (!view.orthographic && focalPx * g.sphere.w > 40.0f * (p.centre - camPos).length());  // T26.12: a small one covers a few shadow pages with or without them
                const SkinSlice* own = nullptr;  // T26.12: the same pose again: its bounds are known
                if (sk->poseRevision != 0)
                    if (const auto it = m_skinSlices.find(p.from ? p.from : e.pack()); it != m_skinSlices.end())
                    {
                        if (!p.from) p.slice = &it->second;
                        if (it->second.poseRevision == sk->poseRevision && it->second.ownMesh == mesh->id) own = &it->second;
                    }
                bool any = false;
                if (own && (own->ownLimbCount > 0 || !wantLimbs))
                {
                    p.kept     = true;
                    p.ball     = own->ownBall;
                    p.ownLimbs = own->ownLimbs;
                    p.poseHash = own->ownHash;
                    if (wantLimbs) p.limbCount = own->ownLimbCount;
                    any = p.ball.w > 0.0f;
                }
                else
                {
                    // Every vertex of the pose lies in the hull of its joints' spheres. Joints are stored from the root outwards, so neighbours in the list belong together.
                    static thread_local std::vector<Vec4> balls;
                    balls.clear();
                    for (const auto& [joint, s] : mesh->jointBounds)
                    {
                        if (joint >= sk->skinMatrices.size()) continue;
                        const auto& J = sk->skinMatrices[joint].m;
                        const f32 size2 = (std::max)({ Vec3(J._11, J._12, J._13).lengthSq(), Vec3(J._21, J._22, J._23).lengthSq(), Vec3(J._31, J._32, J._33).lengthSq() });
                        balls.push_back(Vec4(sk->skinMatrices[joint].transformPoint(s.xyz()), s.w * std::sqrt(size2)));
                    }
                    const auto around = [](std::span<const Vec4> of) {
                        Vec3 lo{ 1e9f, 1e9f, 1e9f }, hi = -lo;
                        for (const Vec4& q : of)
                        {
                            lo = { (std::min)(lo.x, q.x - q.w), (std::min)(lo.y, q.y - q.w), (std::min)(lo.z, q.z - q.w) };
                            hi = { (std::max)(hi.x, q.x + q.w), (std::max)(hi.y, q.y + q.w), (std::max)(hi.z, q.z + q.w) };
                        }
                        const Vec3 mid = (lo + hi) * 0.5f;
                        f32 radius = 0.0f;
                        for (const Vec4& q : of) radius = (std::max)(radius, (q.xyz() - mid).length() + q.w);
                        return Vec4(mid, radius);
                    };
                    any = !balls.empty();
                    p.ball = any ? around(balls) : Vec4{};
                    if (wantLimbs && any)  // T13.7: the same by limb
                    {
                        const usize n = mesh->jointBounds.size(), group = (n + p.ownLimbs.size() - 1) / p.ownLimbs.size();
                        for (usize first = 0; first < balls.size(); first += group)
                            p.ownLimbs[p.limbCount++] = around(std::span<const Vec4>(balls).subspan(first, (std::min)(group, balls.size() - first)));
                    }
                }
                if (any) g.sphere = Vec4(W.transformPoint(p.ball.xyz()), p.ball.w * scale);
                for (u32 i = 0; i < p.limbCount; ++i) m_prepLimbs[index][i] = Vec4(W.transformPoint(p.ownLimbs[i].xyz()), p.ownLimbs[i].w * scale);
            }
            if (isPrimary && sk && mesh->skinned && !sk->skinMatrices.empty() && !p.kept)
            {
                // FNV-1a over the palette: a frozen pose keeps its VSM pages cached.
                p.poseHash = 1469598103934665603ull;
                const std::span<const Mat4> palette = sk->poseRevision & SkinnedMeshComponent::kOnlyPose ? std::span<const Mat4>{} : std::span<const Mat4>(sk->skinMatrices);
                if (palette.empty()) p.poseHash = hashCombine(p.poseHash, sk->poseRevision);  // T26.12: that says it already
                for (usize i = 0; i < palette.size_bytes(); i += sizeof(u64))
                {
                    u64 word;
                    std::memcpy(&word, reinterpret_cast<const u8*>(palette.data()) + i, sizeof(word));
                    p.poseHash = (p.poseHash ^ word) * 1099511628211ull;
                    p.poseHash ^= p.poseHash >> 32;
                }
            }
        };
        runParallel(candidates.size(), usize{ 64 }, [&](usize begin, usize end) { for (usize i = begin; i < end; ++i) prepare(i); });

        u32 drawnObjects = 0;
        for (usize index = 0; index < candidates.size(); ++index)
        {
            InstancePrep& p = preps[index];
            if (!p.mesh) continue;
            const ecs::EntityId e = candidates[index];
            const content::MeshAsset* const mesh    = p.mesh;
            const content::MaterialAsset* const mat = p.mat;
            const MeshRendererComponent& mr         = *p.mr;
            const TransformComponent& t             = *p.t;
            const SkinnedMeshComponent* const sk    = p.sk;
            const u32 instIdx = drawnObjects++;    // those that draw move up over those that don't
            if (instIdx != index) instances[instIdx] = instances[index];
            GpuInstance& g = instances[instIdx];
            const Mat4 W   = relWorld(t);
            const Vec3 c   = p.centre;
            const f32 scale = p.scale;
            if (mat && mat->materialGraph.isValid()) usesGraphMaterial = true;
            if (mat && mat->shadingModel == content::ShadingModel::Subsurface && mat->subsurfaceRadius > 1e-4f) usesSssMaterial = true;
            if (isPrimary && (g.flags & 256u) != 0u) ++m_stats.translucentInstances;
            const u32 limbCount = p.limbCount;
            const std::span<Vec4> limbs = limbCount ? std::span<Vec4>(m_prepLimbs[index].data(), limbCount) : std::span<Vec4>();
            PrevInstance& history = m_history[e.index];
            // T13.8: strands, a coat or some of both.
            const FurComponent* fur = (furOn || coatOn) && (g.flags & 256u) == 0u ? reg.tryGet<FurComponent>(e) : nullptr;
            if (fur && !fur->enabled) fur = nullptr;
            f32 strandShare = 0.0f, coatLift = 0.0f;
            detail::FurSystem::Coat coat{};
            if (fur)
            {
                for (const auto& [who, share] : m_furShares) if (who == e) strandShare = share;
                if (coatOn) coat = m_fur->coat(*fur, *mesh, settings.deterministic);
                if (coat.srv != kInvalidIndex) coatLift = 1.0f - strandShare;
                const f32 higher = coatLift * coat.longest * 0.35f * scale;
                g.sphere.w += higher;
                for (Vec4& l : limbs) l.w += higher;
            }
            const auto* cloth = clothOn ? reg.tryGet<ClothComponent>(e) : nullptr;
            const f32 clothBlend = cloth && cloth->enabled && (!cloth->painting || cloth->livePreview) ? m_cloth->blendFor(e.pack()) : 0.0f;
            const f32 clothReach = clothBlend > 0.0f && (g.flags & 256u) == 0u ? m_cloth->reach(*cloth, *mesh) : 0.0f;
            if (clothReach > 0.0f)
            {
                g.sphere.w += clothReach * scale;
                for (Vec4& l : limbs) l.w += clothReach * scale;
                g.flags    |= 512u;
            }
            g.normal[0].w = std::bit_cast<f32>(visibilityBits);
            visibilityBits += mesh->maxMeshletCount;
            const u64 key = e.pack();
            bool poseMoved = false, raysMoved = false, lodChanged = false;
            u32 skinnedOffset = kInvalidIndex;
            const bool posed = sk && mesh->skinned && !sk->skinMatrices.empty() && tables.skinWeightSrv != kInvalidIndex;
            if (isPrimary && clothOn && posed && clothReach <= 0.0f) m_cloth->add(detail::ClothSystem::Body{ sk, mesh, W, key });
            // T13.6: weights of the mesh's morph targets, if any of them is up.
            const bool morphed = settings.morphs && !mesh->morphs.empty() && world::morphWeights(*mesh, reg.tryGet<MorphComponent>(e), sk, morphWeights);
            if (morphed) g.sphere.w += mesh->morphReach * scale;
            if (morphed) for (Vec4& l : limbs) l.w += mesh->morphReach * scale;
            const bool morphs = !view.stage && (morphed || (!mesh->morphs.empty() && m_skinSlices.contains(key)));  // once moved it keeps its slot
            u32 lod = 0;
            i32 lodToKeep = -1;
            const auto pickLod = [&] {
                const f32 dist = view.orthographic ? 1.0f : (std::max)((c - camPos).length() - g.sphere.w, 0.01f);
                const f32 pxPerUnit = focalPx * scale / dist * (sk ? sk->lodNearer : 1.0f);  // T26.12
                u32 fine = 0, coarse = 0;  // LOD at the threshold, and at 75 % of it (hysteresis band)
                for (u32 l = 1; l < mesh->lods.size(); ++l)
                {
                    const f32 px = mesh->lods[l].error * pxPerUnit;
                    if (px <= lodThreshold) fine = l;
                    if (px <= lodThreshold * 0.75f) coarse = l;
                }
                lod = coarse;
                if (p.lod >= static_cast<i32>(coarse) && p.lod <= static_cast<i32>(fine)) lod = static_cast<u32>(p.lod);
                if (isPrimary && p.lod >= 0) lodChanged = p.lod != static_cast<i32>(lod);  // shadow pages were rendered with the old LOD
                lodToKeep = static_cast<i32>(lod);
            };
            // T13.7: a posed mesh has levels too. Only the vertices of the level in the main view get a pose, so other views follow it.
            const bool skinLod = settings.characterLod && settings.meshLod && posed && clothReach <= 0.0f && mesh->lods.size() > 1 && (g.flags & 256u) == 0u;
            const bool furry = strandShare > 0.0f;
            if (p.from)
            {
                // T26.12: with the vertices of somebody else, in their level
                SkinSlice& own = m_skinSlices[key];
                own.lastFrame   = frameIdx;
                own.paletteHash = own.writtenHash = 0;
                const u32 of = static_cast<u32>(p.from & 0xFFFFFFFFu);
                if (const auto it = m_skinSlices.find(p.from); posed && it != m_skinSlices.end() && it->second.alloc.isValid() && it->second.lastFrame + 1 >= frameIdx && of < m_history.size())
                {
                    const SkinSlice& theirs = it->second;
                    if (skinLod && m_history[of].lod < mesh->lods.size()) lod = m_history[of].lod;
                    lodChanged      = isPrimary && p.lod >= 0 && p.lod != static_cast<i32>(lod);
                    lodToKeep       = static_cast<i32>(lod);
                    skinnedOffset   = theirs.alloc.offset;
                    g.normal[1].w   = std::bit_cast<f32>(static_cast<i32>(skinnedOffset) - static_cast<i32>(mesh->firstVertex));
                    g.normal[2].w   = std::bit_cast<f32>(theirs.capacity);
                    g.flags        |= 8u;
                    if (skinLod) g.flags |= mesh->rayLod << 16;
                    poseMoved       = theirs.poseFrame + 1 >= m_casterFrame;
                    ++m_stats.standingSkins;
                }
            }
            else if (skinLod && isPrimary) pickLod();
            else if (skinLod && p.lod >= 0 && p.lod < static_cast<i32>(mesh->lods.size())) lod = static_cast<u32>(p.lod);
            if (view.stage && mr.posedAs != 0)  // T26.9: the vertices that the game's own view gave a pose this frame
            {
                const u32 of = static_cast<u32>(mr.posedAs & 0xFFFFFFFFu);
                if (const auto it = m_skinSlices.find(mr.posedAs); it != m_skinSlices.end() && it->second.alloc.isValid() && it->second.lastFrame == frameIdx)
                {
                    if (of < m_history.size() && m_history[of].lodFrame == m_casterFrame && m_history[of].lod < mesh->lods.size()) lod = m_history[of].lod;
                    skinnedOffset = it->second.alloc.offset;
                    g.normal[1].w = std::bit_cast<f32>(static_cast<i32>(skinnedOffset) - static_cast<i32>(mesh->firstVertex));
                    g.normal[2].w = std::bit_cast<f32>(it->second.capacity);
                    g.flags      |= 8u;
                    g.sphere.w   *= 1.6f;  // arms and weapons reach further than in the pose it was made in
                }
            }
            if (!view.stage && !p.from && (posed || clothReach > 0.0f || morphs || coatLift > 0.0f))  // T13.5: cloth without bones also gets vertices of its own
            {
                SkinSlice& slice = p.slice ? *p.slice : m_skinSlices[key];
                const u32 skinCount = skinLod && !furry ? (std::max)(mesh->lods[lod].vertexCount, mesh->lods[mesh->rayLod].vertexCount) : mesh->vertexCount;  // fur has its roots anywhere
                // Room for the vertices, for last frame's positions and for the bounds of the pose (Skinning.hlsl). A little too much is kept.
                if (!slice.alloc.isValid() || (isPrimary && (skinCount > slice.capacity || slice.capacity / 3 > skinCount)))
                {
                    u32 meshlets = 0;
                    for (const content::MeshLod& l : mesh->lods) if (l.vertexCount <= skinCount) meshlets = (std::max)(meshlets, l.meshletCount);
                    const u32 slots = skinCount + (skinCount + 3) / 4 + meshlets;
                    slice.capacity = skinCount;
                    if (slice.alloc.isValid()) m_assets.freeDynamicVertices(slice.alloc);
                    slice.alloc       = m_assets.allocateDynamicVertices(slots);
                    slice.vertexCount = slots;
                    slice.paletteHash = 0;
                    slice.writtenHash = 0;
                    slice.skinned     = 0;
                    slice.limbCount   = 0;
                    slice.clothFrame  = 0;
                }
                if (slice.alloc.isValid())
                {
                    slice.lastFrame = frameIdx;
                    skinnedOffset   = slice.alloc.offset;
                    const i32 delta = static_cast<i32>(skinnedOffset) - static_cast<i32>(mesh->firstVertex);
                    g.normal[1].w   = std::bit_cast<f32>(delta);
                    g.normal[2].w   = std::bit_cast<f32>(slice.capacity);  // SkinCapacity
                    g.flags        |= 8u;  // skinned: skip meshlet normal-cone cull
                    if (skinLod) g.flags |= mesh->rayLod << 16;  // RayMesh
                    if (coat.srv != kInvalidIndex)
                    {
                        const f32 shown = furOn ? coatLift : 1.0f;  // no strands in orthographic views
                        const bool scatters = mat && mat->shadingModel == content::ShadingModel::Subsurface;
                        const u32 number = m_fur->addCoat({ fur, mesh, g.material, g.entityId, shown });
                        g.flags |= number << 20;  // CoatOf
                        if (number && shown > 0.0f && !scatters)
                            if (const auto* hair = m_assets.material(m_assets.furMaterial)) g.material = hair->tableIndex;  // else the resolve knows no hair
                        if (isPrimary && coatLift > 0.0f) ++furCoats;
                    }
                    if (isPrimary)
                    {
                        u64 h = posed ? p.poseHash : 1469598103934665603ull;
                        if (morphed)
                            for (const f32 w : morphWeights) h = (h ^ std::bit_cast<u32>(w)) * 1099511628211ull;
                        if (coatLift > 0.0f) h = (h ^ std::bit_cast<u32>(coatLift * fur->length)) * 1099511628211ull;
                        // T26.12: a pose is written twice, so that last frame's places are its own, or once when it stays for some frames. Then its vertices stand.
                        const u64 holds = hashCombine(hashCombine(hashCombine(h, (u64{ lod } << 32) | skinCount), mesh->id ^ mesh->revision), (u64{ m_assets.vertexBuffer().index } << 32) | m_assets.vertexBuffer().generation);
                        const bool simple = settings.characterLod && posed && !morphed && clothReach <= 0.0f && coat.srv == kInvalidIndex && !furry;
                        if (simple && slice.writtenHash == holds && slice.still) ++m_stats.standingSkins;
                        else
                        {
                            const Mat4 unmoved{ Mat4::identity() };
                            const std::span<const Mat4> palette = posed ? std::span<const Mat4>(sk->skinMatrices) : std::span<const Mat4>(&unmoved, 1);
                            // The parts of a character have one pose
                            const u32 palSrv = posed && p.poseHash == lastPalette.first && palette.size() == lastPaletteSize ? lastPalette.second : m_device.uploadFrameStructured(palette.data(), static_cast<u32>(palette.size()));
                            if (posed) { lastPalette = { p.poseHash, palSrv }; lastPaletteSize = palette.size(); }
                            const bool stays = simple && sk->poseStays;
                            skinJobs.push_back({ mesh->firstVertex, skinnedOffset, posed ? mesh->firstSkin : kInvalidIndex, slice.capacity, palSrv, mesh->lods[lod].firstMeshlet, mesh->lods[lod].meshletCount, skinCount, slice.paletteHash == 0 || view.cameraCut || stays ? 0u : slice.skinned,
                                                 morphed ? m_device.get(mesh->morphBuffer).srv : kInvalidIndex,
                                                 morphed ? m_device.uploadFrameStructured(morphWeights.data(), static_cast<u32>(morphWeights.size())) : kInvalidIndex,
                                                 coatLift > 0.0f ? coat.srv : kInvalidIndex, coatLift * (fur ? fur->length : 1.0f) });
                            slice.still       = stays || slice.writtenHash == holds;
                            slice.writtenHash = simple ? holds : 0ull;
                        }
                        if (posed && !p.kept)
                        {
                            slice.poseRevision = sk->poseRevision;
                            slice.ownMesh      = mesh->id;
                            slice.ownHash      = p.poseHash;
                            slice.ownBall      = p.ball;
                            slice.ownLimbs     = p.ownLimbs;
                            slice.ownLimbCount = p.limbCount;
                        }
                        h |= 1ull;  // never 0, so a fresh slice always counts as moved
                        poseMoved = h != slice.paletteHash || clothReach > 0.0f;
                        slice.raysOwed |= poseMoved;
                        if (slice.raysOwed && (!simple || sk->raysEvery <= 1 || (m_casterFrame + static_cast<u32>(key)) % sk->raysEvery == 0)) { raysMoved = true; slice.raysOwed = false; }
                        if (poseMoved) slice.poseFrame = m_casterFrame;
                        slice.paletteHash = h;
                        slice.skinned     = skinCount;
                        if (clothReach > 0.0f) m_cloth->add(detail::ClothSystem::Source{ cloth, mesh, W, key, world::characterOf(scene, e).pack(), skinnedOffset, clothBlend });
                    }
                }
            }

            const bool dagMesh = clusterLodOn && mesh->dagGroupCount > 0 && skinnedOffset == kInvalidIndex;
            if (dagMesh)
            {
                // T10.3: the shadow cut allows 2^e m of error, e from the camera's footprint at the instance.
                // Whole steps (with hysteresis) keep it fixed while the camera moves, so cached shadow pages stay valid.
                const f32 dist = (std::max)((c - camPos).length() - g.sphere.w, 1e-3f);
                const f32 footprint = dist * (g.flags & 4u ? foliageTau : clusterTau);
                i32 shadowExp = std::clamp(static_cast<i32>(std::floor(std::log2(2.0f * footprint))), -60, 60);  // 1x..2x the camera error at the nearest point
                if (p.lod >= 68 && p.lod <= 188)
                {
                    const i32 pe = p.lod - 128;
                    if (2.0f * footprint >= std::exp2(static_cast<f32>(pe)) * 0.75f && 2.0f * footprint < std::exp2(static_cast<f32>(pe + 1)) * 1.25f) shadowExp = pe;
                }
                g.flags |= static_cast<u32>(shadowExp + 128) << 16;
                if (isPrimary)
                {
                    lodChanged = p.lod >= 0 && p.lod != shadowExp + 128;
                    lodToKeep = shadowExp + 128;
                    // T10.5: pages that came or went change the shadow cut where it allows less error than they hold.
                    if (mesh->clusterPages && mr.castShadows)
                    {
                        const f32 allowed = std::exp2(static_cast<f32>(shadowExp)) / (std::max)(scale, 1e-6f);
                        for (const auto& change : m_assets.clusterStreamer().changes())
                            if (change.meshKey == mesh->id && change.maxError > allowed)
                                casterChanged(Vec4(W.transformPoint(change.sphere.xyz()), change.sphere.w * scale), true);
                    }
                }
                ++clusterInstances;
                clusterCutNeed += mesh->dagLevel0Clusters;
            }
            else if (settings.meshLod && mesh->lods.size() > 1 && skinnedOffset == kInvalidIndex) pickLod();
            g.mesh   = mesh->tableIndex + lod;
            g.flags |= lod << 4;
            if (isPrimary) ++m_stats.lodInstances[(std::min)(lod, 7u)];
            visibilityLayout = hashCombine(hashCombine(visibilityLayout, key ^ (mr.castShadows ? 0u : 1ull << 63)), mesh->id);
            const bool known = p.known, wasMover = known && history.mover;  // read before the primary view writes its own
            if (isPrimary)
            {
                // T9.10: a caster counts as a mover until it kept still for kMoverFrames; the static shadow layer holds the others.
                const bool worldMoved = p.worldMoved;
                const u32 movedFrame  = worldMoved || poseMoved ? m_casterFrame : known ? history.movedFrame : 0u;
                const bool mover      = worldMoved || poseMoved || (wasMover && m_casterFrame - movedFrame < kMoverFrames);
                if (mover) g.flags |= (g.flags & 4u) != 0u ? 4096u | 512u : 4096u;  // bit12 (kInstanceMover); 512 tells a tree that travels from one that only sways (T16.8)
                const bool trackStaticTransition = settings.shadowStaticCache || (!vsmActive && settings.cascadeCache);
                SkinSlice* slice = nullptr;
                if (limbCount > 0 && skinnedOffset != kInvalidIndex) slice = p.slice ? p.slice : &m_skinSlices[key];
                // T16.5: moving cloth names its meshlets instead of the space it could reach: the GPU knows where they are (VsmChangedSphere).
                bool pieces = false;
                if (clothReach > 0.0f && skinnedOffset != kInvalidIndex)
                {
                    SkinSlice& own = m_skinSlices[key];
                    const u32 count = mesh->lods[lod].meshletCount;
                    pieces = settings.shadowClothPieces && vsmActive && mr.castShadows && own.clothFrame != 0 && own.clothFrame + 1 == m_casterFrame && mover && wasMover && !lodChanged && count <= 128;
                    own.clothFrame = m_casterFrame;
                    if (pieces)
                    {
                        const u32 bounds = skinnedOffset + own.capacity + (own.capacity + 3) / 4;
                        for (u32 i = 0; i < count; ++i)
                            casterChanged(Vec4(std::bit_cast<f32>(bounds + i), std::bit_cast<f32>(instIdx), 0.0f, std::numeric_limits<f32>::infinity()), false);
                    }
                }
                if (slice)  // T13.7: only the pages the limbs left and came to
                {
                    if (!pieces && (worldMoved || poseMoved || lodChanged || (trackStaticTransition && mover != wasMover)))
                    {
                        if (known) for (u32 i = 0; i < slice->limbCount; ++i) casterChanged(Vec4(slice->limbs[i].xyz() + rel(history.position), slice->limbs[i].w), !wasMover);
                        for (u32 i = 0; i < limbCount; ++i) casterChanged(limbs[i], !mover || (!wasMover && !worldMoved));
                    }
                    for (u32 i = 0; i < limbCount; ++i) slice->limbs[i] = Vec4(limbs[i].xyz() - rel(t.worldPosition), limbs[i].w);
                    slice->limbCount = limbCount;
                }
                if (mr.castShadows && worldMoved && !slice && !pieces)
                {
                    const auto& P = history.world.m;
                    const f32 psx = Vec3(P._11, P._12, P._13).length(), psy = Vec3(P._21, P._22, P._23).length(), psz = Vec3(P._31, P._32, P._33).length();
                    casterChanged(Vec4(history.world.withTranslation(rel(history.position)).transformPoint(mesh->sphere.xyz()), mesh->sphere.w * (std::max)({ psx, psy, psz })), !wasMover);
                }
                if (!slice && !pieces && mr.castShadows && (worldMoved || poseMoved || lodChanged || (trackStaticTransition && mover != wasMover)))
                {
                    // T16.8: only another level of detail: the pages at hand keep the shadow of the last one, finer pages nearer to the camera are new ones.
                    const bool detailOnly = softChanges && settings.shadowStaticCache && lodChanged && !worldMoved && !poseMoved && !mover && !wasMover;
                    if (!detailOnly) casterChanged(g.sphere, !mover || (!wasMover && !worldMoved));
                }
                history.world      = t.world;
                history.position   = t.worldPosition;
                history.generation = e.generation;
                history.frame      = m_casterFrame;
                history.movedFrame = movedFrame;
                history.mover      = mover;
                history.lodFrame   = lodToKeep >= 0 ? m_casterFrame : 0u;
                history.lod        = static_cast<u8>((std::max)(lodToKeep, 0));
            }
            else if (wasMover)
            {
                g.flags |= 4096u;  // T17.3: secondary viewports share the primary view's mover classification
            }
            if (impostorsOn && mr.impostor && mat && (g.flags & (8u | 256u | 4096u)) == 0u && (isPrimary || !wasMover))
            {
                const u32 bits = detail::packImpostorDetail(mr.impostorDetail);
                const f32 fadeStart = imp.swapScale * detail::impostorDetail(bits) * g.sphere.w * detail::kImpostorFadeStart;
                if ((c - camPos).length() > fadeStart * 0.99f)
                    if (const auto* a = m_impostors->find(mesh->id, mat->id); a && m_impostors->addObject(imp, *a, W, g.sphere, mat->tableIndex, g.entityId, mr.impostorDetail, false))
                        g.flags |= bits;
            }
            if (!areaLightIndex.empty() && mat && mat->emissiveIntensity > 0.0f)
            {
                const auto* h = reg.tryGet<HierarchyComponent>(e);
                for (const auto& [owner, light] : areaLightIndex)
                {
                    if (owner != e && !(h && h->parent == owner)) continue;
                    g.flags |= 2048u;  // bit11: this mesh shows an area light (kInstanceAreaSource)
                    lights[light].spotOffset = -std::abs(lights[light].spotOffset);
                    areaSources = true;
                }
            }
            if (gatherEmissive && (g.flags & 2048u) == 0u && mat && mat->emissiveIntensity > 0.0f && (g.flags & 256u) == 0u && skinnedOffset == kInvalidIndex &&
                !mat->emissiveTexture.isValid() && !mat->materialGraph.isValid() && appendEmissiveTriangles(*mesh, W, mat->emissive * mat->emissiveIntensity, emissiveTriangles))
            {
                g.flags |= 1024u;  // bit10: GI rays skip its emission (kInstanceEmissiveLight)
                lightLayout = lightLayout * 1099511628211ull + key;
            }
            if (furOn)
                if (fur && furry)
                {
                    g.flags |= 32768u;  // bit15 (kInstanceFur): the skin lies in the shade of its fur
                    furSources.push_back({ fur, sk, mesh, W, key, instIdx, g.entityId, skinnedOffset, strandShare });
                }
            if ((g.flags & 256u) != 0u)
            {
                const bool hasLod = lod < mesh->lods.size();
                m_translucentDraws.push_back({ instIdx, hasLod ? mesh->lods[lod].firstIndex : mesh->firstIndex,
                                               hasLod ? mesh->lods[lod].indexCount : mesh->indexCount, (c - camPos).lengthSq() });
            }
            if (wantRt)
            {
                const bool xformMoved = !p.known || p.worldMoved || rtOriginChanged;
                rtInstances.push_back({ mesh->id, mesh, instIdx, W, skinnedOffset, p.from ? p.from : key, skinLod ? mesh->rayLod : 0u, raysMoved, xformMoved, e.pack(), m_assets.isCutout(mat), mr.castShadows });
            }
            if (isPrimary)
            {
                m_stats.meshlets += mesh->lods[lod].meshletCount;
                if (mr.castShadows) ++m_stats.shadowCasters;
            }
        }

        instances.resize(drawnObjects);
        lap.next("Render: terrain, foliage");
        // ---- Terrain chunks -> GPU instances (+ RT BLAS/TLAS) -----------------------------
        reg.each<TerrainComponent, TransformComponent>([&](ecs::EntityId e, TerrainComponent& tc, TransformComponent& t) {
            const content::MaterialAsset* mat = m_assets.material(tc.terrainMaterialId);
            if (!mat) mat = m_assets.material(m_assets.defaultMaterial);
            const Mat4 W = relWorld(t);
            const auto& M = W.m;
            const Mat4 inv = W.inverse();
            const auto& I = inv.m;
            const f32 sx = Vec3(M._11, M._12, M._13).length(), sy = Vec3(M._21, M._22, M._23).length(), sz = Vec3(M._31, M._32, M._33).length();
            for (usize ci = 0; ci < tc.chunkMeshIds.size(); ++ci)
            {
                const content::MeshAsset* mesh = m_assets.mesh(tc.chunkMeshIds[ci]);
                if (!mesh) continue;
                GpuInstance g{};
                packRows(W, g.world);
                packRows(W, g.prevWorld);
                g.normal[0] = { I._11, I._12, I._13, std::bit_cast<f32>(visibilityBits) };
                g.normal[1] = { I._21, I._22, I._23, 0 };
                g.normal[2] = { I._31, I._32, I._33, 0 };
                visibilityBits += mesh->maxMeshletCount;
                g.mesh     = mesh->tableIndex;
                g.material = mat ? mat->tableIndex : 0;
                if (mat && mat->materialGraph.isValid()) usesGraphMaterial = true;
            if (mat && mat->shadingModel == content::ShadingModel::Subsurface && mat->subsurfaceRadius > 1e-4f) usesSssMaterial = true;
                g.entityId = e.index + 1;
                g.flags    = (tc.castShadows ? 1u : 0u) | ((overlay && overlay->selectedEntity == e.index + 1) ? 2u : 0u);
                const Vec3 c = W.transformPoint(mesh->sphere.xyz());
                g.sphere = Vec4(c, mesh->sphere.w * (std::max)({ sx, sy, sz }));
                visibilityLayout = hashCombine(hashCombine(visibilityLayout, e.pack() ^ (ci << 32)), mesh->id);
                const u32 instIdx = static_cast<u32>(instances.size());
                instances.push_back(g);
                if (wantRt) rtInstances.push_back({ mesh->id, mesh, instIdx, W, kInvalidIndex, 0, 0, false, true, 0, false, tc.castShadows });
                if (isPrimary)
                {
                    m_stats.meshlets += mesh->lods[0].meshletCount;
                    ++m_stats.terrainChunks;
                    if (tc.castShadows) ++m_stats.shadowCasters;
                }
            }
        });

        // ---- T7.4 swept-heightfield terrain sun shadow: horizon tan map of the largest terrain ----
        const TerrainComponent* largestTerrain = nullptr;  // primary view only
        Mat4 largestTerrainWorld{};
        const bool hasLargeTerrain = isPrimary && m_terrain->store() && !m_terrain->coarseHeights().empty();  // T11.1: takes precedence
        const auto terrainHeights = [&] { return hasLargeTerrain ? TerrainHeights(*m_terrain) : TerrainHeights(*largestTerrain, largestTerrainWorld); };
        if (isPrimary)
        {
            f32 htArea = 0.0f;
            reg.each<TerrainComponent, TransformComponent>([&](ecs::EntityId, TerrainComponent& tc, TransformComponent& t) {
                const auto& M = t.world.m;
                const f32 area = Vec3(M._11, M._12, M._13).length() * Vec3(M._31, M._32, M._33).length() * tc.worldSize * tc.worldSize;
                if (tc.resolution >= 2 && tc.heights.size() == static_cast<usize>(tc.resolution) * tc.resolution && area > htArea)
                {
                    largestTerrain = &tc;
                    largestTerrainWorld = t.world;
                    htArea = area;
                }
            });
            const bool anyTerrain = hasLargeTerrain || largestTerrain;
            if (!settings.terrainHorizonShadow || !anyTerrain || !hasSun)
            {
                m_horizonValid = false;
                m_horizonRow = kHorizonSize;
            }
            else
            {
                const TerrainHeights th = terrainHeights();
                const u64 key = th.key;
                const Vec3 sun = sunDir.normalized();
                if (key != m_horizonKey) m_horizonValid = false;  // terrain moved / regenerated: old map is wrong
                const bool stale = !m_horizonValid || Vec3::dot(sun, m_horizonSun) < 0.99999048f;  // > 0.25 deg of sun motion
                if (stale && m_horizonRow >= kHorizonSize)
                {
                    m_horizonBuild.resize(static_cast<usize>(kHorizonSize) * kHorizonSize);
                    m_horizonBuildSun = sun;
                    m_horizonBuildPlacement = th.placement;
                    m_horizonBuildKey = key;
                    m_horizonRow = 0;
                }
                if (m_horizonRow < kHorizonSize)
                {
                    const auto marchStart = std::chrono::steady_clock::now();
                    // first map (load / terrain change) in one go, later sun-motion refreshes in row bands
                    const u32 rowEnd = m_horizonValid ? (std::min)(m_horizonRow + kHorizonRowsPerFrame, kHorizonSize) : kHorizonSize;
                    const Vec3 bs = m_horizonBuildSun;
                    const f32 hl = std::sqrt(bs.x * bs.x + bs.z * bs.z);
                    const f32 texel = (std::min)(th.placement.z, th.placement.w) / kHorizonSize;
                    for (u32 j = m_horizonRow; j < rowEnd; ++j)
                    {
                        for (u32 i = 0; i < kHorizonSize; ++i)
                            m_horizonBuild[j * kHorizonSize + i] = hl > 1e-4f
                                ? th.horizonTan((i + 0.5f) / kHorizonSize, (j + 0.5f) / kHorizonSize, bs.x / hl, bs.z / hl, texel) : -100.0f;
                    }
                    const f64 marchMs = std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - marchStart).count();
                    m_horizonRow = rowEnd;
                    if (m_horizonRow >= kHorizonSize)
                    {
                        if (!m_horizonTex.isValid())
                        {
                            TextureDesc td{};
                            td.width  = kHorizonSize;
                            td.height = kHorizonSize;
                            td.format = DXGI_FORMAT_R32_FLOAT;
                            td.usage  = TextureUsage::ShaderResource;
                            td.name   = "Terrain.HorizonMap";
                            m_horizonTex = m_device.createTexture(td);
                        }
                        gfx::SubresourceData sub{ m_horizonBuild.data(), static_cast<u64>(kHorizonSize) * 4, static_cast<u64>(kHorizonSize) * kHorizonSize * 4 };
                        m_device.uploads().uploadTexture(m_horizonTex, { &sub, 1 });
                        m_horizonSun = m_horizonBuildSun;
                        m_horizonPlacement = m_horizonBuildPlacement;
                        m_horizonKey = m_horizonBuildKey;
                        m_horizonValid = m_horizonKey == key;
                        if (!m_horizonLogged)
                        {
                            m_horizonLogged = true;
                            const auto [mn, mx] = std::minmax_element(m_horizonBuild.begin(), m_horizonBuild.end());
                            ACH_LOG_INFO("Render", "Terrain horizon map {}x{} over {:.0f}x{:.0f} m: tan {:.3f}..{:.3f}, sun elevation tan {:.3f}, CPU march {:.2f} ms (full map)", kHorizonSize, kHorizonSize,
                                         m_horizonPlacement.z, m_horizonPlacement.w, *mn, *mx, m_horizonSun.y / (std::max)(std::sqrt(m_horizonSun.x * m_horizonSun.x + m_horizonSun.z * m_horizonSun.z), 1e-4f), marchMs);
                        }
                    }
                }
            }
            m_stats.terrainHorizonShadow = m_horizonValid;
        }

        // ---- T9.5 terrain sky visibility: sky light past the last DDGI cascade ---------------------
        // Per texel of the largest terrain: the share of the cosine-weighted sky dome the surrounding terrain
        // leaves visible, relative to the open slope (SkyIrradianceAt in WorldShared.hlsli). Sky view factor
        // from horizon angles: Dozier & Frew, "Rapid calculation of terrain parameters for radiation modeling
        // from digital elevation data", IEEE TGRS 28(5), 1990. Independent of the sun: marched once per terrain.
        if (isPrimary)
        {
            const bool wantSkyVis = settings.ddgi && settings.ddgiCascades && m_rt && m_rt->isSupported();
            if (!wantSkyVis || !(hasLargeTerrain || largestTerrain))
            {
                m_skyVisValid = false;
                m_skyVisRow = kSkyVisSize;
                m_skyVisKey = 0;
            }
            else
            {
                const TerrainHeights th = terrainHeights();
                if (th.key != m_skyVisKey && (m_skyVisRow >= kSkyVisSize || m_skyVisBuildKey != th.key))
                {
                    m_skyVisBuild.resize(static_cast<usize>(kSkyVisSize) * kSkyVisSize);
                    m_skyVisBuildPlacement = th.placement;
                    m_skyVisBuildKey = th.key;
                    m_skyVisRow = 0;
                    m_skyVisMs = 0.0;
                }
                if (m_skyVisRow < kSkyVisSize)
                {
                    const auto marchStart = std::chrono::steady_clock::now();
                    const f32 texel = (std::min)(th.placement.z, th.placement.w) / kSkyVisSize;
                    const u32 rowEnd = (std::min)(m_skyVisRow + kSkyVisRowsPerFrame, kSkyVisSize);
                    for (u32 j = m_skyVisRow; j < rowEnd; ++j)
                        for (u32 i = 0; i < kSkyVisSize; ++i)
                        {
                            const f32 u = (i + 0.5f) / kSkyVisSize, v = (j + 0.5f) / kSkyVisSize;
                            const f32 du = texel / th.placement.z, dv = texel / th.placement.w;
                            const f32 u0 = (std::max)(u - du, 0.0f), u1 = (std::min)(u + du, 1.0f), v0 = (std::max)(v - dv, 0.0f), v1 = (std::min)(v + dv, 1.0f);
                            const f32 gx = (th.height(u1, v) - th.height(u0, v)) / ((u1 - u0) * th.placement.z);
                            const f32 gz = (th.height(u, v1) - th.height(u, v0)) / ((v1 - v0) * th.placement.w);
                            const f32 cosS = 1.0f / std::sqrt(1.0f + gx * gx + gz * gz);
                            f32 sum = 0.0f;
                            for (u32 a = 0; a < kSkyVisAzimuths; ++a)
                            {
                                const f32 phi = (a + 0.5f) * 6.2831853f / kSkyVisAzimuths;
                                const f32 dx = std::cos(phi), dz = std::sin(phi);
                                const f32 H = 1.5707963f - std::atan((std::max)(th.horizonTan(u, v, dx, dz, texel), 0.0f));  // from the zenith
                                const f32 sinH = std::sin(H), cosH = std::cos(H);
                                // sinS * cos(phi - aspect) = -(gradient . direction) * cosS (aspect = downslope)
                                sum += cosS * sinH * sinH - (gx * dx + gz * dz) * cosS * (H - sinH * cosH);
                            }
                            const f32 visible = sum / kSkyVisAzimuths, open = 0.5f * (1.0f + cosS);
                            m_skyVisBuild[j * kSkyVisSize + i] = static_cast<u8>(std::clamp(visible / open, 0.0f, 1.0f) * 255.0f + 0.5f);
                        }
                    m_skyVisMs += std::chrono::duration<f64, std::milli>(std::chrono::steady_clock::now() - marchStart).count();
                    m_skyVisRow = rowEnd;
                    if (m_skyVisRow >= kSkyVisSize)
                    {
                        if (!m_skyVisTex.isValid())
                        {
                            TextureDesc td{};
                            td.width  = kSkyVisSize;
                            td.height = kSkyVisSize;
                            td.format = DXGI_FORMAT_R8_UNORM;
                            td.usage  = TextureUsage::ShaderResource;
                            td.name   = "Terrain.SkyVisibility";
                            m_skyVisTex = m_device.createTexture(td);
                        }
                        gfx::SubresourceData sub{ m_skyVisBuild.data(), kSkyVisSize, static_cast<u64>(kSkyVisSize) * kSkyVisSize };
                        m_device.uploads().uploadTexture(m_skyVisTex, { &sub, 1 });
                        m_skyVisPlacement = m_skyVisBuildPlacement;
                        m_skyVisKey = m_skyVisBuildKey;
                        m_skyVisValid = true;
                        const auto [mn, mx] = std::minmax_element(m_skyVisBuild.begin(), m_skyVisBuild.end());
                        ACH_LOG_INFO("Render", "Terrain sky visibility {}x{} over {:.0f}x{:.0f} m: {:.2f}..{:.2f}, CPU march {:.1f} ms over {} frames", kSkyVisSize, kSkyVisSize,
                                     m_skyVisPlacement.z, m_skyVisPlacement.w, *mn / 255.0f, *mx / 255.0f, m_skyVisMs, kSkyVisSize / kSkyVisRowsPerFrame);
                    }
                }
            }
            m_stats.terrainSkyVisibility = m_skyVisValid;
        }

        // An instance of foliage that turns into an impostor: `w` and `sphere` relative to the render origin, `slotLod` the level it had.
        const auto pushFoliage = [&](const content::MeshAsset& mesh, const content::MaterialAsset* mat, const Mat4& w, const Vec4& sphere, f32 size, u32 entityId, f32 wind, bool castShadows, u32 detailBits, u8& slotLod) {
            GpuInstance g{};
            const Mat4 inv = w.inverse();
            const auto& I = inv.m;
            packRows(w, g.world);
            packRows(w, g.prevWorld);
            g.normal[0] = { I._11, I._12, I._13, std::bit_cast<f32>(visibilityBits) };
            g.normal[1] = { I._21, I._22, I._23, 0 };
            g.normal[2] = { I._31, I._32, I._33, wind };  // T11.5: negative = a tree
            visibilityBits += mesh.maxMeshletCount;
            g.sphere    = sphere;
            g.material  = mat ? mat->tableIndex : 0;
            g.entityId  = entityId;
            // Always a mover (4096): the static shadow layer would keep a tree that has become an impostor.
            g.flags     = (castShadows ? 1u : 0u) | 4u | 8u | 4096u | detailBits;
            const f32 dist = (std::max)((g.sphere.xyz() - camPos).length() - g.sphere.w, 0.01f);
            u32 lod = 0;
            if (clusterLodOn && mesh.dagGroupCount > 0)
            {
                g.flags |= static_cast<u32>(std::clamp(static_cast<i32>(std::floor(std::log2(2.0f * dist * foliageTau))), -60, 60) + 128) << 16;
                ++clusterInstances;
                clusterCutNeed += mesh.dagLevel0Clusters;
            }
            else if (settings.meshLod && mesh.lods.size() > 1)
            {
                const f32 pxPerUnit = focalPx * size / dist;
                u32 fine = 0, coarse = 0;
                for (u32 l = 1; l < mesh.lods.size(); ++l)
                {
                    const f32 px = mesh.lods[l].error * pxPerUnit;
                    if (px <= lodThreshold) fine = l;
                    if (px <= lodThreshold * 0.75f) coarse = l;
                }
                lod = slotLod >= coarse && slotLod <= fine ? slotLod : coarse;
                slotLod = static_cast<u8>(lod);
            }
            g.mesh   = mesh.tableIndex + lod;
            g.flags |= lod << 4;
            instances.push_back(g);
            if (isPrimary)
            {
                ++m_stats.lodInstances[(std::min)(lod, 7u)];
                m_stats.meshlets += mesh.lods[lod].meshletCount;
                ++m_stats.foliageInstances;
                if (castShadows) ++m_stats.shadowCasters;
            }
        };
        const auto pushFreeSlot = [&](const content::MeshAsset& mesh, const content::MeshAsset* empty) {
            GpuInstance g{};
            g.normal[0].w = std::bit_cast<f32>(visibilityBits);
            visibilityBits += mesh.maxMeshletCount;
            g.mesh     = empty ? empty->tableIndex : 0u;
            g.sphere.w = -1e30f;  // every culling test rejects it
            instances.push_back(g);
        };

        // ---- T11.3: species placed on the large terrain ------------------------------------
        if (settings.biomes && m_biomes->active() && !view.orthographic)
        {
            m_biomes->beginView(imp, *m_impostors, renderOrigin);
            const content::MeshAsset* empty = m_assets.mesh(m_assets.cube);
            const auto& species = m_biomes->species();
            auto& views = m_biomes->updateMeshes(viewportId, view.position, imp, !vsmActive && settings.shadows);
            u32 meshes = 0;
            for (usize i = 0; i < species.size(); ++i)
            {
                const auto& s = species[i];
                for (u32 part = 0; part < s.parts; ++part)  // T16.8: bark, leaves, ... in the same places
                {
                const content::MeshAsset* mesh = m_assets.mesh(part ? s.more[part - 1].mesh : s.mesh);
                if (!mesh) continue;
                const content::MaterialAsset* mat = m_assets.material(part ? s.more[part - 1].material : s.material);
                if (mat && mat->shadingModel == content::ShadingModel::Subsurface && mat->subsurfaceRadius > 1e-4f) usesSssMaterial = true;
                if (mat && mat->materialGraph.isValid()) usesGraphMaterial = true;
                const bool fades = imp.active && s.impostor && m_impostors->find(s.mesh, s.material);
                const u32 detailBits = fades ? detail::packImpostorDetail(s.detail) : 0u;
                // Slots grow while the camera travels: new visibility bits, but no reason to draw every shadow page again (BiomeSystem reports its changes).
                biomeLayout  = hashCombine(hashCombine(biomeLayout, 0xB10Eull + i), hashCombine(views[i].slots.size(), mesh->id));
                biomeCasters = hashCombine(hashCombine(biomeCasters, 0xB10Eull + i), mesh->id);
                for (auto& slot : views[i].slots)
                {
                    if (slot.tile == 0) { pushFreeSlot(*mesh, empty); continue; }
                    Vec4 sphere;
                    const Mat4 w = m_biomes->instance(s, slot, renderOrigin, sphere);
                    pushFoliage(*mesh, mat, w, sphere, sphere.w / (std::max)(s.sphere.w, 1e-6f), s.entity + 1, s.tree ? -s.wind : s.wind, s.castShadows, detailBits, slot.lod[part]);
                    if (part == 0) ++meshes;
                }
                }
            }
            if (isPrimary) m_stats.biomes.meshes = meshes;
        }

        // ---- Foliage instances -> GPU-driven culling + meshlets + wind sway ---------------
        reg.each<FoliageComponent>([&](ecs::EntityId e, FoliageComponent& fc) {
            if (fc.instanceWorlds.empty() || fc.hiddenHere) return;
            const content::MeshAsset* mesh = m_assets.mesh(fc.mesh.id);
            if (!mesh) return;
            const content::MaterialAsset* mat = m_assets.material(fc.material.id);
            if (!mat) mat = m_assets.material(m_assets.defaultMaterial);
            const f32 cullD2 = fc.cullDistance * fc.cullDistance;
            const Vec3 foliageOrigin = rel(fc.instanceOrigin);
            if (const detail::FoliageSet* set = impostorsOn && fc.impostor ? m_impostors->foliage(e.pack()) : nullptr; set && set->spheres.size() == fc.instanceWorlds.size())
            {
                // T10.6: meshes only up to the swap distance (everywhere while cascades draw the shadows), in slots
                // that keep their index, so walking through a forest does not reset the occlusion history.
                auto& slotsPtr = vp.foliageSlots[e.pack()];
                if (!slotsPtr) slotsPtr = std::make_shared<detail::FoliageSlots>();
                detail::FoliageSlots& slots = *slotsPtr;
                const u32 count = static_cast<u32>(set->spheres.size());
                if (slots.key != set->key)
                {
                    slots = {};
                    slots.key = set->key;
                    slots.slotOf.assign(count, kInvalidIndex);
                }
                const u32 detailBits = detail::packImpostorDetail(fc.impostorDetail);
                const f32 swap = imp.swapScale * detail::impostorDetail(detailBits) * 1.001f;
                const bool meshShadows = !vsmActive && settings.shadows && fc.castShadows;
                const Vec3 eye = camPos - foliageOrigin;
                for (u32 i = 0; i < count; ++i)
                {
                    const Vec4& s = set->spheres[i];
                    const f32 dx = s.x - eye.x, dy = s.y - eye.y, dz = s.z - eye.z, d2 = dx * dx + dy * dy + dz * dz, limit = swap * s.w;
                    const bool wanted = d2 < cullD2 && (meshShadows || d2 < limit * limit);
                    u32& slot = slots.slotOf[i];
                    if (wanted == (slot != kInvalidIndex)) continue;
                    if (!wanted)
                    {
                        slots.instanceOf[slot] = kInvalidIndex;
                        slots.freeSlots.push_back(slot);
                        slot = kInvalidIndex;
                        continue;
                    }
                    if (slots.freeSlots.empty())  // (BiomeSystem::updateMeshes does the same for its tiles)
                    {
                        const u32 first = static_cast<u32>(slots.instanceOf.size()), more = (std::max)(64u, first / 2);
                        slots.instanceOf.resize(first + more, kInvalidIndex);
                        slots.lod.resize(first + more, 0);
                        for (u32 k = more; k-- > 0;) slots.freeSlots.push_back(first + k);
                    }
                    slot = slots.freeSlots.back();
                    slots.freeSlots.pop_back();
                    slots.instanceOf[slot] = i;
                    slots.lod[slot] = 0xFF;
                }
                visibilityLayout = hashCombine(hashCombine(visibilityLayout, e.pack()), hashCombine(slots.instanceOf.size(), mesh->id));
                const content::MeshAsset* empty = m_assets.mesh(m_assets.cube);
                if (mat && mat->shadingModel == content::ShadingModel::Subsurface && mat->subsurfaceRadius > 1e-4f) usesSssMaterial = true;
                for (u32 slot = 0; slot < slots.instanceOf.size(); ++slot)
                {
                    const u32 i = slots.instanceOf[slot];
                    if (i == kInvalidIndex) { pushFreeSlot(*mesh, empty); continue; }
                    pushFoliage(*mesh, mat, fc.instanceWorlds[i].withTranslation(fc.instanceWorlds[i].getTranslation() + foliageOrigin),
                                Vec4(set->spheres[i].xyz() + foliageOrigin, set->spheres[i].w), set->spheres[i].w / (std::max)(mesh->sphere.w, 1e-6f), e.index + 1,
                                mesh->windHierarchy ? -fc.windStrength : fc.windStrength, fc.castShadows, detailBits, slots.lod[slot]);
                }
                return;
            }
            for (usize fi = 0; fi < fc.instanceWorlds.size(); ++fi)
            {
                const Vec3 pos = fc.instanceWorlds[fi].getTranslation() + foliageOrigin;  // T10.1: relative to the render origin
                const Mat4 w = fc.instanceWorlds[fi].withTranslation(pos);
                if (!view.orthographic && (pos - camPos).lengthSq() > cullD2) continue;
                const auto& M = w.m;
                const Mat4 inv = w.inverse();
                const auto& I = inv.m;
                const f32 sx = Vec3(M._11, M._12, M._13).length(), sy = Vec3(M._21, M._22, M._23).length(), sz = Vec3(M._31, M._32, M._33).length();
                GpuInstance g{};
                packRows(w, g.world);
                packRows(w, g.prevWorld);
                g.normal[0] = { I._11, I._12, I._13, std::bit_cast<f32>(visibilityBits) };
                g.normal[1] = { I._21, I._22, I._23, 0 };
                g.normal[2] = { I._31, I._32, I._33, mesh->windHierarchy ? -fc.windStrength : fc.windStrength };
                visibilityBits += mesh->maxMeshletCount;
                g.mesh     = mesh->tableIndex;
                g.material = mat ? mat->tableIndex : 0;
                if (mat && mat->materialGraph.isValid()) usesGraphMaterial = true;
            if (mat && mat->shadingModel == content::ShadingModel::Subsurface && mat->subsurfaceRadius > 1e-4f) usesSssMaterial = true;
                g.entityId = e.index + 1;
                g.flags    = (fc.castShadows ? 1u : 0u) | 4u | 8u;  // bit2=foliage wind, bit3=skip cone cull
                if (fc.windStrength != 0.0f) g.flags |= 4096u;      // sways: not in the static shadow layer (T9.10)
                const Vec3 c = w.transformPoint(mesh->sphere.xyz());
                g.sphere = Vec4(c, mesh->sphere.w * (std::max)({ sx, sy, sz }));
                visibilityLayout = hashCombine(visibilityLayout, e.pack() ^ (fi * 2654435761ull) ^ (fc.windStrength != 0.0f ? 1ull << 63 : 0u));
                instances.push_back(g);
                if (isPrimary)
                {
                    m_stats.meshlets += mesh->lods[0].meshletCount;
                    ++m_stats.foliageInstances;
                    if (fc.castShadows) ++m_stats.shadowCasters;
                }
            }
        });
        if (isPrimary)
        {
            m_stats.instances = static_cast<u32>(instances.size());
        }
        m_impostors->upload(imp);
        std::erase_if(vp.foliageSlots, [&](const auto& s) { return !impostorsOn || !m_impostors->foliage(s.first); });
        if (isPrimary)
        {
            m_stats.impostors       = imp.active;
            m_stats.impostorObjects = imp.records();
        }

        // T11.1: the ray meshes of the large terrain follow the drawn instances: ray hits find them, no draw does.
        const usize drawnInstances = instances.size();
        if (isPrimary && wantRt && m_terrain->store()) m_terrain->updateRays(view.position, settings.deterministic);
        if (settings.largeTerrain && rtUsed)
        {
            for (const auto& r : m_terrain->rayMeshes(renderOrigin))
            {
                const content::MeshAsset* mesh = m_assets.mesh(r.mesh);
                if (!mesh) continue;
                const Mat4 W = Mat4::translation(r.position);
                GpuInstance g{};
                packRows(W, g.world);
                packRows(W, g.prevWorld);
                g.normal[0] = { 1, 0, 0, 0 };
                g.normal[1] = { 0, 1, 0, 0 };
                g.normal[2] = { 0, 0, 1, 0 };
                g.mesh      = mesh->tableIndex;
                g.material  = m_terrain->material();
                g.entityId  = m_terrain->entityId();
                g.flags     = 16384u;  // bit14: layer weights in the tangent (kInstanceTerrain)
                g.sphere    = mesh->sphere;
                if (wantRt) rtInstances.push_back({ mesh->id, mesh, static_cast<u32>(instances.size()), W, kInvalidIndex, 0, 0, false, true });
                instances.push_back(g);
            }
        }
        const u32 instanceSrv = m_device.uploadFrameStructured(instances.data(), static_cast<u32>(instances.size()));
        instances.resize(drawnInstances);
        if (isPrimary)
        {
            // T17.3: static caster changes recorded once on the primary view, consumed by all viewports' cascade caches.
            m_frameStaticChanges.clear();
            m_frameStaticOverflow = movedOverflow;
            for (const Vec4& s : movedCasters)
            {
                if (s.w < 0.0f)
                {
                    f32 r = -s.w;
                    if (r >= 65536.0f) r = std::fmod(r, 65536.0f);  // T11.1 terrain level packing
                    m_frameStaticChanges.push_back(Vec4(s.x, s.y, s.z, r));
                }
            }
        }
        const u32 sceneLocalLightCount = static_cast<u32>(lights.size());
        u32 particleLightSlots = 0u;
        if (isPrimary)
        {
            m_frameParticleLightSrv   = kInvalidIndex;
            m_frameParticleLightSlots = 0u;
            if (settings.particleFeatures && m_particles && settings.debugView == DebugView::Lit && !view.orthographic &&
                settings.maxParticleLights > 0 && m_particles->hasLightEmittingEmitters(scene))
            {
                const u32 room = kMaxLights > sceneLocalLightCount ? (kMaxLights - sceneLocalLightCount) : 0u;
                particleLightSlots = (std::min)({ settings.maxParticleLights, ParticleSystem::kMaxParticleLights, room });
            }
            m_frameParticleLightSlots = particleLightSlots;
        }
        else if (!view.orthographic && settings.debugView == DebugView::Lit && m_frameParticleLightSlots > 0 && m_frameParticleLightSrv != kInvalidIndex)
        {
            particleLightSlots = (std::min)(m_frameParticleLightSlots, kMaxLights > sceneLocalLightCount ? (kMaxLights - sceneLocalLightCount) : 0u);
        }
        for (u32 s = 0; s < particleLightSlots; ++s)
        {
            GpuLight dummy{};
            dummy.position   = { -1e7f, -1e7f, -1e7f };
            dummy.range      = 0.0f;
            dummy.type       = 1u;
            dummy.shadowSlot = kNoShadowSlot;
            lights.push_back(dummy);
        }
        const u32 localLightCount = static_cast<u32>(lights.size());
        const bool manyLights = manyLightsWanted && useMeshlets && localLightCount + emissiveTriangles.size() > 0;
        lights.insert(lights.end(), emissiveTriangles.begin(), emissiveTriangles.end());  // clustered passes only see the first localLightCount
        const u32 srcLightSrv = m_device.uploadFrameStructured(lights.data(), static_cast<u32>(lights.size()));
        u32 lightSrv = srcLightSrv;
        if (particleLightSlots > 0 && m_particles)
        {
            if (isPrimary)
            {
                lightSrv = m_particles->prepareCombinedLightBuffer(static_cast<u32>(lights.size())).srv;
                m_frameParticleLightSrv = lightSrv;
            }
            else if (m_frameParticleLightSrv != kInvalidIndex)
            {
                lightSrv = m_frameParticleLightSrv;
            }
        }
        const u32 decalSrv    = decals.empty() ? kInvalidIndex : m_device.uploadFrameStructured(decals.data(), static_cast<u32>(decals.size()));

        lap.next("Render: uploads, constants");
        // ---- resolution, jitter & temporal matrices -----------------------------------------
        const bool taa   = settings.taa && !view.orthographic;
        const f32 scale  = taa ? std::clamp(settings.renderScale, 0.5f, 1.0f) : 1.0f;
        const u32 outW   = (std::max)(view.width, 1u), outH = (std::max)(view.height, 1u);
        const u32 width  = (std::max)(1u, static_cast<u32>(std::lround(outW * scale)));
        const u32 height = (std::max)(1u, static_cast<u32>(std::lround(outH * scale)));
        if (isPrimary)
        {
            m_stats.renderWidth       = width;
            m_stats.renderHeight      = height;
            m_stats.activeRenderScale = scale;
        }
        // T14.7: output-resolution history stays valid across dynamic resolution steps; legacy TAAU
        // resets on scale change to preserve bit-exact behaviour.
        if (settings.legacyTaau && std::abs(scale - vp.lastRenderScale) > 1e-4f) vp.historyValid = false;
        vp.lastRenderScale = scale;
        if (taa) ensureHistory(vp, outW, outH);
        if (!taa || view.cameraCut) { vp.historyValid = false; vp.historyDepthValid = false; }

        Mat4 projJ = view.projection;
        f32 jx = 0.0f, jy = 0.0f;
        if (taa)
        {
            const u32 jitterLen = settings.legacyTaau
                ? 8u
                : std::clamp(static_cast<u32>(std::ceil(8.0f / (scale * scale))), 8u, 32u);
            vp.jitterIndex = (vp.jitterIndex % jitterLen) + 1;
            jx = (halton(vp.jitterIndex, 2) - 0.5f) * 2.0f / static_cast<f32>(width);
            jy = (halton(vp.jitterIndex, 3) - 0.5f) * 2.0f / static_cast<f32>(height);
            projJ.m._31 += jx;
            projJ.m._32 += jy;
        }
        // T10.1: the caller's rotation, translation rebuilt from the double camera position relative to the render origin.
        const Mat4 viewRot  = view.view.withTranslation({ 0, 0, 0 });
        const Mat4 viewMat  = viewRot.withTranslation(viewRot.transformVector(-camPos));
        const Mat4 viewProjNoJitter = viewMat * view.projection;
        const Mat4 viewProj         = viewMat * projJ;
        // last frame's matrix expects positions relative to last frame's origin: p_prev = p + (origin - prevOrigin)
        const Mat4 prevViewProj     = (vp.prevValid && !view.cameraCut) ? Mat4::translation((renderOrigin - vp.prevOrigin).toFloat()) * vp.prevViewProj : viewProjNoJitter;

        // ---- cascaded shadow setup -----------------------------------------------------
        if (isPrimary) m_stats.vsmActive = vsmActive;
        if (isPrimary) m_stats.renderOrigin = renderOrigin;
        const u32 cascadeCount = (settings.shadows && hasSun && sunShadows && !vsmActive && !view.orthographic) ? std::clamp(settings.cascadeCount, 1u, kMaxCascades) : 0u;
        const u32 res = std::clamp(settings.cascadeResolution, 256u, 4096u);
        WorldViewCB cb{};
        cb.vsmPixelScale = std::exp2(-std::clamp(settings.shadowDetail, -2.0f, 2.0f));
        cb.quality = std::clamp(settings.gtaoSlices, 1u, 8u) | std::clamp(settings.gtaoSteps, 1u, 15u) << 4 | std::clamp(settings.contactShadowSteps, 4u, 64u) << 8 |
                     std::clamp(settings.shortRangeGiSteps, 2u, 64u) << 15 | std::clamp(settings.cloudSteps, 16u, 192u) << 22;
        CullCB cull{};
        extractPlanes(viewProjNoJitter, &cull.planes[0]);
        for (const auto& t : imp.biomeTiles)  // T11.3: the tiles in sight; 2% for the wind
        {
            bool inside = true;
            for (u32 p = 0; p < 6 && inside; ++p) inside = Vec3::dot(cull.planes[p].xyz(), t.center) + cull.planes[p].w >= -t.radius * 1.02f;
            if (inside) imp.biomeVisible.push_back({ t.first, t.count });
        }
        cull.viewCount = 1 + cascadeCount;

        f32 splits[kMaxCascades]{};
        // T17.3: per-cascade caching plan (populated when cascadeCount > 0 && cascadeCacheOn).
        constexpr u32 kCullShadowOnly  = 1u;
        constexpr u32 kCullSkip        = 2u;
        constexpr u32 kCullSubTexel    = 4u;
        constexpr u32 kCullStaticOnly  = 8u;
        constexpr u32 kCullDynamicOnly = 16u;
        constexpr u32 kCullSplit       = 32u;
        constexpr u32 kDynCascadeSlot       = 17u;
        constexpr u32 kDynCascadeMeshRegion = kMaxViews + 2u;
        constexpr u32 kDynCascadeDrawRegion = kMaxViews + content::kShadePermCount + 1u;
        static_assert(kDynCascadeMeshRegion == 7u && kDynCascadeDrawRegion == 14u, "Cull.hlsl repeats these");

        enum class CascadeAction : u8 { Reuse, Restore, DynamicOnly, RebuildDirect, RebuildSplit, RenderAll };
        struct CascadePlan
        {
            CascadeAction action{ CascadeAction::Reuse };
            bool backupStatic{ false };
            bool copyFromStatic{ false };
            u32 copyRectCount{ 0 };
            std::array<ViewportState::CascadeRect, ViewportState::kMaxCascadeMoverRects> copyRects{};
            u32 currRectCount{ 0 };
            std::array<ViewportState::CascadeRect, ViewportState::kMaxCascadeMoverRects> currRects{};
            ViewportState::CascadeRect currUnion{ UINT32_MAX, UINT32_MAX, 0u, 0u };
        };
        std::array<CascadePlan, kMaxCascades> cascadePlans{};
        // A cascade drawn while its pipeline still compiles would be kept empty, so caching starts when all of them are there.
        const bool cascadeCacheOn = cascadeCount > 0 && settings.cascadeCache && ready(m_cascadeCopy) && ready(m_shadow) && (!useMeshlets || !m_shadowMesh.isValid() || ready(m_shadowMesh));
        bool anyCascadeSplit = false, anyCascadeStaticPass = false, anyCascadeCopyFromStatic = false;
        bool anyCascadeMainPass = false, anyCascadeTerrainRebuild = false, anyCascadeCull = false;

        if (!cascadeCacheOn)
        {
            if (vp.cascadeAtlas.isValid()) { m_device.destroy(vp.cascadeAtlas); vp.cascadeAtlas = {}; }
            if (vp.cascadeStaticAtlas.isValid()) { m_device.destroy(vp.cascadeStaticAtlas); vp.cascadeStaticAtlas = {}; }
            vp.cascadeAtlasRes = 0;
            vp.cascadeCacheCount = 0;
            vp.cascadeAtlasInit = vp.cascadeStaticInit = false;
            for (auto& e : vp.cascadeCache) e.valid = false;
        }
        if (isPrimary)
        {
            m_stats.cascadeCacheActive = cascadeCacheOn;
            m_stats.cascadesCached     = 0;
            m_stats.cascadesRebuilt    = 0;
        }

        if (cascadeCount > 0)
        {
            const f32 nearZ = view.nearPlane, farZ = (std::max)(env.shadowDistance, nearZ * 2.0f);
            for (u32 i = 0; i < cascadeCount; ++i)
            {
                const f32 p = static_cast<f32>(i + 1) / cascadeCount;
                const f32 lin = nearZ + (farZ - nearZ) * p;
                const f32 lg  = nearZ * std::pow(farZ / nearZ, p);
                splits[i] = lin + (lg - lin) * 0.8f;
            }
            const Vec3 fwd = view.forward.normalized();
            const Vec3 right = Vec3::cross(Vec3(0, 1, 0), fwd).lengthSq() > 1e-6f ? Vec3::cross(Vec3(0, 1, 0), fwd).normalized() : Vec3(1, 0, 0);
            const Vec3 up = Vec3::cross(fwd, right);
            const f32 tanY = std::tan(view.fovY * 0.5f), tanX = tanY * view.aspect;

            if (!cascadeCacheOn)
            {
                f32 prev = view.nearPlane;
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    // Bounding sphere of the frustum slice -> rotation-invariant, stable cascade.
                    Vec3 corners[8];
                    int k = 0;
                    for (f32 d : { prev, splits[c] })
                    {
                        for (int sy = -1; sy <= 1; sy += 2)
                        {
                            for (int sx = -1; sx <= 1; sx += 2)
                            {
                                corners[k++] = camPos + fwd * d + right * (tanX * d * sx) + up * (tanY * d * sy);
                            }
                        }
                    }
                    Vec3 center(0.0f);
                    for (const Vec3& p : corners) center += p;
                    center = center * (1.0f / 8.0f);
                    f32 radius = 0.0f;
                    for (const Vec3& p : corners) radius = (std::max)(radius, (p - center).length());
                    radius = std::ceil(radius * 16.0f) / 16.0f;

                    const f32 backoff = radius + 250.0f;
                    const Vec3 eye = center + sunDir * backoff;
                    const Vec3 lightUp = std::fabs(sunDir.y) > 0.99f ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                    const Mat4 lightView(DirectX::XMMatrixLookAtLH(eye.toXM(1.0f), center.toXM(1.0f), lightUp.toXM()));
                    // Reversed depth: near -> 1, far -> 0.
                    Mat4 lightProj(DirectX::XMMatrixOrthographicLH(radius * 2.0f, radius * 2.0f, backoff + radius, 0.1f));

                    // Texel snapping: move the projection so the world origin lands on a texel corner.
                    const Mat4 vpRaw = lightView * lightProj;
                    // T10.1: the absolute world origin, in double (it is -renderOrigin in the relative frame).
                    const auto& V = vpRaw.m;
                    const DVec3 o = -renderOrigin;
                    const f64 ox0 = o.x * V._11 + o.y * V._21 + o.z * V._31 + V._41, oy0 = o.x * V._12 + o.y * V._22 + o.z * V._32 + V._42;
                    const f64 half = static_cast<f64>(res) * 0.5;
                    const f32 ox = static_cast<f32>(std::round(ox0 * half) / half - ox0);
                    const f32 oy = static_cast<f32>(std::round(oy0 * half) / half - oy0);
                    lightProj.m._41 += ox;
                    lightProj.m._42 += oy;

                    const Mat4 cascadeVp = lightView * lightProj;
                    cb.cascadeViewProj[c] = cascadeVp;
                    extractPlanes(cascadeVp, &cull.planes[(1 + c) * 6]);
                    cull.viewFlags[1 + c] = 1;  // casters only
                    (&cb.cascadeTexelWorld.x)[c] = radius * 2.0f / static_cast<f32>(res);
                    (&cb.cascadeSplits.x)[c] = splits[c];
                    prev = splits[c];
                }
            }
            else
            {
                // T17.3: texel-snapped double-precision cascade caching with 1-per-frame far-cascade scroll
                // and dirty-rect dynamic mover composition over a persistent static atlas.
                if (!vp.cascadeAtlas.isValid() || vp.cascadeAtlasRes != res || vp.cascadeCacheCount != cascadeCount)
                {
                    if (vp.cascadeAtlas.isValid()) m_device.destroy(vp.cascadeAtlas);
                    if (vp.cascadeStaticAtlas.isValid()) { m_device.destroy(vp.cascadeStaticAtlas); vp.cascadeStaticAtlas = {}; }
                    TextureDesc td{};
                    td.width      = res * 2;
                    td.height     = res * 2;
                    td.format     = DXGI_FORMAT_D32_FLOAT;
                    td.clearDepth = 0.0f;
                    td.usage      = TextureUsage::DepthStencil | TextureUsage::ShaderResource;
                    td.name       = std::format("ShadowAtlas_{}", viewportId);
                    vp.cascadeAtlas      = m_device.createTexture(td);
                    vp.cascadeAtlasRes   = res;
                    vp.cascadeCacheCount = cascadeCount;
                    vp.cascadeAtlasInit  = false;
                    vp.cascadeStaticInit = false;
                    for (auto& e : vp.cascadeCache) e.valid = false;
                }
                ++vp.cascadeFrame;

                // The cached cascades keep the direction they were drawn with until the sun has turned: their place in light
                // space is absolute, so even 1e-5 of another direction would shift them by a metre 100 km from the origin.
                const bool sunTurned = std::fabs(sunDir.x - vp.cascadeSunDir.x) > 1e-5f || std::fabs(sunDir.y - vp.cascadeSunDir.y) > 1e-5f ||
                                       std::fabs(sunDir.z - vp.cascadeSunDir.z) > 1e-5f;
                if (sunTurned) vp.cascadeSunDir = sunDir;
                const Vec3 lightDir = vp.cascadeSunDir;
                const Vec3 lightUp = std::fabs(lightDir.y) > 0.99f ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                const Mat4 lightRot(DirectX::XMMatrixLookToLH(DirectX::XMVectorZero(), (-lightDir).toXM(), lightUp.toXM()));
                const DVec3 originL = lightRot.transformVectorD(renderOrigin);
                const auto buildCascadeVp = [&](const DVec3& snapL, f32 radius, f32 backoff) -> Mat4 {
                    const Vec3 viewTrans = (originL - DVec3(snapL.x, snapL.y, snapL.z - static_cast<f64>(backoff))).toFloat();
                    const Mat4 lightView = lightRot.withTranslation(viewTrans);
                    const Mat4 lightProj(DirectX::XMMatrixOrthographicLH(radius * 2.0f, radius * 2.0f, backoff + radius, 0.1f));
                    return lightView * lightProj;
                };

                const bool terrainCasts = settings.largeTerrain && m_terrain->ready(useMeshlets) && m_terrain->store() != nullptr && m_terrain->castShadows();
                const bool missedFrames = vp.cascadeCasterFrame + 1u != m_casterFrame;  // a hidden viewport did not see what changed meanwhile
                const bool globalInvalid = view.cameraCut || sunTurned || missedFrames || terrainCasts != vp.cascadeTerrain ||
                                           hashCombine(visibilityLayout, biomeLayout) != vp.cascadeStaticLayout || m_frameStaticOverflow;
                vp.cascadeCasterFrame = m_casterFrame;
                vp.cascadeTerrain     = terrainCasts;
                struct DesiredCascade
                {
                    DVec3 centerL{};
                    i64 wantXi{ 0 }, wantYi{ 0 };
                    f64 texelW{ 0.0 };
                    f32 radius{ 0.0f }, backoff{ 0.0f };
                    bool hardRebuild{ false };
                    bool wantsScroll{ false };
                    f64 driftNorm{ 0.0 };
                };
                std::array<DesiredCascade, kMaxCascades> des{};
                f32 prev = view.nearPlane;
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    Vec3 corners[8];
                    int k = 0;
                    for (f32 d : { prev, splits[c] })
                        for (int sy = -1; sy <= 1; sy += 2)
                            for (int sx = -1; sx <= 1; sx += 2)
                                corners[k++] = camPos + fwd * d + right * (tanX * d * sx) + up * (tanY * d * sy);
                    Vec3 center(0.0f);
                    for (const Vec3& p : corners) center += p;
                    center = center * (1.0f / 8.0f);
                    f32 radius = 0.0f;
                    for (const Vec3& p : corners) radius = (std::max)(radius, (p - center).length());
                    radius = std::ceil(radius * 16.0f) / 16.0f;
                    prev = splits[c];

                    DesiredCascade& dc = des[c];
                    dc.radius  = radius;
                    dc.backoff = radius + 250.0f;
                    dc.texelW  = (2.0 * static_cast<f64>(radius)) / static_cast<f64>(res);
                    dc.centerL = lightRot.transformVectorD(DVec3(center) + renderOrigin);
                    dc.wantXi  = static_cast<i64>(std::llround(dc.centerL.x / dc.texelW));
                    dc.wantYi  = static_cast<i64>(std::llround(dc.centerL.y / dc.texelW));

                    const auto& entry = vp.cascadeCache[c];
                    const bool radChanged = std::fabs(radius - entry.radius) > 1e-4f;
                    if (!entry.valid || globalInvalid || radChanged)
                    {
                        dc.hardRebuild = true;
                        continue;
                    }
                    // Check if any static caster change sphere overlaps the cached cascade's frustum.
                    if (!m_frameStaticChanges.empty())
                    {
                        const Mat4 cachedVp = buildCascadeVp(entry.snapLight, entry.radius, entry.backoff);
                        Vec4 cachedPlanes[6];
                        extractPlanes(cachedVp, cachedPlanes);
                        for (const Vec4& s : m_frameStaticChanges)
                        {
                            bool inside = true;
                            for (u32 p = 0; p < 6 && inside; ++p)
                                inside = Vec3::dot(cachedPlanes[p].xyz(), s.xyz()) + cachedPlanes[p].w >= -s.w;
                            if (inside) { dc.hardRebuild = true; break; }
                        }
                        if (dc.hardRebuild) continue;
                    }
                    // Containment test: all 8 frustum-slice corners must stay inside the cached box (2-texel safety margin).
                    const f64 xyLim = static_cast<f64>(entry.radius) - 2.0 * dc.texelW;
                    const f64 zMin  = entry.snapLight.z - static_cast<f64>(entry.backoff) + 1.0;
                    const f64 zMax  = entry.snapLight.z + static_cast<f64>(entry.radius);
                    for (const Vec3& corner : corners)
                    {
                        const DVec3 cl = lightRot.transformVectorD(DVec3(corner) + renderOrigin);
                        if (std::fabs(cl.x - entry.snapLight.x) > xyLim || std::fabs(cl.y - entry.snapLight.y) > xyLim ||
                            cl.z < zMin || cl.z > zMax)
                        {
                            dc.hardRebuild = true;
                            break;
                        }
                    }
                    if (dc.hardRebuild) continue;

                    const bool originMoved = dc.wantXi != entry.snapXi || dc.wantYi != entry.snapYi;
                    if (c == 0)
                    {
                        // Near cascade tracks camera immediately when snapped origin or depth shifts.
                        if (originMoved || std::fabs(dc.centerL.z - entry.snapLight.z) > 0.5) dc.hardRebuild = true;
                    }
                    else
                    {
                        const f64 dx = dc.centerL.x - entry.snapLight.x, dy = dc.centerL.y - entry.snapLight.y;
                        const f64 drift = std::sqrt(dx * dx + dy * dy);
                        const f64 scrollThresh = (std::max)(4.0 * dc.texelW, static_cast<f64>(entry.radius) * 0.02);
                        if ((originMoved && drift >= scrollThresh) || std::fabs(dc.centerL.z - entry.snapLight.z) > static_cast<f64>(entry.radius) * 0.1)
                        {
                            dc.wantsScroll = true;
                            dc.driftNorm = drift / (std::max)(static_cast<f64>(entry.radius), 1.0);
                        }
                    }
                }

                // Rate-limit far-cascade scrolling: re-render at most ONE far cascade (c >= 1) per frame for soft scrolls.
                bool anyFarHard = false;
                for (u32 c = 1; c < cascadeCount; ++c) anyFarHard = anyFarHard || des[c].hardRebuild;
                u32 scrollPick = kInvalidIndex;
                if (!anyFarHard)
                {
                    u64 bestAge = 0;
                    f64 bestDrift = -1.0;
                    for (u32 c = 1; c < cascadeCount; ++c)
                    {
                        if (!des[c].wantsScroll) continue;
                        const u64 age = vp.cascadeFrame - vp.cascadeCache[c].lastRebuildFrame;
                        if (scrollPick == kInvalidIndex || age > bestAge || (age == bestAge && des[c].driftNorm > bestDrift))
                        {
                            scrollPick = c;
                            bestAge    = age;
                            bestDrift  = des[c].driftNorm;
                        }
                    }
                }

                // Finalize cascadeViewProj & frustum planes for every cascade.
                bool rebuilding[kMaxCascades]{};
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    auto& entry = vp.cascadeCache[c];
                    const DesiredCascade& dc = des[c];
                    rebuilding[c] = dc.hardRebuild || c == scrollPick;
                    if (rebuilding[c])
                    {
                        entry.valid            = true;
                        entry.snapXi           = dc.wantXi;
                        entry.snapYi           = dc.wantYi;
                        entry.snapLight        = DVec3(static_cast<f64>(dc.wantXi) * dc.texelW, static_cast<f64>(dc.wantYi) * dc.texelW, dc.centerL.z);
                        entry.radius           = dc.radius;
                        entry.backoff          = dc.backoff;
                        entry.lastRebuildFrame = vp.cascadeFrame;
                    }
                    const Mat4 cascadeVp = buildCascadeVp(entry.snapLight, entry.radius, entry.backoff);
                    cb.cascadeViewProj[c] = cascadeVp;
                    extractPlanes(cascadeVp, &cull.planes[(1 + c) * 6]);
                    (&cb.cascadeTexelWorld.x)[c] = entry.radius * 2.0f / static_cast<f32>(res);
                    (&cb.cascadeSplits.x)[c] = splits[c];
                }

                // Compute conservative per-cascade dirty rects of all dynamic shadow casters (movers, skinned, wind foliage)
                // and count static shadow casters so we only copy static depth when it beats re-rendering static geometry.
                const f32 treeWindZ = (std::max)(settings.treeWind ? std::clamp(env.cloudWindSpeed / 12.0f, 0.0f, 3.0f) : 0.0f, m_air->pushes() ? 2.5f : 0.0f);  // T26.3: kAirMostLean
                const f32 parted = m_air->bodies() ? 0.66f : 0.0f;
                u32 staticCasterCount = terrainCasts ? 1000u : 0u;
                for (const GpuInstance& g : instances)
                {
                    if ((g.flags & 1u) == 0u) continue;
                    const bool isDyn = (g.flags & 4096u) != 0u || std::bit_cast<i32>(g.normal[1].w) != 0 || ((g.flags & 4u) != 0u && g.normal[2].w != 0.0f);
                    if (!isDyn) { ++staticCasterCount; continue; }
                    f32 r = g.sphere.w;
                    if (r <= 0.0f) continue;
                    if ((g.flags & 4u) != 0u)
                    {
                        r += parted;
                        if (g.normal[2].w < 0.0f)
                        {
                            const f32 s = -g.normal[2].w * treeWindZ;
                            const f32 h = 2.0f * r;
                            r += 0.45f * s + 1.2f * s * (0.02f * h * h / (1.0f + 0.06f * h));
                        }
                        else if (g.normal[2].w > 0.0f)
                        {
                            const f32 h = 2.0f * r;
                            r += (std::max)(h * h * g.normal[2].w * 0.2f, m_air->pushes() ? 0.6f * h : 0.0f);
                        }
                    }
                    const DVec3 posL = lightRot.transformVectorD(DVec3(g.sphere.xyz()) + renderOrigin);
                    for (u32 c = 0; c < cascadeCount; ++c)
                    {
                        const f32 texelW = (&cb.cascadeTexelWorld.x)[c];
                        if (2.0f * r < texelW) continue;
                        bool inside = true;
                        for (u32 p = 0; p < 6 && inside; ++p)
                        {
                            const Vec4& pl = cull.planes[(1 + c) * 6 + p];
                            inside = Vec3::dot(pl.xyz(), g.sphere.xyz()) + pl.w >= -r;
                        }
                        if (!inside) continue;
                        const auto& entry = vp.cascadeCache[c];
                        const f64 R = static_cast<f64>(entry.radius), inv2R = 0.5 / R;
                        const f64 u0 = (posL.x - r - (entry.snapLight.x - R)) * inv2R;
                        const f64 u1 = (posL.x + r - (entry.snapLight.x - R)) * inv2R;
                        const f64 v0 = 1.0 - (posL.y + r - (entry.snapLight.y - R)) * inv2R;
                        const f64 v1 = 1.0 - (posL.y - r - (entry.snapLight.y - R)) * inv2R;
                        const i32 qx = static_cast<i32>((c & 1u) * res), qy = static_cast<i32>((c >> 1u) * res);
                        const i32 x0 = qx + std::clamp(static_cast<i32>(std::floor(u0 * res)) - 4, 0, static_cast<i32>(res));
                        const i32 x1 = qx + std::clamp(static_cast<i32>(std::ceil(u1 * res)) + 4, 0, static_cast<i32>(res));
                        const i32 y0 = qy + std::clamp(static_cast<i32>(std::floor(v0 * res)) - 4, 0, static_cast<i32>(res));
                        const i32 y1 = qy + std::clamp(static_cast<i32>(std::ceil(v1 * res)) + 4, 0, static_cast<i32>(res));
                        if (x1 <= x0 || y1 <= y0) continue;
                        const ViewportState::CascadeRect rc{ static_cast<u32>(x0), static_cast<u32>(y0), static_cast<u32>(x1), static_cast<u32>(y1) };
                        CascadePlan& cp = cascadePlans[c];
                        cp.currUnion.x0 = (std::min)(cp.currUnion.x0, rc.x0);
                        cp.currUnion.y0 = (std::min)(cp.currUnion.y0, rc.y0);
                        cp.currUnion.x1 = (std::max)(cp.currUnion.x1, rc.x1);
                        cp.currUnion.y1 = (std::max)(cp.currUnion.y1, rc.y1);
                        // Merge overlapping mover rects; keep up to kMaxCascadeMoverRects disjoint rects before collapsing to union.
                        bool merged = false;
                        for (u32 ri = 0; ri < cp.currRectCount; ++ri)
                        {
                            auto& e = cp.currRects[ri];
                            if (rc.x0 <= e.x1 && rc.x1 >= e.x0 && rc.y0 <= e.y1 && rc.y1 >= e.y0)
                            {
                                e.x0 = (std::min)(e.x0, rc.x0); e.y0 = (std::min)(e.y0, rc.y0);
                                e.x1 = (std::max)(e.x1, rc.x1); e.y1 = (std::max)(e.y1, rc.y1);
                                merged = true;
                                break;
                            }
                        }
                        if (!merged)
                        {
                            if (cp.currRectCount < ViewportState::kMaxCascadeMoverRects)
                            {
                                cp.currRects[cp.currRectCount++] = rc;
                            }
                            else
                            {
                                cp.currRectCount = 1;
                                cp.currRects[0]  = cp.currUnion;
                            }
                        }
                    }
                }

                // Build per-cascade execution plans and CullCS viewFlags.
                const auto rectArea = [](const ViewportState::CascadeRect* r, u32 n) -> u64 {
                    u64 a = 0;
                    for (u32 i = 0; i < n; ++i) a += u64{ r[i].x1 - r[i].x0 } * u64{ r[i].y1 - r[i].y0 };
                    return a;
                };
                const u64 copyBudgetTexels = staticCasterCount >= 100u ? (u64{ staticCasterCount } * 2000ull) : 0ull;
                u32 cachedCount = 0, rebuiltCount = 0;
                for (u32 c = 0; c < cascadeCount; ++c)
                {
                    auto& entry = vp.cascadeCache[c];
                    CascadePlan& cp = cascadePlans[c];
                    const u32 qx = (c & 1u) * res, qy = (c >> 1u) * res;
                    const bool hasMovers = cp.currRectCount > 0;
                    if (hasMovers)
                    {
                        const u64 currTexels = (std::min)(rectArea(cp.currRects.data(), cp.currRectCount), u64{ res } * res);
                        const u64 prevTexels = (!rebuilding[c] && !entry.staticInAtlasOnly)
                            ? (std::min)(rectArea(entry.prevMoverRects.data(), entry.prevMoverRectCount), u64{ res } * res) : 0ull;
                        // If restoring dirty mover rects costs more bandwidth than drawing the static casters directly, render all directly.
                        if ((std::max)(currTexels, prevTexels) > copyBudgetTexels)
                        {
                            cp.action                = CascadeAction::RenderAll;
                            cull.viewFlags[1 + c]    = kCullShadowOnly | kCullSubTexel;
                            anyCascadeCull           = true;
                            anyCascadeMainPass       = true;
                            anyCascadeTerrainRebuild = true;
                            ++rebuiltCount;
                            continue;
                        }
                    }
                    if (!rebuilding[c])
                    {
                        ++cachedCount;
                        if (!hasMovers)
                        {
                            cull.viewFlags[1 + c] = kCullShadowOnly | kCullSkip;
                            if (entry.prevMoverRectCount == 0)
                            {
                                cp.action = CascadeAction::Reuse;
                            }
                            else
                            {
                                cp.action         = CascadeAction::Restore;
                                cp.copyFromStatic = true;
                                cp.copyRectCount  = entry.prevMoverRectCount;
                                cp.copyRects      = entry.prevMoverRects;
                                anyCascadeCopyFromStatic = true;
                                anyCascadeMainPass       = true;
                            }
                        }
                        else
                        {
                            cp.action             = CascadeAction::DynamicOnly;
                            cull.viewFlags[1 + c] = kCullShadowOnly | kCullDynamicOnly | kCullSubTexel;
                            anyCascadeCull        = true;
                            anyCascadeMainPass    = true;
                            if (entry.staticInAtlasOnly)
                            {
                                cp.backupStatic      = true;
                                anyCascadeStaticPass = true;
                            }
                            else if (entry.prevMoverRectCount > 0)
                            {
                                cp.copyFromStatic = true;
                                cp.copyRectCount  = entry.prevMoverRectCount;
                                cp.copyRects      = entry.prevMoverRects;
                                anyCascadeCopyFromStatic = true;
                            }
                        }
                    }
                    else
                    {
                        ++rebuiltCount;
                        anyCascadeCull           = true;
                        anyCascadeMainPass       = true;
                        anyCascadeTerrainRebuild = true;
                        if (!hasMovers)
                        {
                            cp.action             = CascadeAction::RebuildDirect;
                            cull.viewFlags[1 + c] = kCullShadowOnly | kCullStaticOnly | kCullSubTexel;
                        }
                        else
                        {
                            cp.action                = CascadeAction::RebuildSplit;
                            cull.viewFlags[1 + c]    = kCullShadowOnly | kCullSplit | kCullSubTexel;
                            cp.copyFromStatic        = true;
                            cp.copyRectCount         = 1;
                            cp.copyRects[0]          = { qx, qy, qx + res, qy + res };
                            anyCascadeSplit          = true;
                            anyCascadeStaticPass     = true;
                            anyCascadeCopyFromStatic = true;
                        }
                    }
                }
                if (!anyCascadeCull) cull.viewCount = 1u;  // skip shadow thread groups in CullCS completely
                vp.cascadeStaticLayout = hashCombine(visibilityLayout, biomeLayout);
                if (isPrimary)
                {
                    m_stats.cascadesCached  = cachedCount;
                    m_stats.cascadesRebuilt = rebuiltCount;
                    for (u32 c = 0; c < cascadeCount; ++c) m_stats.cascadeCopies += (cascadePlans[c].copyFromStatic ? 1u : 0u) + (cascadePlans[c].backupStatic ? 1u : 0u);
                }
            }
        }
        if (isPrimary) m_stats.cascades = cascadeCount;

        // T11.1
        detail::TerrainFrame terrain{};
        detail::GroundDeform::Frame deform{};
        if (settings.largeTerrain && m_terrain->ready(useMeshlets))
        {
            if (settings.groundDeform && useMeshlets && !view.orthographic)  // T11.6
                deform = m_deform->beginView(scene, *m_terrain, viewportId, isPrimary, view.position, renderOrigin, settings.surfaceLayers ? (std::max)(settings.snowAmount, weather.snowCover) : 0.0f, std::clamp(view.deltaTime, 0.0f, 0.25f));
            terrain = m_terrain->beginView(viewportId, groundEye, renderOrigin, terrainFocalPx, &cull.planes[0], view.cameraCut || settings.deterministic, view.deltaTime, deform.viewSrv);
            deform.active = deform.active && terrain.active;
        }
        if (isPrimary) m_stats.groundStamps = deform.active ? m_deform->stamps() : 0u;
        if (isPrimary) m_stats.terrain = m_terrain->stats();
        cb.terrainSrv[0] = terrain.active ? terrain.viewSrv : kInvalidIndex;
        cb.terrainSrv[1] = terrain.active && m_terrain->vt() ? m_terrain->vt()->viewSrv(renderOrigin) : kInvalidIndex;  // T11.2
        cb.terrainSrv[2] = kInvalidIndex;
        cb.terrainSrv[3] = imp.biomeRecordSrv;  // T11.3
        const std::span<const u8> cullBytes{ reinterpret_cast<const u8*>(&cull), sizeof(cull) };

        const u32 instanceCount = (std::max)(static_cast<u32>(instances.size()), 1u);
        cull.instanceCount = static_cast<u32>(instances.size());
        cull.maxPerView    = instanceCount;

        // T10.3: per-viewport cut table (16 B per instance) and cut list (16 header uints + entries). They
        // are persistent so their SRVs can sit in the view constants that every meshlet shader reads.
        const bool clusterLodActive = clusterLodOn && clusterInstances > 0;
        if (isPrimary)
        {
            m_stats.clusterLod       = clusterLodActive;
            m_stats.clusterInstances = clusterInstances;
            m_stats.clusterTau       = clusterTau;
            m_stats.foliageTau       = foliageTau;
            m_stats.clusterView      = m_cutView;
        }
        cb.clusterLod[0] = cb.clusterLod[1] = cb.clusterLod[2] = kInvalidIndex;
        cb.clusterLod[3] = 0;
        cb.clusterStream[0] = tables.clusterPoolSrv;
        cb.clusterStream[1] = tables.clusterPageTableSrv;
        cb.clusterStream[2] = cb.clusterStream[3] = 0;
        for (u32 i = 0; i < 4; ++i) cb.impostorSrv[i] = imp.srv[i];
        cb.impostorParams = Vec4(imp.swapScale, settings.impostorFade ? detail::kImpostorFadeStart : 0.9999f, taa ? 1.0f : 0.0f, imp.focalPx);
        cb.foliageNearFade = view.foliageNearFade;
        if (clusterLodActive)
        {
            auto ensureRaw = [&](BufferHandle& h, u64 bytes, const char* name) {
                if (h.isValid() && m_device.get(h).desc.size >= bytes) return;
                if (h.isValid()) m_device.destroy(h);
                u64 cap = 64 * 1024;
                while (cap < bytes) cap *= 2;
                BufferDesc bd{};
                bd.size   = cap;
                bd.stride = 0;
                bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                bd.name   = name;
                h = m_device.createBuffer(bd);
            };
            // Cuts are mostly far smaller than level 0; an overflow (GPU counter) doubles the list.
            u64 cap = (std::max<u64>)(vp.clusterCutCap, clusterCutNeed + 4096);
            if (isPrimary && m_gpuCounters[13] > 0 && vp.clusterCutCap > 0) cap = (std::max<u64>)(cap, u64{ vp.clusterCutCap } * 2);
            cap = (std::min<u64>)(cap, 64ull << 20);  // 256 MiB
            vp.clusterCutCap = static_cast<u32>(cap);
            ensureRaw(vp.clusterTable, u64{ instanceCount } * 16, "ClusterLod.Table");
            ensureRaw(vp.clusterCut, (cap + 16) * 4, "ClusterLod.Cut");
            cb.clusterLod[0] = m_device.get(vp.clusterTable).srv;
            cb.clusterLod[1] = m_device.get(vp.clusterCut).srv;
            cb.clusterLod[2] = tables.dagClusterSrv;
        }

        // ---- clustered lighting grid -----------------------------------------------------------
        const u32 dimX = (width + kClusterTile - 1) / kClusterTile, dimY = (height + kClusterTile - 1) / kClusterTile;
        const u32 clusterCount = dimX * dimY * kClusterSlices;
        const f32 logRange = std::log(kClusterFar / kClusterNear);
        if (isPrimary) m_stats.clusters = clusterCount;

        if (isPrimary && !settings.deterministic)
        {
            m_animTime += (std::max)(view.deltaTime, 0.0f);
        }
        cb.viewProj          = viewProj;
        cb.invViewProj       = viewProj.inverse();
        const f32 shaderTime = scene.playTime() > 0.0 ? static_cast<f32>(scene.playTime()) : m_animTime;
        cb.cameraPos         = Vec4(camPos, shaderTime);
        {
            // T10.1: shader patterns tied to absolute positions use rel + worldTile (4096 m periodic), the foliage wind
            // phase gets the origin's share (ApplyFoliageWind), fog noise the origin in noise cells (64^3 tile = 4 cells).
            const auto wrap = [](f64 v, f64 p) { return static_cast<f32>(v - p * std::floor(v / p)); };
            cb.worldTile = Vec4(wrap(renderOrigin.x, 4096.0), wrap(renderOrigin.y, 4096.0), wrap(renderOrigin.z, 4096.0),
                                wrap(renderOrigin.x * 0.73 + renderOrigin.z * 0.59, 20.0 * 3.14159265358979323846));  // 20 pi: the shader also uses 2.3x and 0.8x the phase
            constexpr f64 kTau = 2.0 * 3.14159265358979323846;
            cb.patternPhase = Vec4(wrap(renderOrigin.x * 0.6, kTau), wrap(renderOrigin.x * 0.9, kTau), wrap(renderOrigin.z * 0.9, kTau), 0.0f);
            cb.originXZ = Vec4(wrap(renderOrigin.x, 10.0), wrap(renderOrigin.z, 10.0), static_cast<f32>(renderOrigin.x), static_cast<f32>(renderOrigin.z));
            cb.fogNoiseOrigin[0] = Vec4(wrap(renderOrigin.x * 0.11, 4.0), wrap(renderOrigin.y * 0.11, 4.0), wrap(renderOrigin.z * 0.11, 4.0), 0.0f);
        }
        cb.cameraForward     = Vec4(view.forward.normalized(), view.nearPlane);
        const f32 windHeading = env.cloudWindHeading * kDegToRad, windStrength = std::clamp(env.cloudWindSpeed / 12.0f, 0.0f, 3.0f);
        cb.treeWind = Vec4(std::cos(windHeading), std::sin(windHeading), settings.treeWind ? windStrength : 0.0f, (std::max)(view.clear, 0.0f));  // T11.5, T25.7
        m_air->fillView(cb);  // T26.3
        if (isPrimary && settings.sharedAir) m_air->addPass(graph, cb);
        // T11.4: grass grows on the large terrain, so it follows its view.
        detail::GrassSystem::Frame grass{};
        if (settings.grass && useMeshlets && terrain.active && !view.orthographic)
        {
            m_grass->setQuality(std::clamp(settings.grassDensity, 0.0f, 1.0f), std::clamp(settings.grassDistance, 0.25f, 2.0f));
            grass = m_grass->beginView(scene, *m_terrain, viewportId, isPrimary, view.position, renderOrigin, terrainFocalPx, shaderTime, std::clamp(view.deltaTime, 1e-4f, 0.25f),
                                       Vec2(std::cos(windHeading), std::sin(windHeading)), windStrength);
        }
        if (isPrimary) m_stats.grass = grass.active ? m_grass->stats() : GrassStats{};
        cb.grassSrv[0] = grass.active ? grass.viewSrv : kInvalidIndex;
        // T13.3
        detail::FurSystem::Frame fur{};
        if (furOn || coatOn)
            fur = m_fur->beginView(furSources, viewportId, isPrimary, settings.deterministic, view.cameraCut, viewProj, view.projection.m._22, width, height, std::clamp(settings.furMinPixels, 0.1f, 4.0f), shaderTime, view.deltaTime, renderOrigin, settings.furSimulation,
                                   Vec2(std::cos(windHeading), std::sin(windHeading)), windStrength);
        if (isPrimary) m_stats.fur = fur.active ? m_fur->stats() : FurStats{};
        if (isPrimary) m_stats.fur.coats = furCoats;
        cb.grassSrv[1] = fur.viewSrv;
        cb.grassSrv[2] = fur.active ? static_cast<u32>(fur.items.size()) : 0u;
        cb.grassSrv[3] = fur.active ? fur.drawnSrv : kInvalidIndex;
        cb.sunDirection      = Vec4(sunDir.normalized(), hasSun ? 1.0f : 0.0f);
        cb.sunColor          = Vec4(sunColor * directFade, cascadeCount > 0 ? 1.0f : 0.0f);
        cb.trueSun           = Vec4(trueSun.normalized(), moonIsMain ? 1.0f : 0.0f);
        cb.moonDisk          = Vec4(moonDisk, 0.0f);
        cb.nightSky          = Vec4(nightSky, settings.nightLight ? settings.minLuminance : 0.0f);
        cb.moonDirection     = Vec4(moonDir, timeOfDayActive ? (std::max)(moonLit, 1e-3f) : 0.0f);
        cb.moonColor         = Vec4(moonColor, settings.volumetricClouds ? std::clamp(env.cloudCoverage * env.cloudShadowStrength, 0.0f, 1.0f) * 0.8f : 0.0f);
        cb.skyZenith         = Vec4(env.skyZenith, env.ambientIntensity);
        cb.skyHorizon        = Vec4(env.skyHorizon, std::exp2(env.exposureEV));
        cb.groundColor       = Vec4(env.ground, env.fogDensity);
        cb.fogColor          = Vec4(env.fogColor, 0.0f);
        cb.viewport          = { static_cast<f32>(width), static_cast<f32>(height) };
        cb.invViewport       = { 1.0f / width, 1.0f / height };
        cb.instanceSrv       = instanceSrv;
        cb.meshSrv           = tables.meshTableSrv;
        cb.materialSrv       = tables.materialTableSrv;
        cb.vertexSrv         = m_device.get(m_assets.vertexBuffer()).srv;
        cb.lightSrv          = lightSrv;
        cb.lightPatterns     = lightPatterns.empty() ? kInvalidIndex : m_device.uploadFrameStructured(lightPatterns.data(), static_cast<u32>(lightPatterns.size()));
        cb.pixelAngle        = 2.0f / (std::max)(std::abs(view.projection.m._22) * static_cast<f32>(height), 1e-3f);
        cb.lightCount        = localLightCount;
        cb.manyLightCount    = static_cast<u32>(lights.size());
        cb.lightGridSrv      = kInvalidIndex;  // patched in the passes that read the grid
        cb.lightListSrv      = kInvalidIndex;
        cb.restirSurfaceUav  = kInvalidIndex;
        cb.restirAlbedoUav   = kInvalidIndex;
        cb.reflSurfaceUav    = kInvalidIndex;
        cb.reflFactorUav     = kInvalidIndex;
        cb.ltcMatrixSrv      = m_device.get(m_ltcMatrix).srv;
        cb.ltcMagnitudeSrv   = m_device.get(m_ltcMagnitude).srv;
        cb.shadingTileSrv    = kInvalidIndex;  // T15.4
        if (areaSources) cb.manyLightFlags |= 4u;
        if (!areaLightIndex.empty()) cb.manyLightFlags |= 8u;
        cb.decalSrv          = decalSrv;
        cb.contactShadowSrv  = kInvalidIndex;
        cb.contactDepthSrv   = kInvalidIndex;
        cb.ddgiProbeSrv      = kInvalidIndex;
        cb.decalCount        = static_cast<u32>(decals.size());
        cb.localShadowViewSrv = localShadowViewSrv;
        cb.surfaceLayers     = settings.surfaceLayers
            ? Vec4{ (std::max)(settings.snowAmount, weather.snowCover), (std::max)(settings.dustAmount, weather.dustCover), settings.mossAmount, settings.detailStrength }
            : Vec4{ 0.0f, 0.0f, 0.0f, 0.0f };
        // ---- T26.1 ----
        cb.coverTint = Vec4(weather.dustCover > 0.0f ? weather.dustColor : Vec3{ 0.42f, 0.36f, 0.28f }, weather.snowCover > 0.0f || weather.dustCover > 0.0f ? 1.0f : 0.0f);
        cb.flash = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        cb.flashColor = Vec4(0.0f, 0.0f, 0.0f, 0.0f);
        if (strike)
        {
            const f32 wide = strike->bolt ? 700.0f : 1100.0f;
            cb.flash = Vec4(rel(strike->foot + DVec3{ 0.0, strike->top + 250.0, 0.0 }), 1.0f / (wide * wide));
            cb.flashColor = Vec4(weather.lightningColor * (strikePower * 0.55f * strike->light()), strikeIndex != kInvalidIndex ? 1.0f : 0.0f);
        }
        const f32 darkness = std::clamp((-trueSun.y - 0.02f) / 0.15f, 0.0f, 1.0f);
        const f32 aurora = weather.active && settings.aurora && timeOfDayActive && !view.orthographic ? weather.aurora * darkness * darkness * (3.0f - 2.0f * darkness) * strikePower * 0.045f : 0.0f;
        cb.aurora    = Vec4(weather.auroraColor * aurora, aurora > 0.0f ? 1.0f : 0.0f);
        cb.auroraTop = Vec4(weather.auroraTop * aurora, std::fmod(weather.weatherClock, 65536.0f));
        cb.greyLight = detail::WeatherSystem::greyLight(weather);
        cb.shadowAtlasSrv    = kInvalidIndex;  // patched in the forward pass once the atlas exists
        cb.debugMode         = static_cast<u32>(settings.debugView);
        cb.cascadeResolution = res;
        cb.cascadeCount      = (std::max)(cascadeCount, 1u);
        cb.selectedEntity    = overlay ? overlay->selectedEntity : 0;
        cb.frameIndex        = static_cast<u32>(m_device.frameIndex());
        cb.viewProjNoJitter  = viewProjNoJitter;
        cb.prevViewProj      = prevViewProj;
        cb.view              = viewMat;
        cb.jitter            = Vec4(jx, jy, view.projection.m._11, view.projection.m._22);
        cb.clusterParams     = Vec4(kClusterSlices / logRange, -static_cast<f32>(kClusterSlices) * std::log(kClusterNear) / logRange, kClusterNear, kClusterFar);
        cb.clusterDimX       = dimX;
        cb.clusterDimY       = dimY;
        cb.clusterDimZ       = kClusterSlices;
        cb.clusterTileSize   = kClusterTile;
        cb.clusterGridSrv    = kInvalidIndex;  // patched in the forward pass
        cb.clusterIndexSrv   = kInvalidIndex;
        cb.maxLightsPerCluster = kMaxLightsPerCluster;
        const bool sssEnabled = settings.subsurfaceScattering && settings.extendedBrdf && (settings.debugView == DebugView::Lit);
        const bool sssPassActive = sssEnabled && usesSssMaterial && !view.orthographic &&
                                   m_device.pipelines().get(m_sssHorizontal) != nullptr &&
                                   m_device.pipelines().get(m_sssVertical) != nullptr &&
                                   (useMeshlets || (m_device.pipelines().get(m_forwardSss) != nullptr && m_device.pipelines().get(m_skySss) != nullptr));
        if (isPrimary)
        {
            m_stats.meshletPath          = useMeshlets;
            m_stats.extendedBrdf         = settings.extendedBrdf;
            m_stats.subsurfaceScattering = sssPassActive;
        }
        cb.meshletSrv         = tables.meshletSrv;
        cb.meshletVertexSrv   = tables.meshletVertexSrv;
        cb.meshletTriangleSrv = tables.meshletTriangleSrv;
        cb.meshletFlags       = ((settings.coneCulling && !view.orthographic) ? 1u : 0u) |
                                (view.orthographic ? 2u : 0u) |
                                (settings.extendedBrdf ? 4u : 0u) |
                                (sssEnabled ? 8u : 0u) |
                                (settings.parallaxOcclusion ? 16u : 0u) |
                                (settings.skinShading ? 32u : 0u) |
                                (settings.eyeShading ? 64u : 0u) |
                                (settings.specularAA ? 128u : 0u) |
                                (settings.terrainAntiTiling ? 256u : 0u) |
                                (settings.fastFoliageGi ? 512u : 0u);
        cb.sssDiffuseUav      = kInvalidIndex;
        cb.sssMaskUav         = kInvalidIndex;
        cb.sssAlbedoUav       = kInvalidIndex;
        cb.sssFlags           = sssPassActive ? 1u : 0u;
        cb.streamResidencySrv = tables.streamResidencySrv;
        cb.streamTileSrv      = tables.streamTileSrv;
        cb.streamFeedbackUav  = kInvalidIndex;
        cb.tlasSrv            = kInvalidIndex;
        cb.indexSrv           = m_device.get(m_assets.indexBuffer()).srv;
        cb.ddgiIrradianceSrv  = kInvalidIndex;
        cb.giSrv              = kInvalidIndex;
        cb.ddgiVisibilitySrv  = kInvalidIndex;
        cb.rtReflectionSrv    = kInvalidIndex;
        const f32 ddgiSpacing = std::clamp(settings.ddgiSpacing, 0.75f, 16.0f);
        if (std::abs(ddgiSpacing - m_ddgiLastSpacing) > 1e-3f)
        {
            m_ddgiLastSpacing = ddgiSpacing;
            m_ddgiReset = true;
        }
        // The probe grids follow the primary camera in whole-cell steps (toroidal storage, see
        // DdgiCommon.hlsli); every other viewport reuses the primary grids. T9.5: cascade c has the same
        // probe dims at 3^c times the spacing, so it always contains cascade c - 1 with a margin.
        const u32 ddgiCascades = settings.ddgiCascades ? kDdgiMaxCascades : 1u;
        f32 cascadeSpacing = ddgiSpacing;
        const DVec3 middle = view.position + DVec3(view.forward * view.clear);  // T25.7
        for (u32 c = 0; c < kDdgiMaxCascades; ++c, cascadeSpacing *= 3.0f)
        {
            const i32 dims[3] = { static_cast<i32>(kDdgiDimX), static_cast<i32>(kDdgiDimY), static_cast<i32>(kDdgiDimZ) };
            auto& cell = m_ddgiCascade[c].cell;
            if (isPrimary)
            {
                cell = { static_cast<i32>(std::floor(middle.x / cascadeSpacing)) - dims[0] / 2,  // T10.1: absolute, in double
                         static_cast<i32>(std::floor(middle.y / cascadeSpacing)) - 2,
                         static_cast<i32>(std::floor(middle.z / cascadeSpacing)) - dims[2] / 2 };
            }
            const Vec3 origin = rel(DVec3(cell[0], cell[1], cell[2]) * static_cast<f64>(cascadeSpacing));  // T10.1: world-anchored grid, uploaded relative
            cb.ddgiCascadeOrigin[c] = Vec4(origin, cascadeSpacing);
            for (int k = 0; k < 3; ++k) cb.ddgiCascadeScroll[c][k] = ((cell[k] % dims[k]) + dims[k]) % dims[k];
            if (isPrimary)
            {
                m_stats.ddgiCascadeOrigin[c]  = (DVec3(cell[0], cell[1], cell[2]) * static_cast<f64>(cascadeSpacing)).toFloat();  // absolute (editor probe display)
                m_stats.ddgiCascadeSpacing[c] = cascadeSpacing;
            }
        }
        for (int k = 0; k < 3; ++k) cb.ddgiScroll[k] = cb.ddgiCascadeScroll[0][k];
        cb.ddgiOrigin            = cb.ddgiCascadeOrigin[0];
        cb.ddgiCascades          = ddgiCascades;
        if (isPrimary)
        {
            m_stats.ddgiOrigin  = m_stats.ddgiCascadeOrigin[0];
            m_stats.ddgiSpacing = ddgiSpacing;
            m_stats.ddgiDims[0] = kDdgiDimX;
            m_stats.ddgiDims[1] = kDdgiDimY;
            m_stats.ddgiDims[2] = kDdgiDimZ;
        }
        cb.ddgiDims[0]           = kDdgiDimX;
        cb.ddgiDims[1]           = kDdgiDimY;
        cb.ddgiDims[2]           = kDdgiDimZ;
        cb.ddgiDims[3]           = 0;
        cb.ddgiIntensity         = std::clamp(settings.ddgiIntensity, 0.0f, 4.0f);
        cb.rtReflectionStrength  = std::clamp(settings.rtReflectionStrength, 0.0f, 1.0f);
        cb.terrainHorizonSrv     = m_horizonValid && settings.terrainHorizonShadow ? m_device.get(m_horizonTex).srv : kInvalidIndex;
        cb.terrainHorizon        = Vec4(static_cast<f32>(m_horizonPlacement.x - renderOrigin.x), static_cast<f32>(m_horizonPlacement.y - renderOrigin.z), m_horizonPlacement.z, m_horizonPlacement.w);
        // T9.5: occludes the sky light past the last DDGI cascade (only maintained while cascades are on)
        cb.terrainSkyVisSrv      = m_skyVisValid && settings.ddgi && settings.ddgiCascades ? m_device.get(m_skyVisTex).srv : kInvalidIndex;
        cb.terrainSkyVis         = Vec4(static_cast<f32>(m_skyVisPlacement.x - renderOrigin.x), static_cast<f32>(m_skyVisPlacement.y - renderOrigin.z), m_skyVisPlacement.z, m_skyVisPlacement.w);

        // ---- physical atmosphere, volumetric fog & GTAO constants ---------------------------
        {
            m_atmosphere->setCloudShadowFar(settings.cloudShadowFar);
            m_atmosphere->setFogQuality(settings.fogQuality);
            m_atmosphere->setFogAmortize(settings.fogTemporalAmortize);
            // T7.5/T19.4: adaptive queue for the async atmosphere passes. The coverage rule only
            // sees the meshlet path (its visibility pass counts the geometry). In the forward path
            // the atmosphere passes are declared after every graphics pass, so their cross-queue
            // join can never overlap anything and async is a pure loss there (measured on the
            // forward bench); the forward path therefore resolves to the graphics queue.
            const bool forwardPath = !useMeshlets;
            m_atmosphere->setAsync(!(settings.adaptiveCloudQueue && (m_cloudsOnGraphics || forwardPath)));
            const bool hasParticleFog = settings.particleFog && m_particles && m_particles->hasFogInjectingEmitters(scene, settings.rivers);
            Vec3 sunAtCamera = m_atmosphere->setupView(cb, env, settings.atmosphere && env.physicalSky, settings.volumetricFog && env.volumetricFog,
                                                             settings.volumetricClouds, settings.cirrus, hasSun, sunDir.normalized(), sunColor, camPos, renderOrigin, shaderTime, viewportId,
                                                             !view.orthographic, view.cameraCut, hasParticleFog);
            sunAtCamera  = Vec3::lerp(sunAtCamera, Vec3(cb.greyLight.x, cb.greyLight.y, cb.greyLight.z) * (sunAtCamera.x * 0.2126f + sunAtCamera.y * 0.7152f + sunAtCamera.z * 0.0722f), cb.greyLight.w);
            cb.sunColor  = Vec4(sunAtCamera * directFade, cb.sunColor.w);
            if (timeOfDayActive && (cb.atmoFlags & detail::kAtmoPhysicalSky) != 0u) cb.atmoFlags |= detail::kAtmoStars;
            if (weather.active && weather.transitioning && (cb.atmoFlags & detail::kAtmoPhysicalSky) != 0u) cb.atmoFlags |= detail::kAtmoWeatherFlow;
            detail::WeatherSystem::fillViewConstants(cb, weather, settings, kInvalidIndex, kInvalidIndex, Vec4(0.0f, 0.0f, 1.0f, 0.0f), RainOcclusionView::kDepthRange);
            if (settings.cloudBilateral) cb.atmoFlags |= detail::kAtmoCloudBilateral;
            if (settings.cloudFlyThrough)
            {
                cb.atmoFlags |= detail::kAtmoCloudFlyThrough;
                // aerial perspective out to the horizon distance sqrt(2 R h): 32 km up to ~80 m, ~390 km at 12 km
                cb.atmoParams.w = std::clamp(std::sqrt(2.0f * cb.atmoParams.x * cb.atmoParams.z), cb.atmoParams.w, 1000.0f);
            }
            // T7.9: local fog volumes (world -> unit box/sphere), and the tiling noise texture
            cb.fogVolumeCount = 0;
            cb.fogNoiseSrv    = settings.fogNoiseTexture ? m_atmosphere->fogNoiseSrv() : kInvalidIndex;
            if (settings.fogVolumes && (cb.atmoFlags & detail::kAtmoFogVolume) != 0u)
            {
                auto addVolume=[&](ecs::EntityId, FogVolumeComponent& fv, TransformComponent& t) {
                    if (!fv.enabled || fv.density <= 0.0f || cb.fogVolumeCount >= detail::kMaxFogVolumes) return;
                    const Vec3 e((std::max)(fv.extents.x, 0.01f), (std::max)(fv.extents.y, 0.01f), (std::max)(fv.extents.z, 0.01f));
                    const Mat4 inv = (Mat4::scale(e) * relWorld(t)).inverse();
                    Vec4* v = &cb.fogVolumes[cb.fogVolumeCount++ * 5];
                    for (u32 c = 0; c < 3; ++c) v[c] = Vec4(inv.m.m[0][c], inv.m.m[1][c], inv.m.m[2][c], inv.m.m[3][c]);
                    {
                        const f64 s = fv.noiseScale > 0.0f ? 1.0f / fv.noiseScale : 0.0f;  // same float the shader multiplies by
                        const auto wrap4 = [](f64 v) { return static_cast<f32>(v - 4.0 * std::floor(v / 4.0)); };
                        cb.fogNoiseOrigin[cb.fogVolumeCount] = Vec4(wrap4(renderOrigin.x * s), wrap4(renderOrigin.y * s), wrap4(renderOrigin.z * s), 0.0f);
                    }
                    v[3] = Vec4(fv.density, std::clamp(fv.falloff, 0.001f, 1.0f), fv.noiseScale > 0.0f ? 1.0f / fv.noiseScale : 0.0f,
                                std::clamp(fv.noiseAmount, 0.0f, 1.0f));
                    v[4] = Vec4(fv.albedo, fv.shape == FogVolumeShape::Sphere ? 1.0f : 0.0f);
                };
                reg.each<FogVolumeComponent,TransformComponent>(addVolume);
                if (settings.rivers) eachWaterfall(scene,[&](ecs::EntityId id,TransformComponent& foot,float span) {
                    FogVolumeComponent mist{};
                    mist.shape=FogVolumeShape::Sphere;
                    mist.extents={span*0.55f,2.4f,3.8f};
                    mist.density=0.86f;
                    mist.falloff=0.85f;
                    mist.noiseScale=1.6f;
                    addVolume(id,mist,foot);
                });
            }
            if (isPrimary) m_stats.fogVolumes = cb.fogVolumeCount;
            cb.deltaTime = std::clamp(view.deltaTime, 1e-4f, 0.25f);
            cb.aoParams  = Vec4(std::clamp(settings.gtaoRadius, 0.05f, 8.0f), std::clamp(settings.gtaoIntensity, 0.1f, 4.0f), cb.skyZenith.w, 0.0f);
        }

        // ---- virtual shadow map frame setup ---------------------------------------------------
        bool vsmReset = false;
        u32 vsmTurned = 0;  // T16.5: bit per level that shows a new direction from this frame on
        u32 vsmMovedSrv = kInvalidIndex;
        if (vsmActive)
        {
            ensureVsm();
            const bool staticLayer = settings.shadowStaticCache && ready(m_vsmCopy);
            const bool sunLevels = hasSun && sunShadows;  // none: only the local lights' pages are maintained
            // Cached pages are only valid for the direction they were rendered with, so the maps keep it until the sun is
            // 0.08 degrees off (the moon, whose shadows are faint: 0.16), then its pages are rendered again.
            const Vec3 sunNow = sunLevels ? (-sunDir).normalized() : Vec3(0, -1, 0);  // direction the light travels
            const f64 coarsePage = static_cast<f64>(kVsmLevel0Extent) * static_cast<f64>(1u << (kVsmLevels - 1)) / 128.0;
            // T10.1: light space in double; shaders see it minus an anchor (xy whole coarsest-level pages, z the
            // snapped depth centre), and add the anchor back as integer pages (VsmCommon.hlsli), so tags stay absolute.
            struct LightSpace { Mat4 matrix; Vec4 camera; DVec3 anchor; f32 zCenter; i32 pageX, pageY; };
            const auto lightSpace = [&](const Vec3& dir, const DVec3* sharedAnchor, f32 lastCenter) {
                const Vec3 up = std::fabs(dir.y) > 0.99f ? Vec3(0, 0, 1) : Vec3(0, 1, 0);
                const Mat4 rotation(DirectX::XMMatrixLookToLH(DirectX::XMVectorZero(), dir.toXM(), up.toXM()));
                const DVec3 camera = rotation.transformVectorD(view.position + DVec3(view.forward * view.clear));
                LightSpace l{};
                l.zCenter = !m_vsmNeedsReset && std::fabs(camera.z - lastCenter) <= kVsmDepthSlack ? lastCenter : static_cast<f32>(std::round(camera.z / 256.0) * 256.0);
                l.anchor  = settings.cameraRelative ? DVec3(std::round(camera.x / coarsePage) * coarsePage, std::round(camera.y / coarsePage) * coarsePage, l.zCenter) : DVec3{};
                if (sharedAnchor) { l.anchor.x = sharedAnchor->x; l.anchor.y = sharedAnchor->y; }
                l.matrix  = rotation.withTranslation((rotation.transformVectorD(renderOrigin) - l.anchor).toFloat());
                const Vec3 at = (camera - l.anchor).toFloat();
                l.camera  = Vec4(at.x, at.y, 0.0f, 0.0f);
                l.pageX   = static_cast<i32>(std::llround(l.anchor.x / coarsePage));
                l.pageY   = static_cast<i32>(std::llround(l.anchor.y / coarsePage));
                return l;
            };
            constexpr u32 kAllLevels = (1u << kVsmLevels) - 1u;
            const f32 off = Vec3::dot(m_vsmLightDir, sunNow);
            const bool turn = off < (cb.trueSun.w > 0.5f && settings.shadowTurnSpread ? 0.999996f : 0.999999f), forget = m_vsmNeedsReset || sunLevels != m_vsmSunLevels;
            bool turnedNow = false;  // the newest direction is another one than in the last frame
            // T16.5: that was a hitch several times a second under a moving sun. The levels take turns instead, unless the sun jumped (0.3 degrees).
            const bool spread = settings.shadowTurnSpread && settings.cameraRelative && !forget && off > 0.999986f;
            if (forget || (turn && !spread))
            {
                turnedNow = turn || forget;
                if (turnedNow) m_vsmLightDir = sunNow;
                m_vsmOldLevels = 0;
                vsmTurned = kAllLevels;
            }
            else if (turn && m_vsmOldLevels == 0)
            {
                m_vsmOldDir = m_vsmLightDir;
                m_vsmOldZCenter = m_vsmZCenter;
                m_vsmOldLevels = kAllLevels;
                m_vsmTurnFrame = 0;
                m_vsmLightDir = sunNow;
                turnedNow = true;
            }
            if (m_vsmOldLevels != 0 && (turn || (m_vsmTurnFrame++ & 1u) == 0))  // one level every other frame, every frame when the sun is ahead again
            {
                vsmTurned = m_vsmOldLevels & (~m_vsmOldLevels + 1u);
                m_vsmOldLevels &= ~vsmTurned;
            }
            const LightSpace now = lightSpace(m_vsmLightDir, nullptr, m_vsmZCenter);
            LightSpace old{};
            if (m_vsmOldLevels != 0)
            {
                old = lightSpace(m_vsmOldDir, &now.anchor, m_vsmOldZCenter);  // one anchor: the big shading passes have no registers to spare for a second one
                if (old.zCenter != m_vsmOldZCenter) { vsmTurned |= m_vsmOldLevels; m_vsmOldLevels = 0; }  // their depth range moved on
            }
            Mat4 step{};
            if (m_vsmOldLevels != 0)
            {
                step = now.matrix.inverse() * old.matrix;
                f32 most = 0.0f;
                for (u32 r = 0; r < 3; ++r)
                    for (u32 c = 0; c < 3; ++c) { step.m.m[r][c] -= r == c ? 1.0f : 0.0f; most = (std::max)(most, std::fabs(step.m.m[r][c])); }
                step.m.m[3][3] = 0.0f;
                // Under a sun straight above, the maps also turn around it: too far for VsmSelectLevel, so all at once.
                if (most > 0.007f) { vsmTurned |= m_vsmOldLevels; m_vsmOldLevels = 0; }
            }
            const u64 casterLayout = hashCombine(visibilityLayout, biomeCasters);
            const bool ranged = now.zCenter != m_vsmZCenter && !(turnedNow && spread);  // spread: every level is drawn again anyway
            vsmReset = m_vsmNeedsReset || ranged || sunLevels != m_vsmSunLevels || casterLayout != m_vsmLayout ||
                       movedOverflow || staticLayer != m_vsmStaticPool.isValid();
            if (vsmReset) m_vsmOldLevels = 0;
            m_vsmNeedsReset = false;
            m_vsmZCenter    = now.zCenter;
            m_vsmSunLevels  = sunLevels;
            m_vsmLayout     = casterLayout;
            m_vsmAnchor     = now.anchor;
            cb.vsmLight     = now.matrix;
            cb.vsmCamera    = now.camera;
            cb.vsmAnchor[0] = now.pageX;
            cb.vsmAnchor[1] = now.pageY;
            cb.vsmLightOld  = old.matrix;
            cb.vsmTurn      = step;
            cb.vsmCameraOld = old.camera;
            cb.vsmOldLevels[0] = m_vsmOldLevels;
            const f32 zRel = now.zCenter - static_cast<f32>(now.anchor.z);
            cb.vsmParams = Vec4(kVsmLevel0Extent, zRel - kVsmDepthRange, zRel + kVsmDepthRange, sunLevels ? static_cast<f32>(kVsmLevels) : 0.0f);
            cb.vsmFlags  = 1;
            if (staticLayer && !m_vsmStaticPool.isValid())
            {
                TextureDesc td = m_device.get(m_vsmPool).desc;
                td.name = "Vsm.StaticPool";
                m_vsmStaticPool = m_device.createTexture(td);
            }
            if (!staticLayer && m_vsmStaticPool.isValid())
            {
                m_device.destroy(m_vsmStaticPool);
                m_vsmStaticPool = {};
            }
            if (!vsmReset && !movedCasters.empty()) vsmMovedSrv = m_device.uploadFrameStructured(movedCasters.data(), static_cast<u32>(movedCasters.size()));
        }
        else
        {
            if (isPrimary) m_vsmNeedsReset = true;  // cached pages are stale once we stop maintaining them
            cb.vsmPageTableSrv = cb.vsmTagSrv = cb.vsmPoolSrv = kInvalidIndex;
        }

        const RGBuffer vertices = graph.importBuffer(m_assets.vertexBuffer());
        const RGBuffer indices  = graph.importBuffer(m_assets.indexBuffer());

        lap.next("Render: passes");
        // ---- 0. atmosphere LUTs, sky capture + SH sky light, sky-view LUT, aerial perspective --
        const detail::AtmosphereFrame atmo = m_atmosphere->addSkyPasses(graph, cb, isPrimary, viewportId);
        if (isPrimary)
        {
            const auto& as = m_atmosphere->stats();
            m_stats.physicalSky       = as.physicalSky;
            m_stats.aerialPerspective = as.aerialPerspective;
        }

        // ---- 0a. GPU Skeletal Skinning (writes deformed vertices into GeometryPool.Vertices), cloth, bounds of the result ----
        const bool skinning = isPrimary && !skinJobs.empty() && ready(m_skinning) && m_assets.skinWeightBuffer().isValid();
        if (skinning)
        {
            const RGBuffer skinBuf = graph.importBuffer(m_assets.skinWeightBuffer());
            struct SkinPassCB
            {
                u32 srcVertexOffset, dstVertexOffset, skinOffset, vertexCount;
                u32 skinWeightSrv, bonePaletteSrv, vertexUav, freshFrom;
                u32 morphSrv{ kInvalidIndex }, morphWeightSrv{ kInvalidIndex }, skinCount{ 0 }, coatSrv{ kInvalidIndex };
                f32 coatLift{ 0.0f };
                u32 pad[3]{};
            };
            struct SkinData { RGBuffer verts, weights; };
            graph.addPass<SkinData>("GPU Skinning", RGQueue::Graphics,
                [&](RGBuilder& b, SkinData& d) { b.computePass();
                    d.verts   = b.write(vertices, RGAccess::UnorderedAccess);
                    d.weights = b.read(skinBuf);
                },
                [this, cb, skinJobs](const SkinData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_skinning);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 vertUav = ctx.uav(d.verts);
                    const u32 weightSrv = ctx.srv(d.weights);
                    for (const SkinJob& job : skinJobs)
                    {
                        SkinPassCB scb{ job.srcVertexOffset, job.dstVertexOffset, job.skinOffset, job.vertexCount, weightSrv, job.bonePaletteSrv, vertUav, job.freshFrom, job.morphSrv, job.morphWeightSrv, job.skinCount, job.coatSrv, job.coatLift };
                        cmd.setPassConstants(scb);
                        cmd.dispatch((job.skinCount + 63) / 64);
                    }
                    cmd.uavBarrier(ctx.buffer(d.verts).resource.Get());
                });
            if (clothOn)  // T13.5
                m_cloth->addPass(graph, cb, vertices, shaderTime, view.deltaTime, renderOrigin, view.cameraCut, Vec2(cb.treeWind.x, cb.treeWind.y), std::clamp(env.cloudWindSpeed, 0.0f, 36.0f));
            struct BoundsData { RGBuffer verts; };
            graph.addPass<BoundsData>("Skinned Bounds", RGQueue::Graphics,
                [&](RGBuilder& b, BoundsData& d) { b.computePass(); d.verts = b.write(vertices, RGAccess::UnorderedAccess); },
                [this, cb, skinJobs = std::move(skinJobs)](const BoundsData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_skinBounds);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 vertUav = ctx.uav(d.verts);
                    for (const SkinJob& job : skinJobs)
                    {
                        if (job.meshletCount == 0) continue;
                        SkinPassCB scb{ job.firstMeshlet, job.dstVertexOffset + job.vertexCount + (job.vertexCount + 3) / 4, job.meshletCount, job.dstVertexOffset - job.srcVertexOffset, kInvalidIndex, kInvalidIndex, vertUav, 0 };
                        cmd.setPassConstants(scb);
                        cmd.dispatch((job.meshletCount + 31) / 32);
                    }
                });
        }
        if (isPrimary) m_stats.cloth = skinning && clothOn ? m_cloth->stats() : ClothStats{};
        if (isPrimary)
        {
            // Reclaim dynamic vertex slices from deleted/unskinned entities after in-flight frames complete.
            for (auto it = m_skinSlices.begin(); it != m_skinSlices.end();)
            {
                if (it->second.lastFrame + kMaxFramesInFlight < frameIdx)
                {
                    m_assets.freeDynamicVertices(it->second.alloc);
                    it = m_skinSlices.erase(it);
                }
                else ++it;
            }
        }

        // ---- 0. DXR 1.1 BLAS/TLAS + DDGI Global Illumination (once per frame on primary viewport) ----
        const bool ddgiReady = m_rt && m_rt->isSupported() && ready(m_ddgiTrace) && ready(m_ddgiUpdateIrr) && ready(m_ddgiUpdateVis);
        const bool rtReflReady = m_rt && m_rt->isSupported() && ready(m_rtReflectTrace) && ready(m_rtReflectDenoise);
        // T14.1 + T14.2: GPU particle simulation, depth-buffer collisions, 3D curl/vortex, events,
        // top-N particle lights (before LightGrid & Light Clusters), and froxel fog splatting.
        const bool litViewEarly = settings.debugView == DebugView::Lit;
        RGTexture prevSceneDepthNode{};
        const bool needPrevSceneDepth = isPrimary && settings.particleFeatures && litViewEarly && !view.orthographic &&
                                        m_particles && m_particles->hasCollidingEmitters(scene);
        if (needPrevSceneDepth)
        {
            if (!vp.prevSceneDepth.isValid() || vp.prevSceneDepthW != width || vp.prevSceneDepthH != height)
            {
                if (vp.prevSceneDepth.isValid()) m_device.destroy(vp.prevSceneDepth);
                TextureDesc td{};
                td.width  = width;
                td.height = height;
                td.format = DXGI_FORMAT_R32_FLOAT;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name   = "Particles.PrevSceneDepth";
                vp.prevSceneDepth      = m_device.createTexture(td);
                vp.prevSceneDepthW     = width;
                vp.prevSceneDepthH     = height;
                vp.prevSceneDepthValid = false;
            }
            if (view.cameraCut) vp.prevSceneDepthValid = false;
            prevSceneDepthNode = graph.importTexture(vp.prevSceneDepth);
        }
        else if (isPrimary)
        {
            vp.prevSceneDepthValid = false;
        }

        if (isPrimary) m_frameParticleFrame = {};
        if (isPrimary && m_particles && litViewEarly)
        {
            ParticleSimInputs simIn{};
            simIn.assets               = &m_assets;
            simIn.prevDepth            = (prevSceneDepthNode.isValid() && vp.prevSceneDepthValid) ? prevSceneDepthNode : RGTexture{};
            simIn.prevDepthWidth       = width;
            simIn.prevDepthHeight      = height;
            simIn.prevInvViewProj      = prevViewProj.inverse();
            simIn.srcLightSrv          = srcLightSrv;
            simIn.sceneLocalLightCount = sceneLocalLightCount;
            simIn.particleLightSlots   = particleLightSlots;
            simIn.totalLightCount      = static_cast<u32>(lights.size());
            simIn.simulate             = true;
            simIn.deterministic        = settings.deterministic;
            simIn.rivers               = settings.rivers;
            simIn.litParticles         = settings.litParticles;
            simIn.particleFog          = settings.particleFog;
            simIn.fogEnabled           = (cb.atmoFlags & detail::kAtmoFogVolume) != 0u;
            simIn.particleFeatures     = settings.particleFeatures;
            m_frameParticleFrame = m_particles->addSimPasses(graph, scene, renderOrigin, view.deltaTime, cb, simIn);
        }
        const ParticleFrame& particleFrame = m_frameParticleFrame;

        // T9.7: the light grid is per view (camera-centred) and must exist before anything shades a ray hit.
        m_frameLightGrid = {};
        m_frameLightList = {};
        const auto declareLightGrid = [&] {
            if (!manyLights || !m_frameTlas.isValid()) return;
            const detail::LightGridBuffers lg = m_manyLights->addGridPasses(graph, cb, particleFrame.combinedLights);
            m_frameLightGrid = lg.grid;
            m_frameLightList = lg.list;
            cb.manyLightFlags |= 2u;
        };
        if (!isPrimary && (m_frameRoofs[0].isValid() || m_frameRoofs[1].isValid()))  // T7.7: the map around the main camera; outside it every place is wet
        {
            const DVec3 shift = m_rainOcclOrigin - renderOrigin;
            const Vec4 bounds(m_rainOcclBounds.x + static_cast<f32>(shift.x), m_rainOcclBounds.y + static_cast<f32>(shift.z), m_rainOcclBounds.z, m_rainOcclBounds.w + static_cast<f32>(shift.y));
            detail::WeatherSystem::fillViewConstants(cb, weather, settings, m_roofsSrv[0], m_roofsSrv[1], bounds, RainOcclusionView::kDepthRange);
        }
        if (isPrimary)
        {
            m_frameTlas    = {};
            m_frameDdgiIrr = {};
            m_frameDdgiVis = {};
            m_frameDdgiProbe = {};
            m_frameRoofs[0] = m_frameRoofs[1] = {};
            m_roofsSrv[0] = m_roofsSrv[1] = kInvalidIndex;
            // T7.7 Slice 3: 512^2 top-down snapped rain occlusion depth map (dirty-updated only when needed).
            // T26.1: a second one without plants and those who move, for snow and dust: a tree is no roof for its own branches, and nobody
            // takes the snow away from where they stand.
            for (u32 which = 0; which < 2 && m_weather && weather.active; ++which)
            {
                if (!detail::WeatherSystem::needsRoofs(weather, which == 1)) continue;
                detail::RainOcclusionInputs roIn{};
                roIn.clearCountsPso    = m_clearCounts;
                roIn.cullPso           = m_cull;
                roIn.shadowPso         = m_shadow;
                roIn.vertices          = vertices;
                roIn.indices           = indices;
                roIn.indexBufferHandle = m_assets.indexBuffer();
                roIn.instanceCount     = static_cast<u32>(instances.size());
                roIn.visibilityLayout  = hashCombine(visibilityLayout, biomeLayout);
                roIn.castersMoved      = !movedCasters.empty();
                roIn.stays             = which == 1;
                roIn.cameraWorld       = view.position;
                roIn.renderOrigin      = renderOrigin;
                const detail::RainOcclusionFrame ro = m_weather->addOcclusionPass(graph, cb, weather, roIn);
                if (ro.depthTex.isValid())
                {
                    m_frameRoofs[which] = ro.depthTex;
                    m_roofsSrv[which]   = ro.srv;
                    m_rainOcclBounds    = ro.boundsRel;
                    m_rainOcclOrigin    = renderOrigin;
                    detail::WeatherSystem::fillViewConstants(cb, weather, settings, m_roofsSrv[0], m_roofsSrv[1], ro.boundsRel, ro.depthRange);
                    m_stats.rainOcclusionActive = true;
                }
            }
            m_stats.rtSupported = m_rt && m_rt->isSupported();
            if (wantRt && rtInstances.size() > kMaxRtInstances)
            {
                // Over the TLAS budget: keep the instances nearest the camera (in a stable
                // order, so an unchanged selection still lets the TLAS build be skipped).
                const Vec3 eye = camPos;
                auto dist2 = [&](const RtInstanceDesc& r) {
                    const Vec3 p{ r.world.m._41, r.world.m._42, r.world.m._43 };
                    return (p - eye).lengthSq();
                };
                std::nth_element(rtInstances.begin(), rtInstances.begin() + kMaxRtInstances, rtInstances.end(),
                    [&](const RtInstanceDesc& a, const RtInstanceDesc& b) { return dist2(a) < dist2(b); });
                if (!m_rtCapWarned)
                {
                    ACH_LOG_WARN("Raytracing", "{} ray-traced instances exceed the TLAS budget of {}; keeping the nearest.",
                        rtInstances.size(), kMaxRtInstances);
                    m_rtCapWarned = true;
                }
                rtInstances.resize(kMaxRtInstances);
                std::sort(rtInstances.begin(), rtInstances.end(),
                    [](const RtInstanceDesc& a, const RtInstanceDesc& b) { return a.instanceIndex < b.instanceIndex; });
            }
            if (wantRt && !rtInstances.empty())
            {
                RtBuildOptions rtOpt{};
                rtOpt.refit         = settings.characterLod;
                rtOpt.incremental   = settings.incrementalRt;
                rtOpt.originChanged = rtOriginChanged;
                rtOpt.instanceSrv   = instanceSrv;
                m_frameTlas = m_rt->buildPasses(graph, vertices, indices, rtInstances, rtOpt);
                m_prevRtOrigin      = renderOrigin;
                m_prevRtOriginValid = true;
                m_stats.rtBlasCount            = m_rt->blasCount();
                m_stats.rtInstances            = m_rt->tlasInstanceCount();
                m_stats.rtTlasBuilds           = m_rt->tlasBuilds();
                m_stats.rtTlasUpdates          = m_rt->tlasUpdates();
                m_stats.rtTlasSkips            = m_rt->tlasSkips();
                m_stats.rtCompactedBlas        = m_rt->compactedBlasCount();
                m_stats.rtBlasUncompactedBytes = m_rt->blasUncompactedBytes();
                m_stats.rtBlasCompactedBytes   = m_rt->blasCompactedBytes();
                m_stats.rtDynBlasBuilds        = m_rt->dynamicBlasBuilds();
                m_stats.rtDynBlasRefits        = m_rt->dynamicBlasRefits();
                m_stats.rtGpuDescsActive       = m_rt->usedGpuDescsLastFrame();
                m_stats.rtMovedInstances       = m_rt->movedInstancesLastFrame();
            }
            declareLightGrid();
            if (settings.ddgi && ddgiReady && m_frameTlas.isValid())
            {
                ensureDdgi(ddgiCascades);
                const RGTexture irrTex = graph.importTexture(m_ddgiIrradiance);
                const RGTexture visTex = graph.importTexture(m_ddgiVisibility);
                const bool resetDdgi = m_ddgiReset;
                m_ddgiReset = false;

                // T9.4 probe relocation + classification. Turning it on (or any atlas reset) restarts
                // every probe at its grid point, active; the converge frames then trace all probes.
                const bool relocation = settings.ddgiProbeRelocation && ready(m_ddgiProbeUpdate);
                if (relocation && !m_ddgiRelocationLast) m_ddgiProbeReset = true;
                // Either way, refresh every probe for the converge frames (switching off rewrites alpha 1 on Off tiles).
                const bool relocationToggled = relocation != m_ddgiRelocationLast;
                m_ddgiRelocationLast = relocation;
                const bool resetProbes = relocation && (m_ddgiProbeReset || resetDdgi);
                if (relocation) m_ddgiProbeReset = false;
                const RGBuffer probeBuf = relocation ? graph.importBuffer(m_ddgiProbeData) : RGBuffer{};

                // Probe budget: run every probe for a short while after a reset or a change in the
                // instance set, then refresh each cascade round-robin (1/stride of its probes per frame).
                // Moving objects and lights still propagate, at `stride` frames per probe. T9.5: far cascades
                // cover slow, distant light, so they refresh 2x / 4x / 8x less often than the base volume.
                constexpr u32 kDdgiProbeStride[kDdgiMaxCascades] = { 4, 8, 16, 32 };
                const auto probeStride = [&](u32 c) { return (std::max)(1u, static_cast<u32>(std::lround(static_cast<f32>(kDdgiProbeStride[c]) / std::clamp(settings.ddgiRate, 0.25f, 4.0f)))); };
                constexpr u32 kDdgiConvergeFrames = 30, kDdgiFarBoostFrames = 60;
                const bool restart = resetDdgi || resetProbes || relocationToggled;
                const bool layoutChanged = m_rt->layoutChanged();
                if (layoutChanged) m_ddgiFarBoost = kDdgiFarBoostFrames;
                struct CascadeDispatch { u32 groups, stride, phase, delta[3]; };
                std::array<CascadeDispatch, kDdgiMaxCascades> disp{};
                u32 probesTraced = 0;
                for (u32 c = 0; c < ddgiCascades; ++c)
                {
                    DdgiCascade& dc = m_ddgiCascade[c];
                    if (restart || (c == 0 && layoutChanged)) dc.fullFrames = kDdgiConvergeFrames;
                    // Scrolled grid: probes that entered the volume are reset; trace every probe this frame.
                    const i32 delta[3] = { dc.cell[0] - dc.prevCell[0], dc.cell[1] - dc.prevCell[1], dc.cell[2] - dc.prevCell[2] };
                    const bool scrolled = !resetDdgi && (delta[0] != 0 || delta[1] != 0 || delta[2] != 0);
                    dc.prevCell = dc.cell;
                    CascadeDispatch& d = disp[c];
                    d.stride = (dc.fullFrames > 0 || scrolled) ? 1u : probeStride(m_ddgiFarBoost > 0 ? 0u : c);
                    if (dc.fullFrames > 0) --dc.fullFrames;
                    d.phase  = d.stride > 1 ? (dc.phase++ % d.stride) : 0u;
                    d.groups = (kDdgiProbes - d.phase + d.stride - 1) / d.stride;
                    for (int k = 0; k < 3; ++k) d.delta[k] = static_cast<u32>(scrolled ? delta[k] : 0);
                    probesTraced += d.groups;
                }
                if (m_ddgiFarBoost > 0) --m_ddgiFarBoost;

                // Pass A: trace 64 rays per probe with inline RayQuery (multi-bounce reads previous irr/vis).
                // T9.4: sleeping probes trace 32 rays, off probes only their 16 fixed rays.
                WorldViewCB traceCb = cb;
                traceCb.ddgiDims[3] = resetDdgi ? 4u : 5u;  // bit0=prev ddgi valid for bounce, bit2=tlas valid
                struct DdgiTraceData { RGBuffer tlas, rays, probe, lightGrid, lightList; RGTexture prevIrr, prevVis; };
                const DdgiTraceData& dt = graph.addPass<DdgiTraceData>("DDGI Ray Trace", RGQueue::Graphics,
                    [&](RGBuilder& b, DdgiTraceData& d) { b.computePass();
                        d.tlas    = b.read(m_frameTlas, RGAccess::AccelerationStructure);
                        d.prevIrr = b.read(irrTex);
                        d.prevVis = b.read(visTex);
                        d.rays    = b.write(b.createBuffer("DDGI.Rays", { u64{ kDdgiProbes } * ddgiCascades * kDdgiRaysPerProbe * 16, 16 }), RGAccess::UnorderedAccess);
                        if (probeBuf.isValid()) d.probe = b.read(probeBuf);
                        if (m_frameLightGrid.isValid())
                        {
                            d.lightGrid = b.read(m_frameLightGrid);
                            d.lightList = b.read(m_frameLightList);
                        }
                        b.read(vertices);
                        b.read(indices);
                        atmo.readSky(b);
                        for (const RGTexture& roofs : m_frameRoofs) if (roofs.isValid()) b.read(roofs);
                    },
                    [this, traceCb, disp, ddgiCascades, resetProbes, relocation](const DdgiTraceData& d, RGContext& ctx) mutable {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_ddgiTrace);
                        if (!cmd.hasValidPipeline()) return;
                        traceCb.tlasSrv           = ctx.srv(d.tlas);
                        traceCb.ddgiIrradianceSrv = ctx.srv(d.prevIrr);
                        traceCb.ddgiVisibilitySrv = ctx.srv(d.prevVis);
                        if (d.lightGrid.isValid())
                        {
                            traceCb.lightGridSrv = ctx.srv(d.lightGrid);
                            traceCb.lightListSrv = ctx.srv(d.lightList);
                        }
                        // Probe data is garbage on a probe reset: the trace (and its bounce lookup) then ignore it.
                        if (d.probe.isValid() && !resetProbes) traceCb.ddgiProbeSrv = ctx.srv(d.probe);
                        cmd.setViewConstants(traceCb);
                        for (u32 c = 0; c < ddgiCascades; ++c)  // disjoint ray ranges: no barrier between cascades
                        {
                            const CascadeDispatch& p = disp[c];
                            const u32 a[10] = { ctx.uav(d.rays), p.stride, p.phase, resetProbes ? 1u : 0u, relocation ? 1u : 0u, p.delta[0], p.delta[1], p.delta[2], 0u, c };
                            cmd.setPushConstants(a, 10);
                            cmd.dispatch(p.groups);
                        }
                    });

                // Pass B: update octahedral irradiance + Chebyshev visibility atlases with border wrap.
                struct DdgiUpdateData { RGBuffer rays, probe; RGTexture irr, vis; };
                const DdgiUpdateData& du = graph.addPass<DdgiUpdateData>("DDGI Atlas Update", RGQueue::Graphics,
                    [&](RGBuilder& b, DdgiUpdateData& d) { b.computePass();
                        d.rays = b.read(dt.rays);
                        d.irr  = b.write(irrTex, RGAccess::UnorderedAccess);
                        d.vis  = b.write(visTex, RGAccess::UnorderedAccess);
                        if (probeBuf.isValid()) d.probe = b.read(probeBuf);
                    },
                    [this, cb, resetFlag = resetDdgi ? 1u : 0u, disp, ddgiCascades, resetProbes](const DdgiUpdateData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        WorldViewCB ucb = cb;
                        if (d.probe.isValid()) ucb.ddgiProbeSrv = ctx.srv(d.probe);  // also tells the shaders relocation is on
                        cmd.setViewConstants(ucb);
                        for (const bool irradiance : { true, false })
                        {
                            cmd.setPipeline(irradiance ? m_ddgiUpdateIrr : m_ddgiUpdateVis);
                            if (!cmd.hasValidPipeline()) continue;
                            for (u32 c = 0; c < ddgiCascades; ++c)
                            {
                                const CascadeDispatch& p = disp[c];
                                const u32 a[10] = { ctx.srv(d.rays), ctx.uav(irradiance ? d.irr : d.vis), resetFlag, p.stride, p.phase,
                                                    p.delta[0], p.delta[1], p.delta[2], resetProbes ? 1u : 0u, c };
                                cmd.setPushConstants(a, 10);
                                cmd.dispatch(p.groups);
                            }
                        }
                    });
                m_frameDdgiIrr      = du.irr;
                m_frameDdgiVis      = du.vis;

                // Pass C (T9.4): relocate + classify the probes traced this frame, then copy the probe
                // data to this frame slot's readback (stats + probe debug view, read kMaxFramesInFlight later).
                if (relocation)
                {
                    struct DdgiProbeUpdateData { RGBuffer rays, probes; };
                    const DdgiProbeUpdateData& pu = graph.addPass<DdgiProbeUpdateData>("DDGI Probe Update", RGQueue::Graphics,
                        [&](RGBuilder& b, DdgiProbeUpdateData& d) { b.computePass();
                            d.rays   = b.read(dt.rays);
                            d.probes = b.write(probeBuf, RGAccess::UnorderedAccess);
                        },
                        [this, cb, disp, ddgiCascades, resetProbes](const DdgiProbeUpdateData& d, RGContext& ctx) {
                            CommandList& cmd = ctx.cmd;
                            cmd.setPipeline(m_ddgiProbeUpdate);
                            if (!cmd.hasValidPipeline()) return;
                            cmd.setViewConstants(cb);
                            for (u32 c = 0; c < ddgiCascades; ++c)
                            {
                                const CascadeDispatch& p = disp[c];
                                const u32 a[10] = { ctx.srv(d.rays), ctx.uav(d.probes), p.stride, p.phase, p.groups,
                                                    p.delta[0], p.delta[1], p.delta[2], resetProbes ? 1u : 0u, c };
                                cmd.setPushConstants(a, 10);
                                cmd.dispatch((p.groups + 63) / 64);
                            }
                        });
                    m_frameDdgiProbe = pu.probes;

                    // Stats and the debug view only: every 8th frame unless the probe view is open.
                    if (settings.ddgiShowProbes || (m_ddgiReadbackTick++ & 7u) == 0)
                    {
                        const RGBuffer probeRb = graph.importBuffer(m_ddgiProbeReadback[statsSlot]);
                        struct DdgiProbeRbData { RGBuffer src, dst; };
                        graph.addPass<DdgiProbeRbData>("DDGI Probe Readback", RGQueue::Graphics,
                            [&](RGBuilder& b, DdgiProbeRbData& d) {
                                d.src = b.read(pu.probes, RGAccess::CopySource);
                                d.dst = b.write(probeRb, RGAccess::CopyDest);
                                b.sideEffect();
                            },
                            [ddgiCascades](const DdgiProbeRbData& d, RGContext& ctx) {
                                ctx.cmd.flushBarriers();
                                ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0,
                                    u64{ kDdgiProbes } * ddgiCascades * 16);
                            });
                        DdgiReadbackMeta& pm = m_ddgiProbeMeta[statsSlot];
                        pm.pending  = true;
                        pm.cascades = ddgiCascades;
                        std::memcpy(pm.origin, cb.ddgiCascadeOrigin, sizeof(pm.origin));
                        std::memcpy(pm.scroll, cb.ddgiCascadeScroll, sizeof(pm.scroll));
                    }
                }
                else
                {
                    m_ddgiProbeDebug.clear();
                    std::memset(m_ddgiCounts, 0, sizeof(m_ddgiCounts));
                }

                m_stats.ddgiActive  = true;
                m_stats.ddgiCascades = ddgiCascades;
                m_stats.ddgiProbes  = kDdgiProbes * ddgiCascades;
                m_stats.ddgiProbesUpdated = probesTraced;
                // T9.4 ray budget: states from the last readback (a few frames old), scaled to this frame's probes.
                m_stats.ddgiRelocationActive = relocation;
                m_stats.ddgiRaysPerFrameFull = probesTraced * kDdgiRaysPerProbe;
                u32 total[4]{};
                u64 rays = 0;
                for (u32 c = 0; c < ddgiCascades; ++c)
                {
                    const u32* n = m_ddgiCounts[c];
                    for (int k = 0; k < 4; ++k) total[k] += n[k];
                    const u32 classified = n[0] + n[1] + n[2];
                    const u64 sweepRays = u64{ n[0] } * kDdgiRaysPerProbe + u64{ n[1] } * 32u + u64{ n[2] } * 16u;
                    rays += (relocation && classified > 0) ? sweepRays * disp[c].groups / classified : u64{ disp[c].groups } * kDdgiRaysPerProbe;
                }
                m_stats.ddgiProbesActive    = relocation ? total[0] : m_stats.ddgiProbes;
                m_stats.ddgiProbesSleeping  = total[1];
                m_stats.ddgiProbesOff       = total[2];
                m_stats.ddgiProbesRelocated = total[3];
                m_stats.ddgiRaysPerFrame    = static_cast<u32>(rays);
            }
            else
            {
                m_ddgiReset = true;  // atlases go stale while DDGI is not maintained
            }
        }
        else declareLightGrid();
        if (m_frameDdgiIrr.isValid()) cb.ddgiDims[3] |= 1u;
        if (m_frameTlas.isValid())    cb.ddgiDims[3] |= 4u;

        // ---- occlusion state (two-phase Hi-Z culling of instances and meshlets) ---------------
        const bool occlusion = useMeshlets && !view.orthographic && settings.occlusionCulling && m_device.pipelines().get(m_hzbCopy) &&
                               m_device.pipelines().get(m_hzbReduce) && m_device.pipelines().get(m_clearBuffer) && m_device.pipelines().get(m_cull);
        const u32 meshletWords  = (std::max)(1u, (visibilityBits + 31) / 32);
        const u32 instanceWords = (std::max)(1u, (static_cast<u32>(instances.size()) + 31) / 32);
        bool clearBits = false;
        RGBuffer visBits{}, instBits{};
        if (occlusion)
        {
            auto ensureBits = [&](BufferHandle& h, u32& capWords, u32 words, const char* name) {
                if (h.isValid() && capWords >= words) return;
                if (h.isValid()) m_device.destroy(h);
                u32 cap = 1024;
                while (cap < words) cap *= 2;
                BufferDesc bd{};
                bd.size   = u64{ cap } * 4;
                bd.stride = 0;
                bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                bd.name   = name;
                h = m_device.createBuffer(bd);
                capWords  = cap;
                clearBits = true;
            };
            ensureBits(vp.meshletVisibility, vp.visibilityWords, meshletWords, "MeshletVisibility");
            ensureBits(vp.instanceVisibility, vp.instanceVisibilityWords, instanceWords, "InstanceVisibility");
            const u64 bitLayout = hashCombine(visibilityLayout, biomeLayout);
            if (bitLayout != vp.visibilityLayout || view.cameraCut) clearBits = true;
            vp.visibilityLayout = bitLayout;
            visBits  = graph.importBuffer(vp.meshletVisibility);
            instBits = graph.importBuffer(vp.instanceVisibility);
        }
        const u32 occlusionRegion = kMaxViews;  // command-buffer region (and count slot) of phase 2
        const u32 fadeRegion      = kMaxViews + 1;  // T10.6: instances cross-fading into their impostor

        // T8.6 forward binning: the cull splits the camera list per shading permutation (kFwdBins regions
        // after the kMaxViews view regions, count slots from 8); the last one = graph materials (dynamic PSO).
        bool forwardBinning = settings.forwardBinning && !useMeshlets && tables.materialCount > 0 && tables.materialBinSrv != kInvalidIndex;
        for (const auto& row : m_fwdBin)
            for (PipelineHandle h : row) forwardBinning = forwardBinning && m_device.pipelines().get(h) != nullptr;
        if (isPrimary) m_stats.forwardBinning = forwardBinning;
        constexpr u32 kFwdBinSlot = 8, kFwdGraphBin = content::kShadePermCount, kFwdBins = kFwdGraphBin + 1;
        const u32 cullRegions = anyCascadeSplit ? (kMaxViews + kFwdBins + kMaxCascades) : (forwardBinning ? kMaxViews + kFwdBins : kMaxViews);
        const u32 meshRegions = anyCascadeSplit ? (kMaxViews + 2 + kMaxCascades) : (kMaxViews + 2);
        const bool wideCounts = forwardBinning || anyCascadeSplit;

        // ---- T10.3: cluster LOD selection (ClusterLod.hlsl): each hierarchy instance's camera and shadow cut ----
        RGBuffer clusterTable{}, clusterCut{};
        const auto readCuts = [&](RGBuilder& b) {
            if (clusterTable.isValid()) b.read(clusterTable);
            if (clusterCut.isValid()) b.read(clusterCut);
        };
        if (clusterLodActive)
        {
            const RGBuffer tableIn = graph.importBuffer(vp.clusterTable);
            const RGBuffer cutIn   = graph.importBuffer(vp.clusterCut);
            content::ClusterStreamer& pages = m_assets.clusterStreamer();
            if (isPrimary && pages.active() && pages.settings().streaming)
            {
                m_framePageWishes = graph.importBuffer(pages.feedbackBuffer());
                if (pageWishesBefore == pages.pageCount() && m_pageWishBuffer == pages.feedbackBuffer())  // of the last frame, from all of its views
                {
                    const RGBuffer rb = graph.importBuffer(pages.feedbackReadback(statsSlot));
                    struct FbData { RGBuffer src, dst; };
                    graph.addPass<FbData>("Cluster Feedback Readback", RGQueue::Graphics,
                        [&](RGBuilder& b, FbData& d) {
                            d.src = b.read(m_framePageWishes, RGAccess::CopySource);
                            d.dst = b.write(rb, RGAccess::CopyDest);
                            b.sideEffect();
                        },
                        [bytes = u64{ pages.pageCount() } * 4](const FbData& d, RGContext& ctx) {
                            ctx.cmd.flushBarriers();
                            ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0, bytes);
                        });
                    pages.markFeedbackWritten(statsSlot);
                }
                m_pageWishes = pages.pageCount();
                m_pageWishBuffer = pages.feedbackBuffer();
            }
            const RGBuffer fbIn = m_framePageWishes;
            struct LodData { RGBuffer table, cut, feedback; };
            const LodData& ld = graph.addPass<LodData>("Cluster LOD Select", RGQueue::Graphics,
                [&](RGBuilder& b, LodData& d) { b.computePass();
                    d.table = b.write(tableIn, RGAccess::UnorderedAccess);
                    d.cut   = b.write(cutIn, RGAccess::UnorderedAccess);
                    if (fbIn.isValid()) d.feedback = b.write(fbIn, RGAccess::UnorderedAccess);
                },
                [this, cb, n = static_cast<u32>(instances.size()), cap = vp.clusterCutCap, tau = clusterTau, foliageTau, g = tables.dagGroupSrv, m = tables.dagMemberSrv,
                 c = tables.dagClusterSrv, pageCount = isPrimary ? pages.pageCount() : 0u, cullCuts = view.orthographic ? 0u : 1u](const LodData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_clearBuffer);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a0[2] = { ctx.uav(d.cut), 16 };
                    cmd.setPushConstants(a0, 2);
                    cmd.dispatch(1);
                    if (d.feedback.isValid() && pageCount > 0)
                    {
                        const u32 f[2] = { ctx.uav(d.feedback), pageCount };
                        cmd.setPushConstants(f, 2);
                        cmd.dispatch((pageCount + 63) / 64);
                        cmd.uavBarrier(ctx.buffer(d.feedback).resource.Get());
                    }
                    cmd.uavBarrier(ctx.buffer(d.cut).resource.Get());
                    cmd.setPipeline(m_clusterLodSelect);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 row = (std::min)(n, 65535u);
                    const u32 a[12] = { g, m, c, ctx.uav(d.table), ctx.uav(d.cut), cap, std::bit_cast<u32>(tau), n, row, d.feedback.isValid() ? ctx.uav(d.feedback) : kInvalidIndex, std::bit_cast<u32>(foliageTau), cullCuts };
                    cmd.setPushConstants(a, 12);
                    cmd.dispatch(row, (n + row - 1) / row);
                });
            clusterTable = ld.table;
            clusterCut   = ld.cut;
            if (ld.feedback.isValid()) m_framePageWishes = ld.feedback;
        }

        // ---- 1. multi-view culling --------------------------------------------------------
        struct CullData { RGBuffer commands, counts, meshCommands, instBits; };
        const CullData& culled = graph.addPass<CullData>("World Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) { b.computePass();
                d.commands = b.write(b.createBuffer("DrawCommands", { u64{ instanceCount } * cullRegions * kDrawCommandStride, kDrawCommandStride }), RGAccess::UnorderedAccess);
                d.counts   = b.write(b.createBuffer("DrawCounts", { wideCounts ? 96u : 32u, 0 }), RGAccess::UnorderedAccess);
                if (useMeshlets) d.meshCommands = b.write(b.createBuffer("MeshletDispatches", { u64{ instanceCount } * meshRegions * 16, 0 }), RGAccess::UnorderedAccess);
                if (instBits.isValid()) d.instBits = b.write(instBits, RGAccess::UnorderedAccess);
                readCuts(b);
                // No vertex read: Cull.hlsl works on instance spheres only, and declaring one made
                // culling wait for skinning and the acceleration-structure build.
            },
            [this, cull, cb, instanceCount, clearBits, instanceWords, forwardBinning, wideCounts,
             binSrv = tables.materialBinSrv, permEnd = std::to_array(tables.permEnd)](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                if (clearBits && d.instBits.isValid())
                {
                    cmd.setPipeline(m_clearBuffer);
                    if (cmd.hasValidPipeline())
                    {
                        cmd.setViewConstants(cb);
                        const u32 a[2] = { ctx.uav(d.instBits), instanceWords };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch((instanceWords + 63) / 64);
                        cmd.uavBarrier(ctx.buffer(d.instBits).resource.Get());
                    }
                }
                // phase 1 (when occlusion is on): the camera list keeps only instances visible last frame
                const auto pe = [&](u32 p) { return (std::min)(permEnd[p], 0xFFFFu); };
                const u32 args[12] = { ctx.uav(d.commands), ctx.uav(d.counts), d.meshCommands.isValid() ? ctx.uav(d.meshCommands) : kInvalidIndex,
                                       d.instBits.isValid() ? 1u : 0u, d.instBits.isValid() ? ctx.uav(d.instBits) : kInvalidIndex, kInvalidIndex, 0,
                                       forwardBinning ? binSrv : kInvalidIndex,
                                       pe(0) | (pe(1) << 16), pe(2) | (pe(3) << 16), pe(4) | (pe(5) << 16), pe(6) | (pe(7) << 16) };
                cmd.setPipeline(m_clearCounts);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                cmd.setPassConstants(cull);
                cmd.setPushConstants(args, 12);
                cmd.dispatch(wideCounts ? 3 : 1);
                cmd.uavBarrier(ctx.buffer(d.counts).resource.Get());
                cmd.setPipeline(m_cull);
                cmd.setPushConstants(args, 12);
                cmd.dispatch((instanceCount + 63) / 64, cull.viewCount, 1);
            });

        RGBuffer meshletBuf{}, meshletVerts{}, meshletTris{};
        if (useMeshlets)
        {
            meshletBuf   = graph.importBuffer(m_assets.meshletBuffer());
            meshletVerts = graph.importBuffer(m_assets.meshletVertexBuffer());
            meshletTris  = graph.importBuffer(m_assets.meshletTriangleBuffer());
        }

        // ---- 2. clustered light culling ------------------------------------------------------
        struct ClusterData { RGBuffer grid, list; };
        const bool clustered = (localLightCount > 0 || !decals.empty()) && !view.orthographic;
        RGBuffer clusterGrid{}, clusterList{};
        if (clustered)
        {
            const ClusterData& cd = graph.addPass<ClusterData>("Light Clusters", RGQueue::Graphics,
                [&](RGBuilder& b, ClusterData& d) { b.computePass();
                    if (particleFrame.combinedLights.isValid()) b.read(particleFrame.combinedLights);
                    d.grid = b.write(b.createBuffer("ClusterGrid", { u64{ clusterCount } * 2 * 8, 8 }), RGAccess::UnorderedAccess);
                    d.list = b.write(b.createBuffer("ClusterLightList", { u64{ clusterCount } * 2 * kMaxLightsPerCluster * 4, 4 }), RGAccess::UnorderedAccess);
                },
                [this, cb, clusterCount, rankTop4 = settings.contactShadows](const ClusterData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_cluster);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 args[3] = { ctx.uav(d.grid), ctx.uav(d.list), rankTop4 ? 1u : 0u };  // [3] T9.2 contact-shadow top 4 first
                    cmd.setPushConstants(args, 3);
                    cmd.dispatch(clusterCount);  // one group per cluster
                });
            clusterGrid = cd.grid;
            clusterList = cd.list;
            if (!decals.empty())  // cells [clusterCount, 2 * clusterCount) of the same buffers
            {
                const ClusterData& dd = graph.addPass<ClusterData>("Decal Clusters", RGQueue::Graphics,
                    [&](RGBuilder& b, ClusterData& d) { b.computePass();
                        d.grid = b.write(clusterGrid, RGAccess::UnorderedAccess);
                        d.list = b.write(clusterList, RGAccess::UnorderedAccess);
                    },
                    [this, cb, clusterCount](const ClusterData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_decalCluster);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 args[3] = { ctx.uav(d.grid), ctx.uav(d.list), clusterCount };
                        cmd.setPushConstants(args, 3);
                        cmd.dispatch(clusterCount);
                    });
                clusterGrid = dd.grid;
                clusterList = dd.list;
            }
        }

        // Volumetric fog in two steps: the media pass (density, local lights, ambient; graphics
        // queue) as soon as clusters and DDGI exist, and the sun + integration passes on the async
        // compute queue once the shadow maps exist, overlapping GTAO, reflections and shading.
        // Only the apply pass joins the two queues.
        const bool litView = settings.debugView == DebugView::Lit;
        const bool godRays = settings.godRays && litView && !view.orthographic && hasSun && env.godRayDensity > 0.0f && env.godRayRange > 1.0f &&  // T20.1
                             settings.volumetricFog && env.volumetricFog;
        RGTexture fogVolume{}, fogMedia{};
        bool fogMediaDeclared = false, fogDeclared = false;
        detail::FogInputs fogIn{};
        fogIn.clusterGrid = clusterGrid;
        fogIn.clusterList = clusterList;
        fogIn.ddgiIrr     = m_frameDdgiIrr;
        fogIn.ddgiProbe   = m_frameDdgiProbe;  // T9.4
        fogIn.ddgiVis     = m_frameDdgiVis;
        fogIn.particleFog      = isPrimary ? particleFrame.fogGrid : RGBuffer{};
        fogIn.smokeBounds      = particleFrame.emitterBounds;
        fogIn.smokeShadowCount = particleFrame.smokeShadowCount;
        const auto declareFogMedia = [&] {
            if (fogMediaDeclared || !litView) return;
            fogMediaDeclared = true;
            fogMedia = m_atmosphere->addFogMediaPass(graph, cb, atmo, fogIn, viewportId);
        };
        const auto declareFog = [&] {
            if (fogDeclared || !litView) return;
            declareFogMedia();
            fogDeclared = true;
            fogVolume   = m_atmosphere->addFogPasses(graph, cb, fogMedia, fogIn, viewportId);
        };
        // Clouds: quarter-resolution ray march + half-resolution temporal pass on async compute,
        // declared as soon as the scene depth is final. Only the apply pass consumes them.
        detail::CloudOutput clouds{};
        bool cloudsDeclared = false;
        const auto declareClouds = [&](RGTexture depth) {
            if (cloudsDeclared || !litView) return;
            cloudsDeclared = true;
            clouds = m_atmosphere->addCloudPasses(graph, cb, atmo, depth, viewportId);
        };
        declareFogMedia();  // needs only clusters + DDGI

        const auto cutCasters = [&](bool meshlets) {  // T16.7
            const PipelineHandle cut = meshlets ? m_shadowMeshCut : m_shadowCut;
            return tables.cutouts && ready(cut) ? cut : meshlets ? m_shadowMesh : m_shadow;
        };
        // ---- 3. cascaded shadow atlas -----------------------------------------------------
        RGTexture atlas{};
        if (cascadeCount > 0 && !cascadeCacheOn)
        {
            struct ShadowData { RGTexture atlas; RGBuffer commands, counts, meshlets, meshletVerts, meshletTris; detail::TerrainSystem::Patches terrain; };
            const bool meshletShadows = useMeshlets && m_device.pipelines().get(m_shadowMesh) != nullptr;
            const PipelineHandle casterPso = cutCasters(meshletShadows);
            detail::TerrainSystem::Patches terrainCasters{};  // T11.1
            if (terrain.active && m_terrain->castShadows()) terrainCasters = m_terrain->addListPass(graph, cb, terrain, cullBytes, 1, cascadeCount, "Terrain Cascade Culling");
            const ShadowData& sd = graph.addPass<ShadowData>("Shadow Cascades", RGQueue::Graphics,
                [&](RGBuilder& b, ShadowData& d) {
                    RGTextureDesc td{};
                    td.width = td.height = res * 2;
                    td.format = DXGI_FORMAT_D32_FLOAT;
                    td.clearDepth = 0.0f;
                    d.atlas    = b.write(b.createTexture("ShadowAtlas", td), RGAccess::DepthWrite);
                    d.commands = b.read(meshletShadows ? culled.meshCommands : culled.commands, RGAccess::IndirectArgs);
                    d.counts   = b.read(culled.counts, RGAccess::IndirectArgs);
                    readCuts(b);
                    if (meshletShadows)
                    {
                        d.meshlets     = b.read(meshletBuf);
                        d.meshletVerts = b.read(meshletVerts);
                        d.meshletTris  = b.read(meshletTris);
                    }
                    b.read(indices, RGAccess::IndexBuffer);
                    b.read(vertices);
                    if (terrainCasters.args.isValid()) d.terrain = { b.read(terrainCasters.list), b.read(terrainCasters.args, RGAccess::IndirectArgs) };
                },
                [this, cb, cull, res, cascadeCount, instanceCount, meshletShadows, casterPso, indexBuffer = m_assets.indexBuffer()](const ShadowData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.atlas);
                    cmd.clearDepthStencil(dsv, 0.0f);
                    cmd.setRenderTargets({}, &dsv);
                    cmd.setPipeline(casterPso);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    cmd.setPassConstants(cull);
                    if (!meshletShadows)
                    {
                        cmd.setIndexBuffer(ctx.device().get(indexBuffer));
                        cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    }
                    for (u32 c = 0; c < cascadeCount; ++c)
                    {
                        const D3D12_VIEWPORT vp{ static_cast<f32>((c & 1) * res), static_cast<f32>((c >> 1) * res), static_cast<f32>(res), static_cast<f32>(res), 0.0f, 1.0f };
                        const D3D12_RECT sc{ static_cast<LONG>(vp.TopLeftX), static_cast<LONG>(vp.TopLeftY), static_cast<LONG>(vp.TopLeftX + res), static_cast<LONG>(vp.TopLeftY + res) };
                        cmd.native()->RSSetViewports(1, &vp);
                        cmd.native()->RSSetScissorRects(1, &sc);
                        cmd.setPushConstants(&c, 1);
                        if (meshletShadows)
                        {
                            cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                                u64{ 1 + c } * instanceCount * 16, &ctx.buffer(d.counts), (1 + c) * 4);
                        }
                        else
                        {
                            cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                                u64{ 1 + c } * instanceCount * kDrawCommandStride, &ctx.buffer(d.counts), (1 + c) * 4);
                        }
                        if (d.terrain.args.isValid())
                        {
                            m_terrain->drawCascade(ctx, d.terrain, c);
                            cmd.setPipeline(casterPso);
                        }
                    }
                });
            atlas = sd.atlas;
        }
        else if (cascadeCount > 0 && cascadeCacheOn)
        {
            // T17.3: persistent cached cascade atlas (+ lazy static backup atlas when movers touch a cascade).
            struct ShadowData { RGTexture atlas, src; RGBuffer commands, counts, meshlets, meshletVerts, meshletTris; detail::TerrainSystem::Patches terrain; };
            const bool meshletShadows = useMeshlets && m_device.pipelines().get(m_shadowMesh) != nullptr;
            const PipelineHandle casterPso = cutCasters(meshletShadows);
            detail::TerrainSystem::Patches terrainCasters{};
            if (terrain.active && m_terrain->castShadows() && anyCascadeTerrainRebuild)
                terrainCasters = m_terrain->addListPass(graph, cb, terrain, cullBytes, 1, cascadeCount, "Terrain Cascade Culling");

            RGTexture atlasNode = graph.importTexture(vp.cascadeAtlas);
            RGTexture staticAtlasNode{};
            if (anyCascadeStaticPass || anyCascadeCopyFromStatic)
            {
                if (!vp.cascadeStaticAtlas.isValid())
                {
                    TextureDesc td{};
                    td.width      = res * 2;
                    td.height     = res * 2;
                    td.format     = DXGI_FORMAT_D32_FLOAT;
                    td.clearDepth = 0.0f;
                    td.usage      = TextureUsage::DepthStencil | TextureUsage::ShaderResource;
                    td.name       = std::format("ShadowStaticAtlas_{}", viewportId);
                    vp.cascadeStaticAtlas = m_device.createTexture(td);
                    vp.cascadeStaticInit  = false;
                }
                staticAtlasNode = graph.importTexture(vp.cascadeStaticAtlas);
            }

            const auto bindShadowCasterPipeline = [cb, cull, meshletShadows, casterPso, indexBuffer = m_assets.indexBuffer()](CommandList& cmd, RGContext& ctx) {
                cmd.setPipeline(casterPso);
                if (!cmd.hasValidPipeline()) return false;
                cmd.setViewConstants(cb);
                cmd.setPassConstants(cull);
                if (!meshletShadows)
                {
                    cmd.setIndexBuffer(ctx.device().get(indexBuffer));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                }
                return true;
            };
            const auto drawCascadeList = [instanceCount, meshletShadows](CommandList& cmd, RGContext& ctx, const ShadowData& d, u32 cascade, u32 region, u32 countSlot) {
                cmd.setPushConstants(&cascade, 1);
                if (meshletShadows)
                {
                    cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                        u64{ region } * instanceCount * 16, &ctx.buffer(d.counts), countSlot * 4);
                }
                else
                {
                    cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                        u64{ region } * instanceCount * kDrawCommandStride, &ctx.buffer(d.counts), countSlot * 4);
                }
            };

            // Pass A: populate static backup atlas (only on frames where a cascade rebuilds with movers or backs up on first mover).
            if (anyCascadeStaticPass)
            {
                bool anyBackup = false;
                for (u32 c = 0; c < cascadeCount; ++c) anyBackup = anyBackup || cascadePlans[c].backupStatic;
                const bool initStatic = !vp.cascadeStaticInit;
                vp.cascadeStaticInit = true;
                staticAtlasNode = graph.addPass<ShadowData>("Shadow Cascade Static", RGQueue::Graphics,
                    [&](RGBuilder& b, ShadowData& d) {
                        d.atlas = b.write(staticAtlasNode, RGAccess::DepthWrite);
                        if (anyBackup) d.src = b.read(atlasNode);
                        if (anyCascadeSplit)
                        {
                            d.commands = b.read(meshletShadows ? culled.meshCommands : culled.commands, RGAccess::IndirectArgs);
                            d.counts   = b.read(culled.counts, RGAccess::IndirectArgs);
                            readCuts(b);
                            if (meshletShadows)
                            {
                                d.meshlets     = b.read(meshletBuf);
                                d.meshletVerts = b.read(meshletVerts);
                                d.meshletTris  = b.read(meshletTris);
                            }
                            b.read(indices, RGAccess::IndexBuffer);
                            b.read(vertices);
                            if (terrainCasters.args.isValid()) d.terrain = { b.read(terrainCasters.list), b.read(terrainCasters.args, RGAccess::IndirectArgs) };
                        }
                    },
                    [this, cb, res, cascadeCount, cascadePlans, initStatic, bindShadowCasterPipeline, drawCascadeList](const ShadowData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.atlas);
                        if (initStatic) cmd.clearDepthStencil(dsv, 0.0f);
                        cmd.setRenderTargets({}, &dsv);
                        // First back up clean static quadrants from atlas -> staticAtlas (if any cascade just got its first mover).
                        bool copyBound = false;
                        for (u32 c = 0; c < cascadeCount; ++c)
                        {
                            if (!cascadePlans[c].backupStatic) continue;
                            if (!copyBound)
                            {
                                cmd.setPipeline(m_cascadeCopy);
                                if (!cmd.hasValidPipeline()) return;
                                cmd.setViewConstants(cb);
                                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                                const u32 srcSrv = ctx.srv(d.src);
                                cmd.setPushConstants(&srcSrv, 1);
                                copyBound = true;
                            }
                            const D3D12_VIEWPORT qvp{ static_cast<f32>((c & 1) * res), static_cast<f32>((c >> 1) * res), static_cast<f32>(res), static_cast<f32>(res), 0.0f, 1.0f };
                            const D3D12_RECT qsc{ static_cast<LONG>(qvp.TopLeftX), static_cast<LONG>(qvp.TopLeftY), static_cast<LONG>(qvp.TopLeftX + res), static_cast<LONG>(qvp.TopLeftY + res) };
                            cmd.native()->RSSetViewports(1, &qvp);
                            cmd.native()->RSSetScissorRects(1, &qsc);
                            cmd.draw(3);
                        }
                        // Then render static casters + terrain for any RebuildSplit cascades.
                        bool casterBound = false;
                        for (u32 c = 0; c < cascadeCount; ++c)
                        {
                            if (cascadePlans[c].action != CascadeAction::RebuildSplit) continue;
                            const D3D12_VIEWPORT qvp{ static_cast<f32>((c & 1) * res), static_cast<f32>((c >> 1) * res), static_cast<f32>(res), static_cast<f32>(res), 0.0f, 1.0f };
                            const D3D12_RECT qsc{ static_cast<LONG>(qvp.TopLeftX), static_cast<LONG>(qvp.TopLeftY), static_cast<LONG>(qvp.TopLeftX + res), static_cast<LONG>(qvp.TopLeftY + res) };
                            if (!initStatic)
                            {
                                cmd.flushBarriers();
                                cmd.native()->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 1, &qsc);
                            }
                            if (!casterBound)
                            {
                                if (!bindShadowCasterPipeline(cmd, ctx)) return;
                                casterBound = true;
                            }
                            cmd.native()->RSSetViewports(1, &qvp);
                            cmd.native()->RSSetScissorRects(1, &qsc);
                            drawCascadeList(cmd, ctx, d, c, 1 + c, 1 + c);
                            if (d.terrain.args.isValid())
                            {
                                m_terrain->drawCascade(ctx, d.terrain, c);
                                casterBound = bindShadowCasterPipeline(cmd, ctx);
                            }
                        }
                    }).atlas;
            }

            // Pass B: update composed atlas (skipped completely when all cascades are Reuse!).
            const bool initAtlas = !vp.cascadeAtlasInit;
            bool allAtlasClear = initAtlas;
            if (!allAtlasClear)
            {
                allAtlasClear = true;
                for (u32 c = 0; c < cascadeCount; ++c)
                    if (cascadePlans[c].action != CascadeAction::RebuildDirect && cascadePlans[c].action != CascadeAction::RenderAll)
                        allAtlasClear = false;
            }
            if (anyCascadeMainPass || initAtlas)
            {
                vp.cascadeAtlasInit = true;
                const ShadowData& sd = graph.addPass<ShadowData>("Shadow Cascades", RGQueue::Graphics,
                    [&](RGBuilder& b, ShadowData& d) {
                        d.atlas = b.write(atlasNode, RGAccess::DepthWrite);
                        if (anyCascadeCopyFromStatic) d.src = b.read(staticAtlasNode);
                        if (anyCascadeCull)
                        {
                            d.commands = b.read(meshletShadows ? culled.meshCommands : culled.commands, RGAccess::IndirectArgs);
                            d.counts   = b.read(culled.counts, RGAccess::IndirectArgs);
                            readCuts(b);
                            if (meshletShadows)
                            {
                                d.meshlets     = b.read(meshletBuf);
                                d.meshletVerts = b.read(meshletVerts);
                                d.meshletTris  = b.read(meshletTris);
                            }
                            b.read(indices, RGAccess::IndexBuffer);
                            b.read(vertices);
                            if (terrainCasters.args.isValid()) d.terrain = { b.read(terrainCasters.list), b.read(terrainCasters.args, RGAccess::IndirectArgs) };
                        }
                    },
                    [this, cb, res, cascadeCount, cascadePlans, allAtlasClear, meshletShadows, bindShadowCasterPipeline, drawCascadeList](const ShadowData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.atlas);
                        if (allAtlasClear) cmd.clearDepthStencil(dsv, 0.0f);
                        cmd.setRenderTargets({}, &dsv);

                        // 1) Copy static depth into atlas for Restore, DynamicOnly (dirty prevMoverRect), and RebuildSplit (full quadrant).
                        bool copyBound = false;
                        for (u32 c = 0; c < cascadeCount; ++c)
                        {
                            const CascadePlan& cp = cascadePlans[c];
                            if (!cp.copyFromStatic) continue;
                            if (!copyBound)
                            {
                                cmd.setPipeline(m_cascadeCopy);
                                if (!cmd.hasValidPipeline()) return;
                                cmd.setViewConstants(cb);
                                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                                const u32 srcSrv = ctx.srv(d.src);
                                cmd.setPushConstants(&srcSrv, 1);
                                copyBound = true;
                            }
                            const D3D12_VIEWPORT qvp{ static_cast<f32>((c & 1) * res), static_cast<f32>((c >> 1) * res), static_cast<f32>(res), static_cast<f32>(res), 0.0f, 1.0f };
                            cmd.native()->RSSetViewports(1, &qvp);
                            for (u32 ri = 0; ri < cp.copyRectCount; ++ri)
                            {
                                const auto& r = cp.copyRects[ri];
                                const D3D12_RECT rsc{ static_cast<LONG>(r.x0), static_cast<LONG>(r.y0), static_cast<LONG>(r.x1), static_cast<LONG>(r.y1) };
                                cmd.native()->RSSetScissorRects(1, &rsc);
                                cmd.draw(3);
                            }
                        }

                        // 2) Draw RebuildDirect / RenderAll (static + terrain), DynamicOnly (movers), and RebuildSplit (movers).
                        bool casterBound = false;
                        for (u32 c = 0; c < cascadeCount; ++c)
                        {
                            const CascadePlan& cp = cascadePlans[c];
                            if (cp.action == CascadeAction::Reuse || cp.action == CascadeAction::Restore) continue;
                            const D3D12_VIEWPORT qvp{ static_cast<f32>((c & 1) * res), static_cast<f32>((c >> 1) * res), static_cast<f32>(res), static_cast<f32>(res), 0.0f, 1.0f };
                            const D3D12_RECT qsc{ static_cast<LONG>(qvp.TopLeftX), static_cast<LONG>(qvp.TopLeftY), static_cast<LONG>(qvp.TopLeftX + res), static_cast<LONG>(qvp.TopLeftY + res) };
                            if ((cp.action == CascadeAction::RebuildDirect || cp.action == CascadeAction::RenderAll) && !allAtlasClear)
                            {
                                cmd.flushBarriers();
                                cmd.native()->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 1, &qsc);
                            }
                            if (!casterBound)
                            {
                                if (!bindShadowCasterPipeline(cmd, ctx)) return;
                                casterBound = true;
                            }
                            cmd.native()->RSSetViewports(1, &qvp);
                            if (cp.action == CascadeAction::RebuildDirect || cp.action == CascadeAction::RenderAll)
                            {
                                cmd.native()->RSSetScissorRects(1, &qsc);
                                drawCascadeList(cmd, ctx, d, c, 1 + c, 1 + c);
                                if (d.terrain.args.isValid())
                                {
                                    m_terrain->drawCascade(ctx, d.terrain, c);
                                    casterBound = bindShadowCasterPipeline(cmd, ctx);
                                }
                            }
                            else if (cp.action == CascadeAction::DynamicOnly)
                            {
                                const D3D12_RECT msc{ static_cast<LONG>(cp.currUnion.x0), static_cast<LONG>(cp.currUnion.y0), static_cast<LONG>(cp.currUnion.x1), static_cast<LONG>(cp.currUnion.y1) };
                                cmd.native()->RSSetScissorRects(1, &msc);
                                drawCascadeList(cmd, ctx, d, c, 1 + c, 1 + c);
                            }
                            else if (cp.action == CascadeAction::RebuildSplit)
                            {
                                const D3D12_RECT msc{ static_cast<LONG>(cp.currUnion.x0), static_cast<LONG>(cp.currUnion.y0), static_cast<LONG>(cp.currUnion.x1), static_cast<LONG>(cp.currUnion.y1) };
                                cmd.native()->RSSetScissorRects(1, &msc);
                                const u32 dynRegion = (meshletShadows ? kDynCascadeMeshRegion : kDynCascadeDrawRegion) + c;
                                drawCascadeList(cmd, ctx, d, c, dynRegion, kDynCascadeSlot + c);
                            }
                        }
                    });
                atlas = sd.atlas;
            }
            else
            {
                atlas = atlasNode;
            }

            // Update persistent per-cascade state for next frame.
            for (u32 c = 0; c < cascadeCount; ++c)
            {
                auto& entry = vp.cascadeCache[c];
                const CascadePlan& cp = cascadePlans[c];
                if (cp.action == CascadeAction::RenderAll)
                {
                    entry.valid              = false;
                    entry.staticInAtlasOnly  = false;
                    entry.prevMoverRectCount = 0;
                }
                else if (cp.action == CascadeAction::RebuildDirect)
                {
                    entry.staticInAtlasOnly  = true;
                    entry.prevMoverRectCount = 0;
                }
                else if (cp.action == CascadeAction::RebuildSplit || cp.action == CascadeAction::DynamicOnly)
                {
                    entry.staticInAtlasOnly  = false;
                    entry.prevMoverRectCount = cp.currRectCount;
                    entry.prevMoverRects     = cp.currRects;
                }
                else if (cp.action == CascadeAction::Restore)
                {
                    entry.staticInAtlasOnly  = false;
                    entry.prevMoverRectCount = 0;
                }
            }
        }
        fogIn.atlas = atlas;

        // ---- 4. scene geometry (render resolution, jittered) ------------------------------------
        RGTexture sceneColor{}, sceneIds{}, sceneVelocity{}, sceneDepth{};
        RGTexture sssDiffuse{}, sssMask{}, sssAlbedo{};
        RGTexture aoTex{};
        const RGTexture historyPrev = taa ? graph.importTexture(vp.history[vp.historyIndex ^ 1]) : RGTexture{};  // T9.6 reads it too
        // T15.4: how calm was the last picture? One value per 8x8 tile, for the resolve and the hardware rate image.
        RGTexture shadingContrast{}, shadingRateImage{};
        const bool adaptiveShading = settings.adaptiveShading && taa && vp.historyValid && !view.orthographic && m_shadingContrast.isValid() &&
                                     (settings.debugView == DebugView::Lit || settings.debugView == DebugView::ShadingRate) &&
                                     // Nothing calm in sight (a forest): only look again every 16 frames.
                                     (m_adaptiveShadingPays || !useMeshlets || (cb.frameIndex & 15u) == 0 || settings.debugView == DebugView::ShadingRate);
        if (adaptiveShading)
        {
            RGTextureDesc cd{};
            cd.width  = (width + 7) / 8;
            cd.height = (height + 7) / 8;
            cd.format = DXGI_FORMAT_R16_FLOAT;
            struct ContrastData { RGTexture picture, contrast; };
            shadingContrast = graph.addPass<ContrastData>("Shading Contrast", RGQueue::Graphics,
                [&](RGBuilder& b, ContrastData& d) { b.computePass();
                    d.picture  = b.read(historyPrev);
                    d.contrast = b.write(b.createTexture("ShadingContrast", cd), RGAccess::UnorderedAccess);
                },
                [this, cb, width, height](const ContrastData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_shadingContrast);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[4] = { ctx.srv(d.picture), ctx.uav(d.contrast), width, height };
                    cmd.setPushConstants(a, 4);
                    cmd.dispatch((width + 15) / 16, (height + 15) / 16);
                }).contrast;
            const gfx::GfxCaps& caps = m_device.caps();
            if (caps.vrsTier >= D3D12_VARIABLE_SHADING_RATE_TIER_2 && caps.vrsTileSize > 0 && (!useMeshlets || !m_translucentDraws.empty()))
            {
                const u32 tile = caps.vrsTileSize;
                RGTextureDesc rd{};
                rd.width  = (width + tile - 1) / tile;
                rd.height = (height + tile - 1) / tile;
                rd.format = DXGI_FORMAT_R8_UINT;
                struct RateData { RGTexture contrast, image; };
                shadingRateImage = graph.addPass<RateData>("Shading Rate Image", RGQueue::Graphics,
                    [&](RGBuilder& b, RateData& d) { b.computePass();
                        d.contrast = b.read(shadingContrast);
                        d.image    = b.write(b.createTexture("ShadingRateImage", rd), RGAccess::UnorderedAccess);
                    },
                    [this, cb, rd, tile, allowed = settings.adaptiveShadingContrast](const RateData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_shadingRateImage);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[4] = { ctx.srv(d.contrast), ctx.uav(d.image), tile, std::bit_cast<u32>(allowed) };
                        cmd.setPushConstants(a, 4);
                        cmd.dispatch((rd.width + 7) / 8, (rd.height + 7) / 8);
                    }).image;
            }
        }
        RGTextureDesc colorDesc{};
        colorDesc.width  = width;
        colorDesc.height = height;
        colorDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        RGTextureDesc idsDesc = colorDesc;
        idsDesc.format = DXGI_FORMAT_R32_UINT;
        RGTextureDesc velDesc = colorDesc;
        velDesc.format = DXGI_FORMAT_R16G16_FLOAT;
        RGTextureDesc depthDesc = colorDesc;
        depthDesc.format = DXGI_FORMAT_D32_FLOAT;
        RGTextureDesc sssDiffDesc = colorDesc;
        sssDiffDesc.format = DXGI_FORMAT_R16G16B16A16_FLOAT;  // a = linear depth: H taps skip the depth load
        RGTextureDesc sssMaskDesc = colorDesc;
        sssMaskDesc.format = DXGI_FORMAT_R8G8B8A8_UNORM;

        // Texture streaming feedback: cleared here, written by shading, read back below (primary viewport only).
        content::TextureStreamer& streamer = m_assets.streamer();
        // T26.9: every view of the frame writes them (a second player, a screen in the world); they are read back here at the start of the next.
        if (isPrimary && streamer.slotCount() > 0 && m_device.pipelines().get(m_clearBuffer) != nullptr)
        {
            const RGBuffer imported = graph.importBuffer(streamer.feedbackBuffer());
            const u32 words = streamer.feedbackWords();
            if (words <= m_textureWishWords)
            {
                const RGBuffer rb = graph.importBuffer(streamer.feedbackReadback(statsSlot));
                struct FbCopyData { RGBuffer src, dst; };
                graph.addPass<FbCopyData>("Streaming Feedback Readback", RGQueue::Graphics,
                    [&](RGBuilder& b, FbCopyData& d) {
                        d.src = b.read(imported, RGAccess::CopySource);
                        d.dst = b.write(rb, RGAccess::CopyDest);
                        b.sideEffect();
                    },
                    [bytes = static_cast<u64>(words) * 4](const FbCopyData& d, RGContext& ctx) {
                        ctx.cmd.flushBarriers();
                        ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0, bytes);
                    });
                streamer.markFeedbackWritten(statsSlot);
            }
            const u32 count = (std::min)(words + 1024u, static_cast<u32>(m_device.get(streamer.feedbackBuffer()).desc.size / 4));  // room for textures that come until then
            m_textureWishWords = count;
            struct FbClearData { RGBuffer fb; };
            const FbClearData& fc = graph.addPass<FbClearData>("Streaming Feedback Clear", RGQueue::Graphics,
                [&](RGBuilder& b, FbClearData& d) { b.computePass(); d.fb = b.write(imported, RGAccess::UnorderedAccess); },
                [this, cb, count](const FbClearData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_clearBuffer);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[2] = { ctx.uav(d.fb), count };
                    cmd.setPushConstants(a, 2);
                    cmd.dispatch((count + 63) / 64);
                });
            m_frameTextureWishes = fc.fb;
        }
        RGBuffer& streamFeedback = m_frameTextureWishes;

        // T11.2: page table and new pages of the ground, for every view of this frame.
        if (isPrimary && settings.biomes) m_biomes->addPlacementPass(graph, cb);  // T11.3
        if (isPrimary) m_terrain->vtNodes() = terrain.active && m_terrain->vt() ? m_terrain->vt()->addPasses(graph, cb) : detail::TerrainVt::Nodes{};
        if (!m_terrain->vtNodes().active()) cb.terrainSrv[1] = kInvalidIndex;
        RGBuffer vtWanted = isPrimary ? m_terrain->vtNodes().wanted : RGBuffer{};
        detail::GrassSystem::Outputs grassNodes{};  // T11.4
        detail::FurSystem::Outputs furNodes{};      // T13.3
        const detail::GroundDeform::Nodes deformNodes = deform.active ? m_deform->addUpdatePass(graph, cb, deform) : detail::GroundDeform::Nodes{};  // T11.6
        const std::array<RGTexture, 2> deformReads{ deformNodes.map, deformNodes.mask };
        const std::span<const RGTexture> terrainReads{ deformReads.data(), deform.active ? deformReads.size() : 0u };
        const auto readVt = [&](RGBuilder& b) {
            grassNodes.read(b);
            furNodes.read(b);
            deformNodes.read(b);
            if (cb.terrainSrv[1] == kInvalidIndex) return;
            b.read(m_terrain->vtNodes().table);
            b.read(m_terrain->vtNodes().albedo);
            b.read(m_terrain->vtNodes().surface);
        };

        if (useMeshlets)
        {
            // 4a. visibility buffer: amplification (meshlet culling) + mesh shaders
            // Reset the GPU counters (and the visibility bits when the instance layout changed).
            const RGBuffer statsBuf = isPrimary ? graph.importBuffer(m_meshletStats) : RGBuffer{};

            // T10.4: software rasterizer for micro-triangles. The 64-bit buffer is zero between uses (the
            // merge clears what it reads), so it is cleared only when (re)created.
            static constexpr u32 kSwCapacity = 1u << 19;  // list entries per phase (8 B each); overflow falls back to the mesh shader
            const bool swOn = settings.swRaster && (settings.swRasterMinTriangles == 0 || m_swAutoOn) && m_device.pipelines().get(m_swRaster) != nullptr && m_device.pipelines().get(m_swMerge) != nullptr &&
                              m_device.pipelines().get(m_swClear) != nullptr && m_device.pipelines().get(m_swArgs) != nullptr;
            if (isPrimary) m_stats.swRaster = swOn;
            RGBuffer swVisCur{}, swTilesCur{};
            const u32 swTileCount = ((width + 7) / 8) * ((height + 7) / 8), swMaskWords = (swTileCount + 31) / 32;
            if (swOn)
            {
                bool fresh = false;
                if (!vp.swVis.isValid() || vp.swVisWidth != width || vp.swVisHeight != height)
                {
                    if (vp.swVis.isValid()) m_device.destroy(vp.swVis);
                    if (vp.swTiles.isValid()) m_device.destroy(vp.swTiles);
                    BufferDesc bd{};
                    bd.size   = u64{ width } * height * 8;
                    bd.stride = 0;
                    bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                    bd.name   = "SwRaster.Vis64";
                    vp.swVis       = m_device.createBuffer(bd);
                    bd.size        = u64{ swMaskWords + swTileCount } * 4;
                    bd.name        = "SwRaster.Tiles";
                    vp.swTiles     = m_device.createBuffer(bd);
                    vp.swVisWidth  = width;
                    vp.swVisHeight = height;
                    fresh = true;
                }
                swVisCur   = graph.importBuffer(vp.swVis);
                swTilesCur = graph.importBuffer(vp.swTiles);
                if (fresh)
                {
                    struct SwClearData { RGBuffer buf, tiles; };
                    const SwClearData& sc = graph.addPass<SwClearData>("SW Raster Clear", RGQueue::Graphics,
                        [&](RGBuilder& b, SwClearData& d) { b.computePass(); d.buf = b.write(swVisCur, RGAccess::UnorderedAccess); d.tiles = b.write(swTilesCur, RGAccess::UnorderedAccess); },
                        [this, cb, width, height, swMaskWords](const SwClearData& d, RGContext& ctx) {
                            CommandList& cmd = ctx.cmd;
                            cmd.setPipeline(m_swClear);
                            if (!cmd.hasValidPipeline()) return;
                            cmd.setViewConstants(cb);
                            const u32 a[5] = { ctx.uav(d.buf), width, height, ctx.uav(d.tiles), swMaskWords };
                            cmd.setPushConstants(a, 5);
                            cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                        });
                    swVisCur   = sc.buf;
                    swTilesCur = sc.tiles;
                }
            }
            struct SetupData { RGBuffer stats, bits; };
            const SetupData& setup = graph.addPass<SetupData>("Meshlet Setup", RGQueue::Graphics,
                [&](RGBuilder& b, SetupData& d) { b.computePass();
                    d.stats = b.write(statsBuf.isValid() ? statsBuf : b.createBuffer("MeshletStatsTmp", { 80, 0 }), RGAccess::UnorderedAccess);
                    if (visBits.isValid()) d.bits = b.write(visBits, RGAccess::UnorderedAccess);
                },
                [this, cb, clearBits, words = meshletWords](const SetupData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_clearBuffer);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a0[2] = { ctx.uav(d.stats), 20 };
                    cmd.setPushConstants(a0, 2);
                    cmd.dispatch(1);
                    if (clearBits && d.bits.isValid())
                    {
                        const u32 a1[2] = { ctx.uav(d.bits), words };
                        cmd.setPushConstants(a1, 2);
                        const u32 groups = (words + 63) / 64;  // a level whose trees have no pictures yet has hundreds of millions of clusters
                        cmd.dispatch((std::min)(groups, 65535u), (groups + 65534) / 65535);
                    }
                });

            struct VisData { RGTexture vis, depth, hzb; RGBuffer commands, counts, bits, stats, list; };
            auto addVisPass = [&](const char* name, u32 phase, RGTexture visIn, RGTexture depthIn, RGTexture hzb, RGBuffer bitsIn, RGBuffer statsIn,
                                  RGBuffer commandsIn, RGBuffer countsIn, u32 region, RGBuffer listIn, bool fade = false) -> const VisData& {
                return graph.addPass<VisData>(name, RGQueue::Graphics,
                    [&](RGBuilder& b, VisData& d) {
                        RGTextureDesc visDesc = colorDesc;
                        visDesc.format = DXGI_FORMAT_R32G32_UINT;
                        d.vis      = b.write(visIn.isValid() ? visIn : b.createTexture("VisibilityBuffer", visDesc), RGAccess::RenderTarget);
                        d.depth    = b.write(depthIn.isValid() ? depthIn : b.createTexture("SceneDepth", depthDesc), RGAccess::DepthWrite);
                        if (hzb.isValid()) d.hzb = b.read(hzb);
                        if (bitsIn.isValid()) d.bits = b.write(bitsIn, RGAccess::UnorderedAccess);
                        d.stats    = b.write(statsIn, RGAccess::UnorderedAccess);
                        d.commands = b.read(commandsIn, RGAccess::IndirectArgs);
                        d.counts   = b.read(countsIn, RGAccess::IndirectArgs);
                        if (swOn) d.list = b.write(listIn.isValid() ? listIn : b.createBuffer("SwRasterList", { u64{ kSwCapacity } * 16, 0 }), RGAccess::UnorderedAccess);
                        readCuts(b);
                        b.read(meshletBuf);
                        b.read(meshletVerts);
                        b.read(meshletTris);
                        b.read(vertices);
                    },
                    [this, cb, cull, width, height, instanceCount, phase, region, fade, cutPass = fade && tables.cutouts, clear = !visIn.isValid(), swPx = settings.swRaster && !fade ? settings.swRasterPixels : 0.0f](const VisData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                        if (clear)
                        {
                            const f32 zero[4] = { 0, 0, 0, 0 };
                            cmd.clearRenderTarget(rtv, zero);
                            cmd.clearDepthStencil(dsv, 0.0f);
                        }
                        cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                        cmd.setViewportAndScissor(width, height);
                        cmd.setPipeline(cutPass ? m_visibilityCut : fade ? m_visibilityFade : m_visibility);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        cmd.setPassConstants(cull);
                        const u32 mips = d.hzb.isValid() ? ctx.texture(d.hzb).desc.mipLevels : 1u;
                        const u32 args[10] = { phase, d.bits.isValid() ? ctx.uav(d.bits) : kInvalidIndex, d.hzb.isValid() ? ctx.srv(d.hzb) : kInvalidIndex, mips,
                                              ctx.uav(d.stats), d.list.isValid() ? ctx.uav(d.list) : kInvalidIndex, kSwCapacity, std::bit_cast<u32>(swPx), height, cutPass ? 1u : 0u };  // swPx 0 = off
                        cmd.setPushConstants(args, 10);
                        cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                            u64{ region } * instanceCount * 16, &ctx.buffer(d.counts), region * 4);
                    });
            };

            // T10.4: rasterize the phase's software list, then merge it into the visibility buffer and depth.
            struct SwOut { RGTexture vis, depth; RGBuffer stats, list; };
            auto addSoftware = [&](const char* rasterName, const char* mergeName, u32 region, const VisData& v) -> SwOut {
                if (!swOn) return { v.vis, v.depth, v.stats, v.list };
                // One group per listed cluster: SwArgsCS turns the phase's count into dispatch arguments.
                struct SwArgsData { RGBuffer stats, args, draw; };
                const SwArgsData& ga = graph.addPass<SwArgsData>("SW Raster Args", RGQueue::Graphics,
                    [&](RGBuilder& b, SwArgsData& d) { b.computePass();
                        d.stats = b.write(v.stats, RGAccess::UnorderedAccess);
                        d.args  = b.write(b.createBuffer("SwRasterArgs", { 16, 0 }), RGAccess::UnorderedAccess);
                        d.draw  = b.write(b.createBuffer("SwMergeArgs", { 32, 0 }), RGAccess::UnorderedAccess);
                    },
                    [this, cb, region](const SwArgsData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_swArgs);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[5] = { ctx.uav(d.stats), ctx.uav(d.args), region, kSwCapacity, ctx.uav(d.draw) };
                        cmd.setPushConstants(a, 5);
                        cmd.dispatch(1);
                    });
                struct SwRasterData { RGBuffer list, stats, buf, args, tiles, draw; };
                const SwRasterData& r = graph.addPass<SwRasterData>(rasterName, RGQueue::Graphics,
                    [&](RGBuilder& b, SwRasterData& d) { b.computePass();
                        d.list  = b.write(v.list, RGAccess::UnorderedAccess);
                        d.stats = b.write(ga.stats, RGAccess::UnorderedAccess);
                        d.args  = b.read(ga.args, RGAccess::IndirectArgs);
                        d.tiles = b.write(swTilesCur, RGAccess::UnorderedAccess);
                        d.draw  = b.write(ga.draw, RGAccess::UnorderedAccess);
                        d.buf   = b.write(swVisCur, RGAccess::UnorderedAccess);
                        b.read(meshletBuf);
                        b.read(meshletVerts);
                        b.read(meshletTris);
                        b.read(vertices);
                    },
                    [this, cb, width, height, region, swMaskWords](const SwRasterData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_swRaster);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[10] = { ctx.uav(d.list), ctx.uav(d.stats), region, kSwCapacity, ctx.uav(d.buf), width, height, ctx.uav(d.tiles), swMaskWords,
                                            ctx.uav(d.draw) };
                        cmd.setPushConstants(a, 10);
                        cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
                    });
                struct SwMergeData { RGTexture vis, depth; RGBuffer list, buf, tiles, draw; };
                const SwMergeData& m = graph.addPass<SwMergeData>(mergeName, RGQueue::Graphics,
                    [&](RGBuilder& b, SwMergeData& d) {
                        d.vis   = b.write(v.vis, RGAccess::RenderTarget);
                        d.depth = b.write(v.depth, RGAccess::DepthWrite);
                        d.list  = b.write(r.list, RGAccess::UnorderedAccess);
                        d.buf   = b.write(r.buf, RGAccess::UnorderedAccess);
                        d.tiles = b.write(r.tiles, RGAccess::UnorderedAccess);
                        d.draw  = b.read(r.draw, RGAccess::IndirectArgs);
                    },
                    [this, cb, width, height, swMaskWords](const SwMergeData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                        cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                        cmd.setViewportAndScissor(width, height);
                        cmd.setPipeline(m_swMerge);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[6] = { ctx.uav(d.list), ctx.uav(d.buf), width, height, ctx.uav(d.tiles), swMaskWords };
                        cmd.setPushConstants(a, 6);
                        cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                        cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(d.draw), 0, nullptr, 0);  // the listed tiles only
                    });
                swVisCur   = m.buf;
                swTilesCur = m.tiles;
                return { m.vis, m.depth, r.stats, m.list };
            };

            RGTexture visTex{}, visDepth{}, impostorHzb{};
            RGBuffer statsOut{};
            if (!occlusion)
            {
                const VisData& v0 = addVisPass("Visibility Buffer", 0, {}, {}, {}, {}, setup.stats, culled.meshCommands, culled.counts, 0, {});
                const SwOut s0 = addSoftware("SW Raster", "SW Merge", 0, v0);
                visTex = s0.vis;
                visDepth = s0.depth;
                statsOut = s0.stats;
                if (terrain.active)
                {
                    const auto td = m_terrain->addDrawPasses(graph, cb, terrain, cullBytes, 0, visTex, visDepth, {}, {}, width, height, isPrimary, terrainReads);
                    visTex = td.vis;
                    visDepth = td.depth;
                    if (deform.active) std::tie(visTex, visDepth) = m_deform->addDrawPasses(graph, cb, deformNodes, cullBytes, visTex, visDepth, width, height);
                }
                if (imp.active || tables.cutouts)
                {
                    const VisData& vf = addVisPass(tables.cutouts ? "Cut-Out Materials" : "Impostor Cross-Fade", 0, visTex, visDepth, {}, {}, statsOut, v0.commands, v0.counts, fadeRegion, s0.list, true);
                    visTex = vf.vis;
                    visDepth = vf.depth;
                    statsOut = vf.stats;
                }
            }
            else
            {
                // Phase 1: what was visible last frame.
                const VisData& v1 = addVisPass("Visibility (Phase 1)", 1, {}, {}, {}, setup.bits, setup.stats, culled.meshCommands, culled.counts, 0, {});
                const SwOut s1 = addSoftware("SW Raster (Phase 1)", "SW Merge (Phase 1)", 0, v1);
                RGTexture vis1 = s1.vis, depth1 = s1.depth;
                RGBuffer terrainBits{};
                if (terrain.active)
                {
                    const auto td = m_terrain->addDrawPasses(graph, cb, terrain, cullBytes, 1, vis1, depth1, {}, {}, width, height, isPrimary, terrainReads);
                    vis1 = td.vis;
                    depth1 = td.depth;
                    if (deform.active) std::tie(vis1, depth1) = m_deform->addDrawPasses(graph, cb, deformNodes, cullBytes, vis1, depth1, width, height);
                    terrainBits = td.bits;
                }

                // Hi-Z pyramid of the phase-1 depth.
                struct HzbData { RGTexture depth, hzb; };
                const HzbData& hz = graph.addPass<HzbData>("Hi-Z Pyramid", RGQueue::Graphics,
                    [&](RGBuilder& b, HzbData& d) { b.computePass();
                        RGTextureDesc hd{};
                        hd.width     = width;
                        hd.height    = height;
                        hd.mipLevels = 0;  // full chain
                        hd.format    = DXGI_FORMAT_R32_FLOAT;
                        d.depth = b.read(depth1);
                        d.hzb   = b.write(b.createTexture("HiZ", hd), RGAccess::UnorderedAccess);
                    },
                    [this, cb, width, height](const HzbData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_hzbCopy);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 c[4] = { ctx.srv(d.depth), ctx.uav(d.hzb, 0), width, height };
                        cmd.setPushConstants(c, 4);
                        cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                        ID3D12Resource* res = ctx.texture(d.hzb).resource.Get();
                        const u32 mips = ctx.texture(d.hzb).desc.mipLevels;
                        cmd.setPipeline(m_hzbReduce);
                        if (!cmd.hasValidPipeline()) return;
                        for (u32 m = 1; m < mips; ++m)
                        {
                            const u32 sw = (std::max)(1u, width >> (m - 1)), sh = (std::max)(1u, height >> (m - 1));
                            const u32 dw = (std::max)(1u, width >> m), dh = (std::max)(1u, height >> m);
                            cmd.uavBarrier(res);
                            const u32 r[6] = { ctx.uav(d.hzb, m - 1), ctx.uav(d.hzb, m), sw, sh, dw, dh };
                            cmd.setPushConstants(r, 6);
                            cmd.dispatch((dw + 7) / 8, (dh + 7) / 8);
                        }
                    });

                // Instance phase 2: test every frustum-visible instance against the pyramid; the
                // survivors get DispatchMesh commands (flagged when phase 1 already drew them).
                struct InstOccData { RGTexture hzb; RGBuffer commands, counts, instBits; };
                const InstOccData& io = graph.addPass<InstOccData>("Instance Occlusion", RGQueue::Graphics,
                    [&](RGBuilder& b, InstOccData& d) { b.computePass();
                        d.hzb      = b.read(hz.hzb);
                        d.commands = b.write(v1.commands, RGAccess::UnorderedAccess);
                        d.counts   = b.write(v1.counts, RGAccess::UnorderedAccess);
                        d.instBits = b.write(culled.instBits, RGAccess::UnorderedAccess);
                        readCuts(b);
                    },
                    [this, cull, cb, instanceCount](const InstOccData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_cull);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        cmd.setPassConstants(cull);
                        const u32 args[8] = { kInvalidIndex, ctx.uav(d.counts), ctx.uav(d.commands), 2u, ctx.uav(d.instBits), ctx.srv(d.hzb),
                                              ctx.texture(d.hzb).desc.mipLevels, kInvalidIndex };
                        cmd.setPushConstants(args, 8);
                        cmd.dispatch((instanceCount + 63) / 64, 1, 1);
                    });

                // Phase 2: occlusion-test the meshlets of those instances, draw what became visible.
                const VisData& v2 = addVisPass("Visibility (Phase 2)", 2, vis1, depth1, hz.hzb, v1.bits, s1.stats, io.commands, io.counts, occlusionRegion, s1.list);
                const SwOut s2 = addSoftware("SW Raster (Phase 2)", "SW Merge (Phase 2)", 1, v2);
                visTex = s2.vis;
                visDepth = s2.depth;
                statsOut = s2.stats;
                impostorHzb = hz.hzb;
                if (terrain.active)
                {
                    const auto td = m_terrain->addDrawPasses(graph, cb, terrain, cullBytes, 2, visTex, visDepth, hz.hzb, terrainBits, width, height, isPrimary, terrainReads);
                    visTex = td.vis;
                    visDepth = td.depth;
                }
                if (imp.active || tables.cutouts)
                {
                    const VisData& vf = addVisPass(tables.cutouts ? "Cut-Out Materials" : "Impostor Cross-Fade", 2, visTex, visDepth, hz.hzb, v2.bits, statsOut, v2.commands, v2.counts, fadeRegion, s2.list, true);
                    visTex = vf.vis;
                    visDepth = vf.depth;
                    statsOut = vf.stats;
                }
            }
            if (imp.active)
            {
                const auto drawn = m_impostors->addDrawPasses(graph, cb, imp, { reinterpret_cast<const u8*>(&cull), sizeof(cull) }, visTex, visDepth, impostorHzb, statsOut, width, height);
                visTex = drawn.vis;
                visDepth = drawn.depth;
                statsOut = drawn.stats;
            }
            if (grass.active)
            {
                grassNodes = m_grass->addPasses(graph, cb, grass, cullBytes, visTex, visDepth, impostorHzb, width, height, isPrimary);
                visTex = grassNodes.vis;
                visDepth = grassNodes.depth;
            }
            if (fur.active)
            {
                furNodes = m_fur->addPasses(graph, cb, fur, vertices, indices, visTex, visDepth, impostorHzb, width, height, isPrimary);
                visTex = furNodes.vis;
                visDepth = furNodes.depth;
            }

            // T15.4: the tiles that need every pixel, and the calm ones. Material binning has lists of its own.
            RGBuffer shadingTileArgs{}, shadingTileList{};
            const u32 shadingTileCount = ((width + 7) / 8) * ((height + 7) / 8);
            // T19.1: which code the material shading needs in this view (Shading.hlsli SHADE_FEATURES). With skin, eyes, fur, cloth
            // or metal lacquer around, every pixel of the one big shader pays for them: then the bins, whose shaders have one model each, are faster.
            u32 shadeFeatures = kShadeFeaturesAll;
            if (settings.leanShading)
            {
                shadeFeatures = 0u;
                if (settings.debugView != DebugView::Lit) shadeFeatures |= 1u;
                if (tables.layeredMaterials && (settings.parallaxOcclusion || settings.surfaceLayers)) shadeFeatures |= 2u;
                if (cb.weatherParams.x > 0.0f) shadeFeatures |= 4u;
                if (tables.rareModels) shadeFeatures |= 8u;
                if (cb.grassSrv[2] != 0u) shadeFeatures |= 24u;
            }
            const bool wantBins = settings.materialBinning || (settings.leanShading && (shadeFeatures & 8u) != 0u);
            const bool shadingByBins = wantBins || (usesGraphMaterial && !tables.customGraphBins.empty());
            const u32 shadeArea = (cb.manyLightFlags & 8u) != 0u ? 1u : 0u;
            // All simple materials in one bin, unless the bins were asked for one by one.
            const gfx::PipelineHandle simplePso = shadingByBins && settings.leanShading && !settings.materialBinning ? shadePipeline(shadeArea, shadeFeatures & ~16u, 2 + content::kShadePermCount) : gfx::PipelineHandle{};
            const gfx::PipelineHandle underFurPso = simplePso.isValid() && (shadeFeatures & 16u) != 0u ? shadePipeline(shadeArea, shadeFeatures, 2 + content::kShadePermCount) : simplePso;
            const bool groupedBins = underFurPso.isValid();
            const u32 binTableSrv = groupedBins ? tables.grouped.srv | 0x80000000u : tables.materialBinSrv, binTableCount = groupedBins ? tables.grouped.count : tables.materialCount;
            const u32* const binPermEnd = groupedBins ? tables.grouped.permEnd : tables.permEnd;
            const auto& graphBins = groupedBins ? tables.grouped.graphs : tables.customGraphBins;
            if (adaptiveShading &&
                m_device.pipelines().canUse(m_resolveCoarse[0]) && m_device.pipelines().canUse(m_resolveCoarse[1]))
            {
                struct TileData { RGTexture vis, depth, contrast; RGBuffer args, list, stats; };
                const TileData& td = graph.addPass<TileData>("Shading Tiles", RGQueue::Graphics,
                    [&](RGBuilder& b, TileData& d) { b.computePass();
                        d.vis      = b.read(visTex);
                        d.depth    = b.read(visDepth);
                        d.contrast = b.read(shadingContrast);
                        d.args     = b.write(b.createBuffer("ShadingTiles.Args", { 24, 0 }), RGAccess::UnorderedAccess);
                        d.list     = b.write(b.createBuffer("ShadingTiles.List", { (4ull + 3ull * shadingTileCount) * 4, 0 }), RGAccess::UnorderedAccess);
                        if (isPrimary) d.stats = b.write(statsOut, RGAccess::UnorderedAccess);
                    },
                    [this, cb, width, height, shadingTileCount, allowed = settings.adaptiveShadingContrast, binSrv = shadingByBins ? binTableSrv : kInvalidIndex,
                     firstOwnBin = groupedBins ? 1u : binPermEnd[content::kShadePermCount - 1]](const TileData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_shadingTilesReset);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 r[2] = { ctx.uav(d.args), ctx.uav(d.list) };
                        cmd.setPushConstants(r, 2);
                        cmd.dispatch(1);
                        cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                        cmd.uavBarrier(ctx.buffer(d.list).resource.Get());
                        cmd.setPipeline(m_shadingTiles);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[10] = { ctx.srv(d.vis), ctx.srv(d.depth), ctx.srv(d.contrast), ctx.uav(d.args), ctx.uav(d.list), binSrv, std::bit_cast<u32>(allowed),
                                            d.stats.isValid() ? ctx.uav(d.stats) : kInvalidIndex, shadingTileCount, firstOwnBin };
                        cmd.setPushConstants(a, 10);
                        cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                    });
                shadingTileArgs = td.args;
                shadingTileList = td.list;
                if (isPrimary)
                {
                    statsOut = td.stats;
                }
            }

            // GPU counters -> readback (read kMaxFramesInFlight frames later, primary viewport only).
            if (isPrimary)
            {
                if (settings.adaptiveCloudQueue || settings.exactCoverage)
                {
                    // T7.5: geometry share of the screen -> stats[3] (picks the atmosphere async queue).
                    struct CovData { RGTexture depth; RGBuffer stats; };
                    statsOut = graph.addPass<CovData>("Geometry Coverage", RGQueue::Graphics,
                        [&](RGBuilder& b, CovData& d) { b.computePass();
                            d.depth = b.read(visDepth);
                            d.stats = b.write(statsOut, RGAccess::UnorderedAccess);
                        },
                        [this, cb, width, height, exact = settings.exactCoverage](const CovData& d, RGContext& ctx) {
                            CommandList& cmd = ctx.cmd;
                            cmd.setPipeline(m_geomCoverage);
                            if (!cmd.hasValidPipeline()) return;
                            cmd.setViewConstants(cb);
                            const u32 a[5] = { ctx.srv(d.depth), ctx.uav(d.stats), width, height, 0 };
                            cmd.setPushConstants(a, 5);
                            cmd.dispatch(64 / 8, 32 / 8);
                            if (exact)
                            {
                                const u32 e[5] = { ctx.srv(d.depth), ctx.uav(d.stats), width, height, 1 };
                                cmd.setPushConstants(e, 5);
                                cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                            }
                        }).stats;
                }
                const RGBuffer statsRb = graph.importBuffer(m_statsReadback[statsSlot]);
                struct StatsData { RGBuffer src, cut, dst; };
                graph.addPass<StatsData>("Meshlet Stats", RGQueue::Graphics,
                    [&](RGBuilder& b, StatsData& d) {
                        d.src = b.read(statsOut, RGAccess::CopySource);
                        if (clusterCut.isValid()) d.cut = b.read(clusterCut, RGAccess::CopySource);
                        d.dst = b.write(statsRb, RGAccess::CopyDest);
                        b.sideEffect();
                    },
                    [](const StatsData& d, RGContext& ctx) {
                        ctx.cmd.flushBarriers();
                        ID3D12Resource* dst = ctx.buffer(d.dst).resource.Get();
                        ctx.cmd.native()->CopyBufferRegion(dst, 0, ctx.buffer(d.src).resource.Get(), 0, 64);
                        // T10.3: the cut header to byte 64 (zeros from the stats buffer without cluster LOD)
                        if (d.cut.isValid()) ctx.cmd.native()->CopyBufferRegion(dst, 64, ctx.buffer(d.cut).resource.Get(), 0, 24);
                        ctx.cmd.native()->CopyBufferRegion(dst, 96, ctx.buffer(d.src).resource.Get(), 64, 16);  // T11.1: holes
                        if (!d.cut.isValid()) for (u64 at = 0; at < 32; at += 16) ctx.cmd.native()->CopyBufferRegion(dst, 64 + at, ctx.buffer(d.src).resource.Get(), 48, 16);  // [12..15] stay zero
                    });
                m_cutViews[statsSlot]     = { view.position, renderOrigin, viewProjNoJitter, !view.orthographic };
                m_statsPending[statsSlot] = true;
                m_shadingTilesPending[statsSlot] = shadingTileList.isValid() ? shadingTileCount : 0;
            }
            struct { RGTexture vis, depth; } vd{ visTex, visDepth };
            // Clouds only need the final depth: start the async trace now so it overlaps the shadow
            // pages, GTAO, reflections and the resolve.
            declareClouds(vd.depth);

            // 4b. virtual shadow maps: request pages from the visible depth, update the cache,
            //     render only dirty pages (see Shaders/World/Vsm.hlsl).
            RGTexture vsmPool{};
            RGBuffer vsmTable{}, vsmTags{};
            if (vsmActive)
            {
                const RGTexture pool    = graph.importTexture(m_vsmPool);
                const RGBuffer table    = graph.importBuffer(m_vsmTable);
                const RGBuffer tags     = graph.importBuffer(m_vsmTags);
                const RGBuffer requests = graph.importBuffer(m_vsmRequests);
                const RGBuffer stack    = graph.importBuffer(m_vsmStack);
                const RGBuffer freeCnt  = graph.importBuffer(m_vsmFreeCount);
                const u32 frame = ++m_vsmFrame + kVsmEvictFrames + 1;  // never collides with the reset value 0
                // T16.8: pages nobody looks at wait for the camera to turn back, unless the pool runs short of them.
                const u32 evictFrames = m_stats.vsmPagesResident > kVsmPoolPages * 9 / 10 ? 12u : m_stats.vsmPagesResident > kVsmPoolPages * 3 / 4 ? 60u : kVsmEvictFrames;
                const u32 movedCount = vsmMovedSrv != kInvalidIndex ? static_cast<u32>(movedCasters.size()) : 0u;

                struct VsmUpdateData { RGTexture depth; RGBuffer table, tags, requests, stack, freeCount, counters, dirty, clearArgs, grid, list; };
                // Decision 9: a still frame (camera, local lights and casters unchanged for 4+ frames) reuses the
                // resident local pages without re-marking; every 16th still frame re-marks to keep LRU stamps
                // (eviction age 240) and pick up pages a full pool / dirty list deferred.
                const bool viewStill = vp.prevValid && !view.cameraCut && std::memcmp(&viewProjNoJitter, &vp.prevViewProj, sizeof(Mat4)) == 0;
                // The (frames-in-flight late) stats readback keeps marking on while pages still converge.
                const bool vsmSettled = m_stats.vsmPagesRendered == 0 && m_stats.vsmPagesAllocated == 0;
                m_vsmLocalStillFrames = (viewStill && vsmSettled && localResetMask == 0 && movedCount == 0 && !vsmReset) ? m_vsmLocalStillFrames + 1 : 0u;
                const bool markLocal = cb.localShadowViewSrv != kInvalidIndex && clustered  // no clusters = local lights unlit
                                    && (m_vsmLocalStillFrames < 4 || m_vsmLocalStillFrames % 16 == 0);
                const f32 rayRange = godRays && ready(m_vsmMarkAir) ? env.godRayRange : 0.0f;  // T20.1
                const VsmUpdateData& vu = graph.addPass<VsmUpdateData>("VSM Page Update", RGQueue::Graphics,
                    [&](RGBuilder& b, VsmUpdateData& d) { b.computePass();
                        d.depth     = b.read(vd.depth);
                        b.read(vertices);
                        if (markLocal) { d.grid = b.read(clusterGrid); d.list = b.read(clusterList); }
                        d.table     = b.write(table, RGAccess::UnorderedAccess);
                        d.tags      = b.write(tags, RGAccess::UnorderedAccess);
                        d.requests  = b.write(requests, RGAccess::UnorderedAccess);
                        d.stack     = b.write(stack, RGAccess::UnorderedAccess);
                        d.freeCount = b.write(freeCnt, RGAccess::UnorderedAccess);
                        d.counters  = b.write(b.createBuffer("Vsm.Counters", { 48, 0 }), RGAccess::UnorderedAccess);
                        d.dirty     = b.write(b.createBuffer("Vsm.DirtyPages", { u64{ kVsmMaxDirty } * 4, 0 }), RGAccess::UnorderedAccess);
                        d.clearArgs = b.write(b.createBuffer("Vsm.ClearArgs", { 16, 0 }), RGAccess::UnorderedAccess);
                    },
                    [this, cb, rayRange, vsmReset, vsmTurned, evictFrames, frame, width, height, vsmMovedSrv, movedCount, localResetMask, markLocal](const VsmUpdateData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        auto barrier = [&](RGBuffer b) { cmd.uavBarrier(ctx.buffer(b).resource.Get()); };
                        const u32 tableU = ctx.uav(d.table), tagsU = ctx.uav(d.tags), reqU = ctx.uav(d.requests), stackU = ctx.uav(d.stack),
                                  freeU = ctx.uav(d.freeCount), cntU = ctx.uav(d.counters);
                        if (vsmReset)
                        {
                            cmd.setPipeline(m_vsmResetPso);
                            if (!cmd.hasValidPipeline()) return;
                            cmd.setViewConstants(cb);
                            const u32 a[7] = { tableU, tagsU, reqU, stackU, freeU, kVsmTotalEntries, kVsmPoolPages };
                            cmd.setPushConstants(a, 7);
                            cmd.dispatch((kVsmTotalEntries + 63) / 64);
                            barrier(d.table); barrier(d.tags); barrier(d.requests); barrier(d.stack); barrier(d.freeCount);
                        }
                        cmd.setPipeline(m_clearBuffer);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 c[2] = { cntU, 12 };
                        cmd.setPushConstants(c, 2);
                        cmd.dispatch(1);

                        if (cb.vsmParams.w > 0.0f && rayRange > 0.0f)
                        {
                            cmd.setPipeline(m_vsmMarkAir);  // one ray per 16x16 pixels
                            if (!cmd.hasValidPipeline()) return;
                            u32 ma[4] = { ctx.srv(d.depth), reqU, frame, 0 };
                            std::memcpy(&ma[3], &rayRange, 4);
                            cmd.setPushConstants(ma, 4);
                            cmd.dispatch((width + 127) / 128, (height + 127) / 128);
                            barrier(d.requests);  // surfaces come second and overwrite the "only air" mark
                        }
                        cmd.setPipeline(m_vsmMark);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 m[3] = { ctx.srv(d.depth), reqU, frame };
                        cmd.setPushConstants(m, 3);
                        if (cb.vsmParams.w > 0.0f) cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                        if (markLocal)
                        {
                            cmd.setPipeline(m_vsmMarkLocal);  // half resolution: one thread per 2x2 pixels
                            if (!cmd.hasValidPipeline()) return;
                            const u32 ml[5] = { m[0], reqU, frame, ctx.srv(d.grid), ctx.srv(d.list) };
                            cmd.setPushConstants(ml, 5);
                            cmd.dispatch((width + 15) / 16, (height + 15) / 16);
                        }
                        barrier(d.requests); barrier(d.counters);

                        cmd.setPipeline(m_vsmFree);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 f[8] = { tableU, tagsU, reqU, stackU, freeU, frame, evictFrames, vsmTurned };
                        cmd.setPushConstants(f, 8);
                        cmd.dispatch((kVsmTotalEntries + 63) / 64);  // always all: frees local pages left after the feature turns off
                        barrier(d.table); barrier(d.stack); barrier(d.freeCount);

                        const u64 resetMask = cb.localShadowViewSrv != kInvalidIndex && !vsmReset ? localResetMask : 0u;
                        if (movedCount > 0 || resetMask != 0)
                        {
                            cmd.setPipeline(m_vsmInvalidate);
                            if (!cmd.hasValidPipeline()) return;
                            const u32 inv[6] = { tableU, tagsU, vsmMovedSrv, movedCount, static_cast<u32>(resetMask), static_cast<u32>(resetMask >> 32) };
                            cmd.setPushConstants(inv, 6);
                            // y >= kVsmLevels: one group per (sphere, local shadow slot); x = 0 also does slot resets.
                            cmd.dispatch((std::max)(movedCount, 1u), kVsmLevels + (cb.localShadowViewSrv != kInvalidIndex ? kMaxLocalShadows : 0u), 1);
                            barrier(d.table);
                        }

                        cmd.setPipeline(m_vsmAlloc);
                        if (!cmd.hasValidPipeline()) return;
                        // Decision 8: sun entries first, then local, so an over-budget frame never starves the sun.
                        u32 al[12] = { tableU, tagsU, reqU, stackU, freeU, frame, ctx.uav(d.dirty), cntU, 0u, kVsmEntries, 0u, m_vsmStaticPool.isValid() ? 1u : 0u };
                        cmd.setPushConstants(al, 12);
                        cmd.dispatch((kVsmEntries + 63) / 64);
                        barrier(d.table); barrier(d.counters); barrier(d.dirty); barrier(d.freeCount);
                        if (markLocal)  // unmarked frame: no local entry carries this frame's stamp
                        {
                            // Then local entries coarsest mip first (decision 8): pool/dirty budget runs out on fine mips.
                            al[8] = kVsmEntries; al[9] = kVsmTotalEntries;
                            for (u32 mip = 4; mip-- > 0;)
                            {
                                const u32 pages = (16u >> mip) * (16u >> mip);
                                al[10] = mip + 1;
                                cmd.setPushConstants(al, 12);
                                cmd.dispatch((kMaxLocalShadows * kVsmLocalFaces * pages + 63) / 64);
                                barrier(d.table); barrier(d.counters); barrier(d.dirty); barrier(d.freeCount);
                            }
                        }

                        cmd.setPipeline(m_vsmFinalize);
                        if (!cmd.hasValidPipeline()) return;
                        const u32 fi[3] = { cntU, ctx.uav(d.clearArgs), freeU };
                        cmd.setPushConstants(fi, 3);
                        cmd.dispatch(1);
                    });

                const bool plantLayer = m_vsmStaticPool.isValid() && settings.shadowPlantLayer;  // T16.8
                struct VsmCullData { RGBuffer dirty, counters, table, commands, info; };
                const VsmCullData& vc = graph.addPass<VsmCullData>("VSM Page Culling", RGQueue::Graphics,
                    [&](RGBuilder& b, VsmCullData& d) { b.computePass();
                        d.dirty    = b.read(vu.dirty);
                        d.table    = b.read(vu.table);
                        d.counters = b.write(vu.counters, RGAccess::UnorderedAccess);
                        d.commands = b.write(b.createBuffer("Vsm.Commands", { u64{ kVsmMaxCommands } * 16 * 4, 0 }), RGAccess::UnorderedAccess);
                        d.info     = b.write(b.createBuffer("Vsm.CommandInfo", { u64{ kVsmMaxCommands } * 8 * 4, 0 }), RGAccess::UnorderedAccess);
                        readCuts(b);
                    },
                    [this, cb, cull, plantLayer](const VsmCullData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_vsmCull);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        cmd.setPassConstants(cull);
                        const u32 a[6] = { ctx.srv(d.dirty), ctx.uav(d.counters), ctx.srv(d.table), ctx.uav(d.commands), ctx.uav(d.info), plantLayer ? 1u : 0u };
                        cmd.setPushConstants(a, 6);
                        cmd.dispatch(kVsmMaxDirty);
                    });

                // T10.6: far foliage casts with its impostors.
                RGBuffer pageCounters = vc.counters;
                detail::ImpostorSystem::ShadowPass impostorShadows{};
                if (imp.active && cb.vsmParams.w > 0.0f) impostorShadows = m_impostors->addShadowCullPass(graph, cb, imp, vu.dirty, pageCounters, vu.table, kVsmMaxDirty, plantLayer);

                detail::TerrainSystem::ShadowPass terrainShadows{};  // T11.1
                if (terrain.active) terrainShadows = m_terrain->addShadowCullPass(graph, cb, vu.dirty, pageCounters, vu.table, kVsmMaxDirty);

                struct VsmRenderData { RGTexture pool, layer; RGBuffer clearArgs, commands, counters, dirty, info, table; detail::ImpostorSystem::ShadowPass impostors; detail::TerrainSystem::ShadowPass terrain; };
                const auto readPageInputs = [&](RGBuilder& b, VsmRenderData& d) {
                    d.clearArgs = b.read(vu.clearArgs, RGAccess::IndirectArgs);
                    d.commands  = b.read(vc.commands, RGAccess::IndirectArgs);
                    d.counters  = b.read(pageCounters, RGAccess::IndirectArgs);
                    d.dirty     = b.read(vc.dirty);
                    d.info      = b.read(vc.info);
                    d.table     = b.read(vc.table);
                    readCuts(b);
                    b.read(meshletBuf);
                    b.read(meshletVerts);
                    b.read(meshletTris);
                    b.read(vertices);
                    if (impostorShadows.args.isValid()) d.impostors = { b.read(impostorShadows.pairs), b.read(impostorShadows.args, RGAccess::IndirectArgs) };
                    if (terrainShadows.valid()) d.terrain = { b.read(terrainShadows.list), b.read(terrainShadows.args, RGAccess::IndirectArgs) };
                };
                // Starts the dirty pages whose mode (Vsm.hlsl: direct, build, reuse) is in `modes`, cleared or with the static layer.
                const auto startPages = [this](const VsmRenderData& d, RGContext& ctx, PipelineHandle pso, u32 modes) {
                    ctx.cmd.setPipeline(pso);
                    if (!ctx.cmd.hasValidPipeline()) return;
                    const u32 c[4] = { ctx.srv(d.dirty), ctx.srv(d.table), modes, d.layer.isValid() ? ctx.srv(d.layer) : kInvalidIndex };
                    ctx.cmd.setPushConstants(c, 4);
                    ctx.cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), 1, ctx.buffer(d.clearArgs), 0, nullptr, 0);
                };
                // `half` 0: draws into the pages, 1: draws into the static layer.
                const auto drawPages = [this, cuts = tables.cutouts](const VsmRenderData& d, RGContext& ctx, u32 half) {
                    if (cuts)
                    {
                        ctx.cmd.setPipeline(m_vsmRenderCut);  // T16.7
                        if (ctx.cmd.hasValidPipeline())
                        {
                            const u32 r[2] = { ctx.srv(d.info), ctx.srv(d.table) };
                            ctx.cmd.setPushConstants(r, 2);
                            ctx.cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), kVsmMaxCommands, ctx.buffer(d.commands), u64{ half + 2 } * kVsmMaxCommands * 16,
                                &ctx.buffer(d.counters), half ? 36 : 32);
                        }
                    }
                    ctx.cmd.setPipeline(m_vsmRender);
                    if (!ctx.cmd.hasValidPipeline()) return;
                    const u32 r[2] = { ctx.srv(d.info), ctx.srv(d.table) };
                    ctx.cmd.setPushConstants(r, 2);
                    ctx.cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), kVsmMaxCommands, ctx.buffer(d.commands), u64{ half } * kVsmMaxCommands * 16,
                        &ctx.buffer(d.counters), half ? 16 : 4);
                    if (d.terrain.valid()) m_terrain->drawShadows(ctx, d.terrain, d.table, half);
                };
                RGTexture staticLayer{};
                if (m_vsmStaticPool.isValid())
                {
                    const RGTexture layer = graph.importTexture(m_vsmStaticPool);
                    staticLayer = graph.addPass<VsmRenderData>("VSM Static Layer", RGQueue::Graphics,
                        [&](RGBuilder& b, VsmRenderData& d) {
                            d.pool = b.write(layer, RGAccess::DepthWrite);
                            readPageInputs(b, d);
                        },
                        [this, cb, startPages, drawPages, plantLayer](const VsmRenderData& d, RGContext& ctx) {
                            const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.pool);
                            ctx.cmd.setRenderTargets({}, &dsv);
                            ctx.cmd.setViewportAndScissor(8192, 4096);
                            ctx.cmd.setPipeline(m_vsmClear);
                            if (!ctx.cmd.hasValidPipeline()) return;
                            ctx.cmd.setViewConstants(cb);
                            startPages(d, ctx, m_vsmClear, 2u);
                            drawPages(d, ctx, 1);
                            if (plantLayer && d.impostors.args.isValid()) m_impostors->drawShadows(ctx, d.impostors, d.table, 1);
                        }).pool;
                }
                const VsmRenderData& vr = graph.addPass<VsmRenderData>("VSM Render Pages", RGQueue::Graphics,
                    [&](RGBuilder& b, VsmRenderData& d) {
                        d.pool = b.write(pool, RGAccess::DepthWrite);
                        if (staticLayer.isValid()) d.layer = b.read(staticLayer);
                        readPageInputs(b, d);
                    },
                    [this, cb, startPages, drawPages](const VsmRenderData& d, RGContext& ctx) {
                        const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.pool);
                        ctx.cmd.setRenderTargets({}, &dsv);
                        ctx.cmd.setViewportAndScissor(8192, 4096);
                        ctx.cmd.setPipeline(m_vsmClear);
                        if (!ctx.cmd.hasValidPipeline()) return;
                        ctx.cmd.setViewConstants(cb);
                        startPages(d, ctx, m_vsmClear, 1u);
                        if (d.layer.isValid()) startPages(d, ctx, m_vsmCopy, 6u);
                        drawPages(d, ctx, 0);
                        if (d.impostors.args.isValid()) m_impostors->drawShadows(ctx, d.impostors, d.table, 0);
                    });

                const RGBuffer vsmRb = graph.importBuffer(m_vsmReadback[statsSlot]);
                struct VsmStatsData { RGBuffer src, dst; };
                graph.addPass<VsmStatsData>("VSM Stats", RGQueue::Graphics,
                    [&](RGBuilder& b, VsmStatsData& d) {
                        d.src = b.read(vr.counters, RGAccess::CopySource);
                        d.dst = b.write(vsmRb, RGAccess::CopyDest);
                        b.sideEffect();
                    },
                    [](const VsmStatsData& d, RGContext& ctx) {
                        ctx.cmd.flushBarriers();
                        ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0, 32);
                    });
                m_vsmPending[statsSlot] = true;
                vsmPool  = vr.pool;
                vsmTable = vr.table;
                vsmTags  = vu.tags;
            }
            fogIn.vsmPool  = vsmPool;
            fogIn.vsmTable = vsmTable;
            fogIn.vsmTags  = vsmTags;
            declareFog();

            // 4b1. GTAO from the visibility depth (applied to indirect light in the resolve). Declared
            // after the shadow pages so it runs while the async fog inject works on them.
            if (settings.gtao && !view.orthographic) aoTex = m_atmosphere->addGtaoPasses(graph, cb, vd.depth, width, height, settings.bentNormals);
            if (isPrimary) m_stats.gtaoActive = aoTex.isValid();
            // 4b1b. T9.2 screen-space sun contact shadows (min() with the VSM in the resolve)
            RGTexture contactTex{};
            if (settings.contactShadows && !view.orthographic) contactTex = m_atmosphere->addContactShadowPass(graph, cb, vd.depth, width, height);
            if (isPrimary) m_stats.contactShadowsActive = contactTex.isValid();
            if (isPrimary) m_stats.bentNormalsActive = aoTex.isValid() && settings.bentNormals;

            // 4b2. RT specular reflections (DXR 1.1 inline RayQuery + bilateral denoise)
            RGTexture rtReflTex{};
            const bool hybridRefl = settings.hybridReflections && m_hybridReflections->ready();  // T9.8: replaces this pass, runs after the resolve
            if (settings.rtReflections && !hybridRefl && rtReflReady && !view.orthographic && m_frameTlas.isValid())
            {
                struct RtReflTraceData { RGTexture vis, ddgiIrr, ddgiVis, raw; RGBuffer tlas, ddgiProbe, lightGrid, lightList; };
                const RtReflTraceData& rtt = graph.addPass<RtReflTraceData>("RT Reflections Trace", RGQueue::Graphics,
                    [&](RGBuilder& b, RtReflTraceData& d) { b.computePass();
                        d.vis  = b.read(vd.vis);
                        d.tlas = b.read(m_frameTlas, RGAccess::AccelerationStructure);
                        if (m_frameDdgiIrr.isValid())
                        {
                            d.ddgiIrr = b.read(m_frameDdgiIrr);
                            d.ddgiVis = b.read(m_frameDdgiVis);
                            if (m_frameDdgiProbe.isValid()) d.ddgiProbe = b.read(m_frameDdgiProbe);  // T9.4
                        }
                        if (m_frameLightGrid.isValid())
                        {
                            d.lightGrid = b.read(m_frameLightGrid);
                            d.lightList = b.read(m_frameLightList);
                        }
                        d.raw = b.write(b.createTexture("RtReflRaw", colorDesc), RGAccess::UnorderedAccess);
                        b.read(meshletBuf);
                        b.read(meshletVerts);
                        b.read(meshletTris);
                        b.read(vertices);
                        b.read(indices);
                        atmo.readSky(b);
                        for (const RGTexture& roofs : m_frameRoofs) if (roofs.isValid()) b.read(roofs);
                    },
                    [this, cb, width, height](const RtReflTraceData& d, RGContext& ctx) mutable {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_rtReflectTrace);
                        if (!cmd.hasValidPipeline()) return;
                        if (d.lightGrid.isValid())
                        {
                            cb.lightGridSrv = ctx.srv(d.lightGrid);
                            cb.lightListSrv = ctx.srv(d.lightList);
                        }
                        cb.tlasSrv = ctx.srv(d.tlas);
                        if (d.ddgiIrr.isValid())
                        {
                            cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                            cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                            if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                        }
                        cmd.setViewConstants(cb);
                        const u32 a[2] = { ctx.srv(d.vis), ctx.uav(d.raw) };
                        cmd.setPushConstants(a, 2);
                        cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                    });

                struct RtReflDenoiseData { RGTexture raw, depth, dst; };
                const RtReflDenoiseData& rtd = graph.addPass<RtReflDenoiseData>("RT Reflections Denoise", RGQueue::Graphics,
                    [&](RGBuilder& b, RtReflDenoiseData& d) { b.computePass();
                        d.raw   = b.read(rtt.raw);
                        d.depth = b.read(vd.depth);
                        d.dst   = b.write(b.createTexture("RtReflDenoised", colorDesc), RGAccess::UnorderedAccess);
                    },
                    [this, cb, width, height, fireflies = m_frameLightGrid.isValid()](const RtReflDenoiseData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_rtReflectDenoise);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[4] = { ctx.srv(d.raw), ctx.srv(d.depth), ctx.uav(d.dst), fireflies ? 1u : 0u };
                        cmd.setPushConstants(a, 4);
                        cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                    });
                rtReflTex = rtd.dst;
                cb.ddgiDims[3] |= 2u;
                if (isPrimary) m_stats.rtReflectionsActive = true;
            }

            // 4b3. T9.6 short-range diffuse GI: last frame's lit colour marched in screen space, short rays
            // where that has no answer. Debug views write their own colours into the history: rays only then.
            RGTexture giTex{};
            if (settings.shortRangeGi && taa)
            {
                detail::ShortRangeGiInputs gi{};
                gi.depth          = vd.depth;
                gi.vis            = vd.vis;
                gi.prevColor      = historyPrev;
                gi.prevColorValid = vp.historyValid && settings.debugView == DebugView::Lit;
                gi.cameraCut      = view.cameraCut;
                gi.radius         = std::clamp(settings.shortRangeGiRadius, 0.25f, 10.0f);
                if (settings.shortRangeGiRays && m_frameTlas.isValid()) gi.tlas = m_frameTlas;
                gi.ddgiIrr        = m_frameDdgiIrr;
                gi.ddgiVis        = m_frameDdgiVis;
                gi.ddgiProbe      = m_frameDdgiProbe;
                gi.lightGrid      = m_frameLightGrid;
                gi.lightList      = m_frameLightList;
                gi.geometry       = { meshletBuf, meshletVerts, meshletTris, vertices, indices };
                gi.readSky        = [atmo, all = m_frameRoofs[0], stay = m_frameRoofs[1]](RGBuilder& b) { atmo.readSky(b); if (all.isValid()) b.read(all); if (stay.isValid()) b.read(stay); };
                giTex = m_shortRangeGi->addPasses(graph, cb, gi, width, height, viewportId);
                if (isPrimary) m_stats.shortRangeGiRaysActive = giTex.isValid() && gi.tlas.isValid();
            }
            else if (isPrimary) m_stats.shortRangeGiRaysActive = false;
            if (isPrimary) m_stats.shortRangeGiActive = giTex.isValid();

            // 4c. material binning: classify pixels by material, prefix-sum the bins, scatter the
            //     pixel coordinates; the resolve then shades each bin with a coherent material
            //     and the shader permutation it needs (including custom MaterialGraph shaders).
            constexpr u32 kMaxMaterialBins = 4095;
            auto psoReady = [&](gfx::PipelineHandle h) { return h.isValid() && m_device.pipelines().get(h) != nullptr; };
            // Graph materials can only be shaded by the binned resolve, so binning is forced on, but
            // only when this view actually draws one (not merely because one exists in the project).
            const bool hasCustomGraphs = usesGraphMaterial && !tables.customGraphBins.empty();
            bool shadePsosReady = true;
            for (u32 p = 0; p < content::kShadePermCount; ++p)
            {
                if (!m_device.pipelines().canUse(m_matShade[0][p]) || !m_device.pipelines().canUse(m_matShade[1][p])) shadePsosReady = false;
            }
            const bool binning = (wantBins || hasCustomGraphs) && tables.materialCount > 0 && tables.materialCount <= kMaxMaterialBins &&
                                 psoReady(m_matClassify) && psoReady(m_matScatter) && shadePsosReady &&
                                 psoReady(m_clearBuffer);
            std::vector<std::pair<u32, gfx::PipelineHandle>> customBinPsos;
            if (binning && hasCustomGraphs)
            {
                const usize cap = (std::min<usize>)(graphBins.size(), 64);
                customBinPsos.reserve(cap);
                for (usize k = 0; k < cap; ++k)
                {
                    const auto [binIdx, graphId] = graphBins[k];
                    gfx::PipelineHandle h = ensureCustomMaterialPso(graphId);
                    if (!psoReady(h)) h = m_matShade[areaLightIndex.empty() ? 0 : 1][1];
                    else h = leanCustomMaterialPso(graphId, shadeFeatures);
                    customBinPsos.emplace_back(binIdx, h);
                }
            }
            if (isPrimary)
            {
                m_stats.materialBinning  = binning;
                m_stats.materialBins     = binTableCount;
                m_stats.texturedBins     = tables.permEnd[1] - tables.permEnd[0];
                m_stats.shadingModelBins = tables.extendedBins;
            }
            RGTexture binColor{}, binIds{}, binVelocity{}, binSssMask{};
            RGBuffer binCounts{}, binPrefix{}, binList{}, binArgs{};
            std::array<u32, content::kShadePermCount> permEnd{};
            for (u32 p = 0; p < content::kShadePermCount; ++p) permEnd[p] = binPermEnd[p];
            if (binning)
            {
                const u32 bins = binTableCount, binSrv = binTableSrv;
                // T8.6: one entry per (8x8 tile, bin); a tile holds at most 64 bins. Classify appends
                // unsorted 16-byte entries, the scatter reorders them into 12-byte (tile, pixel mask) entries.
                const u64 maxEntries = static_cast<u64>((width + 7) / 8) * ((height + 7) / 8) * (std::min)(bins, 64u);
                struct ClassifyData { RGTexture vis, color, ids, velocity, sssMask; RGBuffer counts, entries, prefix, args, coarse; };
                const ClassifyData& cd = graph.addPass<ClassifyData>("Material Classify", RGQueue::Graphics,
                    [&](RGBuilder& b, ClassifyData& d) { b.computePass();
                        d.vis      = b.read(vd.vis);
                        d.color    = b.write(b.createTexture("SceneColor", colorDesc), RGAccess::UnorderedAccess);
                        d.ids      = b.write(b.createTexture("EntityIds", idsDesc), RGAccess::UnorderedAccess);
                        d.velocity = b.write(b.createTexture("Velocity", velDesc), RGAccess::UnorderedAccess);
                        if (sssPassActive) d.sssMask = b.write(b.createTexture("SssMask", sssMaskDesc), RGAccess::UnorderedAccess);
                        d.counts   = b.write(b.createBuffer("MaterialBins.Counts", { (kMaxMaterialBins + 2) * 4ull, 0 }), RGAccess::UnorderedAccess);
                        d.entries  = b.write(b.createBuffer("MaterialBins.Entries", { maxEntries * 16, 0 }), RGAccess::UnorderedAccess);
                        d.prefix   = b.write(b.createBuffer("MaterialBins.Prefix", { (kMaxMaterialBins + 1) * 4ull, 0 }), RGAccess::UnorderedAccess);
                        if (shadingTileList.isValid()) d.coarse = b.read(shadingTileList);  // T15.4
                        d.args     = b.write(b.createBuffer("MaterialBins.Args", { 1024, 0 }), RGAccess::UnorderedAccess);
                        atmo.readSky(b);
                    },
                    [this, cb, width, height, bins, binSrv, permEnd](const ClassifyData& d, RGContext& ctx) mutable {
                        CommandList& cmd = ctx.cmd;
                        if (d.sssMask.isValid()) cb.sssMaskUav = ctx.uav(d.sssMask);
                        if (d.coarse.isValid()) cb.shadingTileSrv = ctx.srv(d.coarse);
                        cmd.flushBarriers();
                        for (RGTexture target : {d.color, d.velocity})
                        {
                            if ((static_cast<u32>(ctx.texture(target).desc.usage) & static_cast<u32>(TextureUsage::RenderTarget)) == 0u) continue;
                            ID3D12Resource* res = ctx.texture(target).resource.Get();
                            D3D12_RESOURCE_BARRIER b0{};
                            b0.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                            b0.Transition.pResource   = res;
                            b0.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                            b0.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
                            b0.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                            cmd.native()->ResourceBarrier(1, &b0);
                            cmd.native()->DiscardResource(res, nullptr);
                            std::swap(b0.Transition.StateBefore, b0.Transition.StateAfter);
                            cmd.native()->ResourceBarrier(1, &b0);
                        }
                        cmd.setPipeline(m_clearBuffer);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 c[2] = { ctx.uav(d.counts), bins + 2 };  // + the entry and finished-group counters
                        cmd.setPushConstants(c, 2);
                        cmd.dispatch((bins + 2 + 63) / 64);
                        cmd.uavBarrier(ctx.buffer(d.counts).resource.Get());
                        cmd.setPipeline(m_matClassify);
                        if (!cmd.hasValidPipeline()) return;
                        // The last classify group also runs the prefix sum and writes the indirect args (packed permEnd: bins <= 4095).
                        static_assert(content::kShadePermCount == 8 && kMaxMaterialBins <= 0xFFFF);
                        const u32 gx = ((width + 7) / 8 + 7) & ~7u, gy = ((height + 7) / 8 + 7) & ~7u;  // whole blocks of 8x8 tiles (ClassifyTile)
                        const u32 a[15] = { ctx.srv(d.vis), ctx.uav(d.color), ctx.uav(d.ids), ctx.uav(d.velocity), ctx.uav(d.counts), binSrv, ctx.uav(d.entries), bins,
                                            ctx.uav(d.prefix), ctx.uav(d.args), gx * gy,
                                            permEnd[0] | (permEnd[1] << 16), permEnd[2] | (permEnd[3] << 16), permEnd[4] | (permEnd[5] << 16), permEnd[6] | (permEnd[7] << 16) };
                        cmd.setPushConstants(a, 15);
                        cmd.dispatch(gx, gy);
                    });

                // Reorder the unsorted entries by bin; indirect, one thread per entry (args after the 8 + 64 shade args).
                struct ScatterData { RGBuffer entries, prefix, counts, args, list; };
                const ScatterData& sd = graph.addPass<ScatterData>("Material Scatter", RGQueue::Graphics,
                    [&](RGBuilder& b, ScatterData& d) { b.computePass();
                        d.entries = b.read(cd.entries);
                        d.prefix  = b.read(cd.prefix);
                        d.counts  = b.read(cd.counts);
                        d.args    = b.read(cd.args, RGAccess::IndirectArgs);
                        d.list    = b.write(b.createBuffer("MaterialBins.Tiles", { maxEntries * 12, 0 }), RGAccess::UnorderedAccess);
                    },
                    [this, cb, bins](const ScatterData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_matScatter);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[5] = { ctx.srv(d.entries), ctx.srv(d.prefix), ctx.srv(d.counts), ctx.uav(d.list), bins };
                        cmd.setPushConstants(a, 5);
                        cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), (static_cast<u64>(content::kShadePermCount) + 64) * 12ull, nullptr, 0);
                    });
                binColor    = cd.color;
                binIds      = cd.ids;
                binVelocity = cd.velocity;
                binSssMask  = cd.sssMask;
                binCounts   = cd.counts;
                binPrefix   = cd.prefix;
                binArgs     = cd.args;
                binList     = sd.list;
            }

            // T9.7: ReSTIR lights the surface after the resolve, which hands it over in two extra targets.
            detail::ManyLightsSurface restirSurface{};
            if (m_frameLightGrid.isValid())
                restirSurface = m_manyLights->beginView(graph, viewportId, width, height, cb.frameIndex, view.cameraCut, lightLayout);
            else if (isPrimary) m_manyLights->releaseViews();
            if (isPrimary)
            {
                m_stats.manyLightsActive  = restirSurface.surface.isValid();
                m_stats.emissiveTriangles = static_cast<u32>(emissiveTriangles.size());
            }

            // T9.8: hybrid reflections trace the shaded surface after the resolve.
            RGTexture reflSurface{};
            const bool reflRays = settings.rtReflections && m_frameTlas.isValid();
            if (hybridRefl && !view.orthographic && (settings.debugView == DebugView::Lit || settings.debugView == DebugView::RtReflections))
            {
                reflSurface = m_hybridReflections->beginView(graph, viewportId, width, height, cb.frameIndex, view.cameraCut);
                if (reflRays) cb.ddgiDims[3] |= 2u;
            }
            else if (isPrimary) m_hybridReflections->releaseViews();
            if (isPrimary)
            {
                m_stats.hybridReflectionsActive = reflSurface.isValid();
                if (reflSurface.isValid()) m_stats.rtReflectionsActive = reflRays;
            }

            // T19.1: the shaders without the code this view has no use for.
            std::array<gfx::PipelineHandle, 2 + content::kShadePermCount> shadePsos{};
            for (u32 kind = binning ? 1u : 0u; kind < (binning ? 2u + content::kShadePermCount : 2u); ++kind)
            {
                if (kind == 1u && !shadingTileArgs.isValid()) continue;
                if (kind >= 2u && permEnd[kind - 2] <= (kind == 2u ? 0u : permEnd[kind - 3])) continue;
                shadePsos[kind] = groupedBins && kind == 1u ? shadePipeline(shadeArea, shadeFeatures & ~24u, 1u) : groupedBins && kind == 2u ? simplePso : groupedBins && kind == 3u ? underFurPso : shadePipeline(shadeArea, shadeFeatures, kind);
            }
            if (isPrimary) m_stats.shadeFeatures = shadeFeatures;

            // 4d. material resolve: barycentrics from the visibility buffer + full shading
            struct ResolveData { RGTexture reflSurface, reflFactor, restirSurface, restirAlbedo, vis, color, ids, velocity, sssDiff, sssMask, sssAlbedo, atlas, vsmPool, ddgiIrr, ddgiVis, rtRefl, ao, gi, contact, contactDepth; RGBuffer grid, list, vsmTable, vsmTags, feedback, vtWanted, ddgiProbe;
                                 RGBuffer binCounts, binPrefix, binList, binArgs; RGBuffer tileArgs, tileList; };
            const ResolveData& rd = graph.addPass<ResolveData>("Material Resolve", RGQueue::Graphics,
                [&](RGBuilder& b, ResolveData& d) { b.computePass();
                    d.vis      = b.read(vd.vis);
                    if (streamFeedback.isValid()) d.feedback = b.write(streamFeedback, RGAccess::UnorderedAccess);
                    readVt(b);
                    if (vtWanted.isValid()) d.vtWanted = b.write(vtWanted, RGAccess::UnorderedAccess);
                    if (m_frameDdgiIrr.isValid())
                    {
                        d.ddgiIrr = b.read(m_frameDdgiIrr);
                        d.ddgiVis = b.read(m_frameDdgiVis);
                        if (m_frameDdgiProbe.isValid()) d.ddgiProbe = b.read(m_frameDdgiProbe);  // T9.4
                    }
                    if (rtReflTex.isValid()) d.rtRefl = b.read(rtReflTex);
                    if (aoTex.isValid()) d.ao = b.read(aoTex);
                    if (giTex.isValid()) d.gi = b.read(giTex);
                    if (restirSurface.surface.isValid())
                    {
                        RGTextureDesc albedoDesc = sssMaskDesc;  // RGBA8 UNORM at render resolution
                        d.restirSurface = b.write(restirSurface.surface, RGAccess::UnorderedAccess);
                        d.restirAlbedo  = b.write(b.createTexture("RestirAlbedo", albedoDesc), RGAccess::UnorderedAccess);
                    }
                    if (reflSurface.isValid())
                    {
                        RGTextureDesc factorDesc = colorDesc;
                        factorDesc.format = DXGI_FORMAT_R11G11B10_FLOAT;
                        d.reflSurface = b.write(reflSurface, RGAccess::UnorderedAccess);
                        d.reflFactor  = b.write(b.createTexture("ReflFactor", factorDesc), RGAccess::UnorderedAccess);
                    }
                    if (contactTex.isValid())
                    {
                        d.contact      = b.read(contactTex);
                        d.contactDepth = b.read(vd.depth);
                    }
                    atmo.readSky(b);
                    for (const RGTexture& roofs : m_frameRoofs) if (roofs.isValid()) b.read(roofs);
                    if (vsmPool.isValid())
                    {
                        d.vsmPool  = b.read(vsmPool);
                        d.vsmTable = b.read(vsmTable);
                        d.vsmTags  = b.read(vsmTags);
                    }
                    if (binning)
                    {
                        d.color     = b.write(binColor, RGAccess::UnorderedAccess);
                        d.ids       = b.write(binIds, RGAccess::UnorderedAccess);
                        d.velocity  = b.write(binVelocity, RGAccess::UnorderedAccess);
                        if (sssPassActive) d.sssMask = b.write(binSssMask, RGAccess::UnorderedAccess);
                        d.binCounts = b.read(binCounts);
                        d.binPrefix = b.read(binPrefix);
                        d.binList   = b.read(binList);
                        d.binArgs   = b.read(binArgs, RGAccess::IndirectArgs);
                    }
                    else
                    {
                        d.color    = b.write(b.createTexture("SceneColor", colorDesc), RGAccess::UnorderedAccess);
                        d.ids      = b.write(b.createTexture("EntityIds", idsDesc), RGAccess::UnorderedAccess);
                        d.velocity = b.write(b.createTexture("Velocity", velDesc), RGAccess::UnorderedAccess);
                        if (sssPassActive) d.sssMask = b.write(b.createTexture("SssMask", sssMaskDesc), RGAccess::UnorderedAccess);
                    }
                    if (shadingTileArgs.isValid())  // T15.4
                    {
                        d.tileArgs = b.read(shadingTileArgs, RGAccess::IndirectArgs);
                        d.tileList = b.read(shadingTileList);
                    }
                    if (sssPassActive)
                    {
                        d.sssDiff   = b.write(b.createTexture("SssDiffuse", sssDiffDesc), RGAccess::UnorderedAccess);
                        d.sssAlbedo = b.write(b.createTexture("SssAlbedo", sssMaskDesc), RGAccess::UnorderedAccess);
                    }
                    if (atlas.isValid()) d.atlas = b.read(atlas);
                    if (clusterGrid.isValid())
                    {
                        d.grid = b.read(clusterGrid);
                        d.list = b.read(clusterList);
                    }
                    b.read(meshletBuf);
                    b.read(meshletVerts);
                    b.read(meshletTris);
                    b.read(vertices);
                },
                [this, cb, width, height, shadingTileCount, permEnd, shadePsos, extendedBrdf = settings.extendedBrdf, bentNormals = settings.bentNormals, customBinPsos = std::move(customBinPsos)](const ResolveData& d, RGContext& ctx) mutable {
                    CommandList& cmd = ctx.cmd;
                    if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                    if (d.feedback.isValid()) cb.streamFeedbackUav = ctx.uav(d.feedback);
                    if (d.vtWanted.isValid()) cb.terrainSrv[2] = ctx.uav(d.vtWanted);
                    if (d.sssMask.isValid())
                    {
                        cb.sssDiffuseUav = ctx.uav(d.sssDiff);
                        cb.sssMaskUav    = ctx.uav(d.sssMask);
                        cb.sssAlbedoUav  = ctx.uav(d.sssAlbedo);
                    }
                    if (d.ddgiIrr.isValid())
                    {
                        cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                        cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                        if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                    }
                    if (d.rtRefl.isValid()) cb.rtReflectionSrv = ctx.srv(d.rtRefl);
                    if (d.gi.isValid()) cb.giSrv = ctx.srv(d.gi);
                    if (d.restirSurface.isValid())
                    {
                        cb.restirSurfaceUav = ctx.uav(d.restirSurface);
                        cb.restirAlbedoUav  = ctx.uav(d.restirAlbedo);
                        cb.manyLightFlags |= 1u;
                    }
                    if (d.reflSurface.isValid())
                    {
                        cb.reflSurfaceUav = ctx.uav(d.reflSurface);
                        cb.reflFactorUav  = ctx.uav(d.reflFactor);
                        cb.debugMode      = 0u;  // the reflection view replaces the image afterwards; ray hits read the lit one
                    }
                    if (d.contact.isValid())
                    {
                        cb.contactShadowSrv = ctx.srv(d.contact);
                        cb.contactDepthSrv  = ctx.srv(d.contactDepth);  // local lights: 8-step march in the resolve (Shading.hlsli)
                    }
                    if (d.ao.isValid())
                    {
                        cb.aoSrv = ctx.srv(d.ao);
                        cb.atmoFlags |= detail::kAtmoAo;
                        if (bentNormals) cb.atmoFlags |= detail::kAtmoBentNormal;
                    }
                    if (d.vsmPool.isValid())
                    {
                        cb.vsmPoolSrv      = ctx.srv(d.vsmPool);
                        cb.vsmPageTableSrv = ctx.srv(d.vsmTable);
                        cb.vsmTagSrv       = ctx.srv(d.vsmTags);
                    }
                    if (d.grid.isValid())
                    {
                        cb.clusterGridSrv  = ctx.srv(d.grid);
                        cb.clusterIndexSrv = ctx.srv(d.list);
                    }
                    // T15.4: the calm tiles, one pixel in four. They touch other pixels than the rest: no barrier.
                    const auto shadeCalmTiles = [&] {
                        cmd.setPipeline(shadePsos[1]);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const u32 a[6] = { ctx.srv(d.vis), ctx.uav(d.color), ctx.uav(d.ids), ctx.uav(d.velocity), ctx.srv(d.tileList), 4u + shadingTileCount };
                        cmd.setPushConstants(a, 6);
                        cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.tileArgs), 12, nullptr, 0);
                    };
                    if (d.binArgs.isValid())
                    {
                        // Built-in shading-model permutations:
                        //   0: Standard untextured, 1: Standard textured,
                        //   2..7: ClearCoat, Cloth, Anisotropic, Subsurface, TwoSidedFoliage, Hair (its code also shades fur, so it runs without the extended models too).
                        for (u32 p = 0; p < content::kShadePermCount; ++p)
                        {
                            const u32 firstBin = (p == 0) ? 0u : permEnd[p - 1];
                            const u32 endBin   = permEnd[p];
                            if (endBin <= firstBin) continue;
                            cmd.setPipeline(!extendedBrdf && p >= 2 && p != 7 ? m_matShade[(cb.manyLightFlags & 8u) != 0u ? 1 : 0][1] : shadePsos[2 + p]);
                            if (!cmd.hasValidPipeline()) return;
                            cmd.setViewConstants(cb);
                            const u32 a[9] = { ctx.srv(d.vis), ctx.uav(d.color), ctx.uav(d.ids), ctx.uav(d.velocity), ctx.srv(d.binPrefix),
                                               ctx.srv(d.binCounts), ctx.srv(d.binList), firstBin, endBin };
                            cmd.setPushConstants(a, 9);
                            cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.binArgs), p * 12ull, nullptr, 0);
                        }
                        // Custom MaterialGraph permutations: one indirect dispatch per custom bin
                        for (usize k = 0; k < customBinPsos.size(); ++k)
                        {
                            const auto [binIdx, pso] = customBinPsos[k];
                            cmd.setPipeline(pso);
                            if (!cmd.hasValidPipeline()) continue;
                            cmd.setViewConstants(cb);
                            const u32 a[9] = { ctx.srv(d.vis), ctx.uav(d.color), ctx.uav(d.ids), ctx.uav(d.velocity), ctx.srv(d.binPrefix),
                                               ctx.srv(d.binCounts), ctx.srv(d.binList), binIdx, binIdx + 1u };
                            cmd.setPushConstants(a, 9);
                            cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.binArgs), (static_cast<u64>(content::kShadePermCount) + k) * 12ull, nullptr, 0);
                        }
                        if (d.tileArgs.isValid()) shadeCalmTiles();
                        return;
                    }
                    cmd.flushBarriers();
                    for (RGTexture target : {d.color, d.velocity})
                    {
                        if ((static_cast<u32>(ctx.texture(target).desc.usage) & static_cast<u32>(TextureUsage::RenderTarget)) == 0u) continue;
                        ID3D12Resource* res = ctx.texture(target).resource.Get();
                        D3D12_RESOURCE_BARRIER b0{};
                        b0.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        b0.Transition.pResource   = res;
                        b0.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
                        b0.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
                        b0.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        cmd.native()->ResourceBarrier(1, &b0);
                        cmd.native()->DiscardResource(res, nullptr);
                        std::swap(b0.Transition.StateBefore, b0.Transition.StateAfter);
                        cmd.native()->ResourceBarrier(1, &b0);
                    }
                    cmd.setPipeline(shadePsos[0]);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 args[6] = { ctx.srv(d.vis), ctx.uav(d.color), ctx.uav(d.ids), ctx.uav(d.velocity), d.tileList.isValid() ? ctx.srv(d.tileList) : kInvalidIndex, 4u + shadingTileCount };
                    cmd.setPushConstants(args, 6);
                    if (!d.tileArgs.isValid())
                    {
                        cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                        return;
                    }
                    cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.tileArgs), 0, nullptr, 0);
                    shadeCalmTiles();
                });
            if (rd.feedback.isValid()) streamFeedback = rd.feedback;
            if (rd.vtWanted.isValid()) vtWanted = rd.vtWanted;
            sceneColor    = rd.color;
            sceneIds      = rd.ids;
            sceneVelocity = rd.velocity;
            sceneDepth    = vd.depth;
            sssDiffuse    = rd.sssDiff;
            sssMask       = rd.sssMask;
            sssAlbedo     = rd.sssAlbedo;
            if (rd.restirSurface.isValid())
            {
                detail::ManyLightsInputs ml{};
                ml.color     = sceneColor;
                ml.depth     = vd.depth;
                ml.velocity  = sceneVelocity;
                ml.tlas      = m_frameTlas;
                ml.lights    = { m_frameLightGrid, m_frameLightList };
                ml.reference = settings.manyLightsReference;
                ml.denoise   = !settings.manyLightsReference;
                sceneColor   = m_manyLights->addLightingPasses(graph, cb, viewportId, { rd.restirSurface, rd.restirAlbedo }, ml);
            }
            if (rd.reflSurface.isValid())
            {
                detail::ReflectionInputs rf{};
                rf.surface     = rd.reflSurface;
                rf.factor      = rd.reflFactor;
                rf.color       = sceneColor;
                rf.depth       = vd.depth;
                rf.velocity    = sceneVelocity;
                rf.vis         = vd.vis;
                if (taa && vp.historyValid && settings.debugView == DebugView::Lit) rf.prevColor = historyPrev;
                if (reflRays) rf.tlas = m_frameTlas;
                rf.screenTrace = settings.screenReflections;
                rf.showOnly    = settings.debugView == DebugView::RtReflections;
                rf.ddgiIrr     = m_frameDdgiIrr;
                rf.ddgiVis     = m_frameDdgiVis;
                rf.ddgiProbe   = m_frameDdgiProbe;
                rf.lightGrid   = m_frameLightGrid;
                rf.lightList   = m_frameLightList;
                rf.geometry    = { meshletBuf, meshletVerts, meshletTris, vertices, indices };
                rf.readSky     = [atmo, all = m_frameRoofs[0], stay = m_frameRoofs[1]](RGBuilder& b) { atmo.readSky(b); if (all.isValid()) b.read(all); if (stay.isValid()) b.read(stay); };
                sceneColor     = m_hybridReflections->addPasses(graph, cb, viewportId, rf);
            }
        }
        else
        {
            detail::TerrainSystem::Patches terrainPatches{};  // T11.1
            if (terrain.active) terrainPatches = m_terrain->addListPass(graph, cb, terrain, cullBytes, 0, 1, "Terrain Culling");
            // T17.1: graph materials are only graph-shaded when the per-permutation forward bin
            // list exists (forward binning puts them in region kFwdGraphBin). One forward PSO per graph;
            // each redraws that region and keeps only its own bin's pixels (Forward.hlsl discard).
            std::vector<std::pair<u32, gfx::PipelineHandle>> fwdGraphPsos;
            if (forwardBinning && usesGraphMaterial && !tables.customGraphBins.empty())
            {
                const usize cap = (std::min<usize>)(tables.customGraphBins.size(), 64);
                fwdGraphPsos.reserve(cap);
                for (usize k = 0; k < cap; ++k)
                {
                    const auto [binIdx, graphId] = tables.customGraphBins[k];
                    gfx::PipelineHandle h = ensureCustomMaterialForwardPso(graphId, sssPassActive);
                    if (h.isValid() && m_device.pipelines().get(h)) fwdGraphPsos.emplace_back(binIdx, h);
                }
            }
            bool cuts = tables.cutouts && ready(m_forwardDepthCut);  // T16.7
            if (tables.cutouts) for (u32 p = 0; p <= content::kShadePermCount; ++p) cuts &= ready(forwardCut(sssPassActive, p));
            struct ForwardData { detail::TerrainSystem::Patches terrain; RGTexture rate, color, ids, velocity, sssDiff, sssMask, sssAlbedo, depth, atlas, ddgiIrr, ddgiVis; RGBuffer commands, counts, grid, list, feedback, vtWanted, ddgiProbe; };
            const ForwardData& fwd = graph.addPass<ForwardData>("Forward Opaque", RGQueue::Graphics,
                [&](RGBuilder& b, ForwardData& d) {
                    if (shadingRateImage.isValid()) d.rate = b.read(shadingRateImage, RGAccess::ShadingRate);  // T15.4
                    d.color    = b.write(b.createTexture("SceneColor", colorDesc), RGAccess::RenderTarget);
                    d.ids      = b.write(b.createTexture("EntityIds", idsDesc), RGAccess::RenderTarget);
                    d.velocity = b.write(b.createTexture("Velocity", velDesc), RGAccess::RenderTarget);
                    if (sssPassActive)
                    {
                        d.sssDiff   = b.write(b.createTexture("SssDiffuse", sssDiffDesc), RGAccess::RenderTarget);
                        d.sssMask   = b.write(b.createTexture("SssMask", sssMaskDesc), RGAccess::RenderTarget);
                        d.sssAlbedo = b.write(b.createTexture("SssAlbedo", sssMaskDesc), RGAccess::RenderTarget);
                    }
                    d.depth    = b.write(b.createTexture("SceneDepth", depthDesc), RGAccess::DepthWrite);
                    d.commands = b.read(culled.commands, RGAccess::IndirectArgs);
                    d.counts   = b.read(culled.counts, RGAccess::IndirectArgs);
                    if (streamFeedback.isValid()) d.feedback = b.write(streamFeedback, RGAccess::UnorderedAccess);
                    readVt(b);
                    if (vtWanted.isValid()) d.vtWanted = b.write(vtWanted, RGAccess::UnorderedAccess);
                    if (m_frameDdgiIrr.isValid())
                    {
                        d.ddgiIrr = b.read(m_frameDdgiIrr);
                        d.ddgiVis = b.read(m_frameDdgiVis);
                        if (m_frameDdgiProbe.isValid()) d.ddgiProbe = b.read(m_frameDdgiProbe);  // T9.4
                    }
                    if (atlas.isValid()) d.atlas = b.read(atlas);
                    if (clusterGrid.isValid())
                    {
                        d.grid = b.read(clusterGrid);
                        d.list = b.read(clusterList);
                    }
                    b.read(indices, RGAccess::IndexBuffer);
                    b.read(vertices);
                    if (terrainPatches.args.isValid()) d.terrain = { b.read(terrainPatches.list), b.read(terrainPatches.args, RGAccess::IndirectArgs) };
                    atmo.readSky(b);
                    for (const RGTexture& roofs : m_frameRoofs) if (roofs.isValid()) b.read(roofs);
                },
                [this, cb, width, height, instanceCount, sssPassActive, forwardBinning, prepass = settings.forwardDepthPrepass,
                 fwdGraphPsos = std::move(fwdGraphPsos), binSrv = tables.materialBinSrv,
                 cuts, indexBuffer = m_assets.indexBuffer()](const ForwardData& d, RGContext& ctx) mutable {
                    CommandList& cmd = ctx.cmd;
                    if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                    if (d.feedback.isValid()) cb.streamFeedbackUav = ctx.uav(d.feedback);
                    if (d.vtWanted.isValid()) cb.terrainSrv[2] = ctx.uav(d.vtWanted);
                    if (d.ddgiIrr.isValid())
                    {
                        cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                        cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                        if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                    }
                    if (d.grid.isValid())
                    {
                        cb.clusterGridSrv  = ctx.srv(d.grid);
                        cb.clusterIndexSrv = ctx.srv(d.list);
                    }
                    const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                    const f32 black[4] = { 0, 0, 0, 0 };
                    if (sssPassActive)
                    {
                        const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[6] = {
                            ctx.rtv(d.color), ctx.rtv(d.ids), ctx.rtv(d.velocity),
                            ctx.rtv(d.sssDiff), ctx.rtv(d.sssMask), ctx.rtv(d.sssAlbedo)
                        };
                        for (const auto& r : rtvs) cmd.clearRenderTarget(r, black);
                        cmd.clearDepthStencil(dsv, 0.0f);
                        cmd.setRenderTargets(rtvs, &dsv);
                    }
                    else
                    {
                        const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[3] = { ctx.rtv(d.color), ctx.rtv(d.ids), ctx.rtv(d.velocity) };
                        for (const auto& r : rtvs) cmd.clearRenderTarget(r, black);
                        cmd.clearDepthStencil(dsv, 0.0f);
                        cmd.setRenderTargets(rtvs, &dsv);
                    }
                    cmd.setViewportAndScissor(width, height);
                    cmd.setPipeline(cuts ? m_fwdCut[sssPassActive ? 1 : 0][content::kShadePermCount] : sssPassActive ? m_forwardSss : m_forward);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    cmd.setIndexBuffer(ctx.device().get(indexBuffer));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    if (prepass)
                    {
                        // T17.1: depth-only draws first, so every pixel shader below runs only for
                        // surfaces that end up visible (early-Z) whatever the instance order is.
                        cmd.setPipeline(cuts ? m_forwardDepthCut : m_forwardDepth);
                        if (cmd.hasValidPipeline())
                        {
                            if (!forwardBinning)
                            {
                                cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands), 0, &ctx.buffer(d.counts), 0);
                            }
                            else
                            {
                                for (u32 p = 0; p < kFwdBins; ++p)
                                    cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                                                        u64{ kMaxViews + p } * instanceCount * kDrawCommandStride, &ctx.buffer(d.counts), u64{ kFwdBinSlot + p } * 4);
                            }
                        }
                    }
                    if (d.rate.isValid()) cmd.setShadingRateImage(ctx.texture(d.rate).resource.Get());
                    if (!forwardBinning)
                    {
                        cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands), 0, &ctx.buffer(d.counts), 0);
                    }
                    else
                    {
                        // T8.6: one ExecuteIndirect per shading permutation; perm 8 (graph materials) keeps the dynamic PSO.
                        for (u32 p = 0; p < kFwdBins; ++p)
                        {
                            cmd.setPipeline(cuts ? m_fwdCut[sssPassActive ? 1 : 0][p] : p < content::kShadePermCount ? m_fwdBin[sssPassActive ? 1 : 0][p] : (sssPassActive ? m_forwardSss : m_forward));
                            cmd.setViewConstants(cb);
                            cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                                                u64{ kMaxViews + p } * instanceCount * kDrawCommandStride, &ctx.buffer(d.counts), u64{ kFwdBinSlot + p } * 4);
                        }
                        // T17.1: re-shade the graph region with each graph's own pixel shader.
                        for (const auto& [binIdx, pso] : fwdGraphPsos)
                        {
                            cmd.setPipeline(pso);
                            cmd.setViewConstants(cb);
                            const u32 ga[2] = { binSrv, binIdx };
                            cmd.setPushConstants(ga, 2);
                            cmd.executeIndirect(ctx.device().drawIndexedIndirectSignature(), instanceCount, ctx.buffer(d.commands),
                                                u64{ kMaxViews + kFwdGraphBin } * instanceCount * kDrawCommandStride, &ctx.buffer(d.counts), u64{ kFwdBinSlot + kFwdGraphBin } * 4);
                        }
                    }

                    if (d.terrain.args.isValid()) m_terrain->drawForward(ctx, d.terrain, sssPassActive);
                    if (d.rate.isValid()) cmd.setShadingRateImage(nullptr);

                    cmd.setPipeline(sssPassActive ? m_skySss : m_sky);
                    if (cmd.hasValidPipeline()) cmd.draw(3);
                });
            if (fwd.feedback.isValid()) streamFeedback = fwd.feedback;
            if (fwd.vtWanted.isValid()) vtWanted = fwd.vtWanted;
            sceneColor    = fwd.color;
            sceneIds      = fwd.ids;
            sceneVelocity = fwd.velocity;
            sceneDepth    = fwd.depth;
            sssDiffuse    = fwd.sssDiff;
            sssMask       = fwd.sssMask;
            sssAlbedo     = fwd.sssAlbedo;
        }

        // ---- 4d1. Screen-space Burley normalized diffusion subsurface scattering (Phase 8, T8.2) ----
        if (sssPassActive && sssDiffuse.isValid() && sssMask.isValid() && sssAlbedo.isValid())
        {
            struct SssHData { RGTexture diff, mask, temp; };
            const SssHData& sh = graph.addPass<SssHData>("SSS Horizontal", RGQueue::Graphics,
                [&](RGBuilder& b, SssHData& d) { b.computePass();
                    d.diff  = b.read(sssDiffuse);
                    d.mask  = b.read(sssMask);
                    d.temp  = b.write(b.createTexture("SssTemp", sssDiffDesc), RGAccess::UnorderedAccess);
                },
                [this, cb, width, height](const SssHData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_sssHorizontal);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[5] = { ctx.srv(d.diff), ctx.srv(d.mask), ctx.uav(d.temp), width, height };
                    cmd.setPushConstants(a, 5);
                    cmd.dispatch((width + 31) / 32, (height + 3) / 4);
                });

            struct SssVData { RGTexture temp, mask, albedo, color; };
            const SssVData& sv = graph.addPass<SssVData>("SSS Vertical", RGQueue::Graphics,
                [&](RGBuilder& b, SssVData& d) { b.computePass();
                    d.temp   = b.read(sh.temp);
                    d.mask   = b.read(sssMask);
                    d.albedo = b.read(sssAlbedo);
                    d.color  = b.write(sceneColor, RGAccess::UnorderedAccess);
                },
                [this, cb, width, height](const SssVData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_sssVertical);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 a[6] = { ctx.srv(d.temp), ctx.srv(d.mask), ctx.srv(d.albedo), ctx.uav(d.color), width, height };
                    cmd.setPushConstants(a, 6);
                    cmd.dispatch((width + 3) / 4, (height + 31) / 32);
                });
            sceneColor = sv.color;
        }

        const bool keepFoam = vp.foamValid && vp.prevValid && !view.cameraCut;
        vp.foamValid = false;
        const bool keepWakes=vp.wakeValid && vp.prevValid && !view.cameraCut;
        vp.wakeValid=false;
        RGTexture wetPixels{};   // T12.4: 1 where the camera looks through water
        if ((settings.ocean || settings.rivers) && litView && sceneColor.isValid())
        {
            const OceanComponent* ocean = nullptr;
            if (settings.ocean) reg.each<OceanComponent>([&](ecs::EntityId, OceanComponent& o) { ocean = &o; });
            bool inland=false;
            if (settings.rivers)
            {
                reg.each<RiverComponent>([&](ecs::EntityId,RiverComponent&) { inland=true; });
                reg.each<LakeComponent>([&](ecs::EntityId,LakeComponent&) { inland=true; });
            }
            if (ocean || inland)
            {
                if (!m_ocean) m_ocean = std::make_unique<detail::OceanSystem>(m_device);
                detail::WaterInputs water{};
                if (inland) water.inland=m_ocean->prepare(scene,renderOrigin);
                water.inland.sea=ocean!=nullptr;
                if (water.inland.strips)
                {
                    auto& f=water.inland;
                    for (auto& h : vp.wakes) if (!h.isValid())
                    {
                        TextureDesc td{};
                        td.width=td.height=256;
                        td.format=DXGI_FORMAT_R16G16_FLOAT;
                        td.usage=TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                        td.name="RiverWake";
                        h=m_device.createTexture(td);
                    }
                    f.previous=graph.importTexture(vp.wakes[vp.wakeIndex]);
                    vp.wakeIndex^=1;
                    f.next=graph.importTexture(vp.wakes[vp.wakeIndex]);
                    DVec3 center{std::round(view.position.x*8)/8,0,std::round(view.position.z*8)/8};
                    auto delta=(center-vp.wakeCenter).toFloat();
                    auto local=(center-renderOrigin).toFloat();
                    f.center={local.x,local.z,delta.x*8,delta.z*8};
                    f.reset=!keepWakes;
                    vp.wakeCenter=center;
                    vp.wakeValid=true;
                    Vec4 impulses[32];
                    u32 slot=0;
                    auto push=[&](ecs::EntityId id,DVec3 p,float radius) {
                        auto rel=(p-center).toFloat();
                        if (slot>=32 || std::abs(rel.x)>16 || std::abs(rel.z)>16) return;
                        auto& last=vp.contacts[slot++];
                        float travel=keepWakes && last.key==id.pack() ? (p-last.position).toFloat().length() : 0.f;
                        last={id.pack(),p};
                        if (travel>0.0001f && travel<2 && m_ocean->intersectsWater((p-renderOrigin).toFloat(),radius))
                            impulses[f.count++]={rel.x,rel.z,std::clamp(radius,0.2f,2.f),std::min(travel,0.08f)};
                    };
                    reg.each<CharacterControllerComponent,TransformComponent>([&](ecs::EntityId id,CharacterControllerComponent& c,TransformComponent& t) {
                        push(id,t.worldPosition+DVec3{0,c.radius,0},c.radius*1.5f);
                    });
                    reg.each<RigidBodyComponent,TransformComponent>([&](ecs::EntityId id,RigidBodyComponent& b,TransformComponent& t) {
                        if (b.bodyType!=RigidBodyType::Static && !reg.has<CharacterControllerComponent>(id))
                            push(id,t.worldPosition,0.5f*std::max(t.scale.x,t.scale.z));
                    });
                    reg.each<GrassPusherComponent,TransformComponent>([&](ecs::EntityId id,GrassPusherComponent& c,TransformComponent& t) {
                        push(id,t.worldPosition,c.radius);
                    });
                    if (f.count) f.impulseSrv=m_device.uploadFrameStructured(impulses,f.count);
                }
                OceanComponent fresh{};
                fresh.wind=4;
                if (!ocean)
                {
                    ocean = &fresh;
                    bool first = true;
                    reg.each<RiverComponent>([&](ecs::EntityId, RiverComponent& r) { if (first) { fresh.absorption = r.absorption; fresh.crestGlow = r.crestGlow; } first = false; });
                }
                if (settings.waterShading && m_device.pipelines().get(m_refractionCopy))
                {
                    water.copy = m_refractionCopy;
                    water.lighting = fogIn;
                    if (settings.rtReflections) water.tlas = m_frameTlas;
                    if (!vp.oceanFoam.isValid())
                    {
                        TextureDesc td{};
                        td.width = 128;
                        td.height = 384;
                        td.format = DXGI_FORMAT_R32_FLOAT;
                        td.usage = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                        td.name = "OceanFoam";
                        vp.oceanFoam = m_device.createTexture(td);
                    }
                    // End the in-place UAV update before next frame's first read.
                    water.foam = graph.importTexture(vp.oceanFoam, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                    water.keepFoam = keepFoam;
                    if (settings.underwater && !view.orthographic)
                    {
                        const Vec3 eye=(view.position-renderOrigin).toFloat();
                        if (const auto level=water.inland.strips ? m_ocean->inlandLevel(eye) : std::nullopt)
                        {
                            water.under=true;
                            water.underLevel=*level;
                        }
                        else if (water.inland.sea && eye.y<ocean->seaLevel+0.5f+0.12f*std::clamp(ocean->wind,0.f,30.f))   // below the highest crests
                        {
                            water.under=water.underSea=true;
                            water.underLevel=ocean->seaLevel;
                        }
                    }
                }
                auto waterView=cb;
                if (view.waterTime>=0) waterView.cameraPos.w=view.waterTime;
                vp.foamValid = m_ocean->draw(graph, waterView, atmo, water, *ocean, renderOrigin,
                              vp.prevValid && !view.cameraCut ? vp.previousOceanTime : shaderTime,
                              width, height, sceneColor, sceneDepth, sceneVelocity, wetPixels);
                if (isPrimary) m_stats.underwater = wetPixels.isValid();
            }
        }
        vp.previousOceanTime = shaderTime;

        // ---- 4d2. sky background, aerial perspective and volumetric fog on the HDR scene colour ----
        if (litView && sceneColor.isValid())
        {
            declareClouds(sceneDepth);  // forward path: after the opaque pass (needs its depth)
            declareFog();  // forward path: after the opaque pass, which reads the same inputs in pixel shaders
            sceneColor = m_atmosphere->addApplyPasses(graph, cb, atmo, sceneColor, sceneDepth, fogVolume, clouds, wetPixels, &fogIn);
            if (godRays)
                sceneColor = m_atmosphere->addGodRayPasses(graph, cb, sceneColor, sceneDepth, fogVolume, wetPixels, fogIn, viewportId,
                                                           env.godRayDensity * (1.0f + cb.weatherParams.x), env.godRayRange, view.cameraCut);  // damp air shows them more
            if (isPrimary) m_stats.godRays = godRays;
            if (isPrimary)
            {
                const auto& as = m_atmosphere->stats();
                m_stats.volumetricFog = as.volumetricFog;
                m_stats.volumetricClouds = as.clouds;
                m_stats.cirrus = as.cirrus;
                m_stats.cloudShadowFar = as.clouds && settings.cloudShadowFar;
                m_stats.cloudsAsync = as.clouds && !(settings.adaptiveCloudQueue && (m_cloudsOnGraphics || !useMeshlets));
                m_stats.cloudDims[0] = as.cloudDims[0];
                m_stats.cloudDims[1] = as.cloudDims[1];
                std::copy(std::begin(as.fogDims), std::end(as.fogDims), std::begin(m_stats.fogFroxels));
            }
        }

        // ---- 4d3. Forward translucents (T8.3): after fog/clouds, sorted back to front, own per-pixel fog ----
        RGTexture reactiveMask{};
        const usize translucentCount = m_translucentDraws.size() - translucentBegin;
        if (translucentCount > 0 && sceneColor.isValid() && sceneDepth.isValid() &&
            m_device.pipelines().get(m_translucent) && m_device.pipelines().get(m_refractionCopy) && m_device.pipelines().get(m_refractionDown))
        {
            const auto first = m_translucentDraws.begin() + static_cast<std::ptrdiff_t>(translucentBegin);
            std::sort(first, m_translucentDraws.end(), [](const TranslucentDraw& a, const TranslucentDraw& b) { return a.distSq > b.distSq; });

            // Mip-chained copy of the opaque (fogged) scene colour: roughness picks the mip.
            struct RefrData { RGTexture color, mips; };
            const RefrData& rf = graph.addPass<RefrData>("Refraction Mips", RGQueue::Graphics,
                [&](RGBuilder& b, RefrData& d) { b.computePass();
                    RGTextureDesc md{};
                    md.width     = width;
                    md.height    = height;
                    md.mipLevels = 6;
                    md.format    = DXGI_FORMAT_R16G16B16A16_FLOAT;
                    d.color = b.read(sceneColor);
                    d.mips  = b.write(b.createTexture("RefractionMips", md), RGAccess::UnorderedAccess);
                },
                [this, cb, width, height](const RefrData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_refractionCopy);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 c[4] = { ctx.srv(d.color), ctx.uav(d.mips, 0), width, height };
                    cmd.setPushConstants(c, 4);
                    cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                    ID3D12Resource* res = ctx.texture(d.mips).resource.Get();
                    const u32 mips = ctx.texture(d.mips).desc.mipLevels;
                    cmd.setPipeline(m_refractionDown);
                    if (!cmd.hasValidPipeline()) return;
                    for (u32 m = 1; m < mips; ++m)
                    {
                        const u32 sw = (std::max)(1u, width >> (m - 1)), sh = (std::max)(1u, height >> (m - 1));
                        const u32 dw = (std::max)(1u, width >> m), dh = (std::max)(1u, height >> m);
                        cmd.uavBarrier(res);
                        const u32 r[6] = { ctx.uav(d.mips, m - 1), ctx.uav(d.mips, m), sw, sh, dw, dh };
                        cmd.setPushConstants(r, 6);
                        cmd.dispatch((dw + 7) / 8, (dh + 7) / 8);
                    }
                });

            struct TransData { RGTexture rate, color, reactive, depth, mips, fog, atlas, ddgiIrr, ddgiVis; RGBuffer grid, list, ddgiProbe; };
            const TransData& tr = graph.addPass<TransData>("Translucent Forward", RGQueue::Graphics,
                [&](RGBuilder& b, TransData& d) {
                    if (shadingRateImage.isValid()) d.rate = b.read(shadingRateImage, RGAccess::ShadingRate);
                    d.color = b.write(sceneColor, RGAccess::RenderTarget);
                    RGTextureDesc rd{};
                    rd.width  = width;
                    rd.height = height;
                    rd.format = DXGI_FORMAT_R8_UNORM;
                    d.reactive = b.write(b.createTexture("ReactiveMask", rd), RGAccess::RenderTarget);
                    d.depth = b.read(sceneDepth);
                    d.mips  = b.read(rf.mips);
                    if (fogVolume.isValid()) d.fog = b.read(fogVolume);
                    if (atlas.isValid()) d.atlas = b.read(atlas);
                    if (m_frameDdgiIrr.isValid())
                    {
                        d.ddgiIrr = b.read(m_frameDdgiIrr);
                        d.ddgiVis = b.read(m_frameDdgiVis);
                        if (m_frameDdgiProbe.isValid()) d.ddgiProbe = b.read(m_frameDdgiProbe);  // T9.4
                    }
                    if (clusterGrid.isValid())
                    {
                        d.grid = b.read(clusterGrid);
                        d.list = b.read(clusterList);
                    }
                    b.read(indices, RGAccess::IndexBuffer);
                    b.read(vertices);
                    atmo.readSky(b);
                    if (atmo.aerial.isValid()) b.read(atmo.aerial);
                },
                [this, cb, width, height, begin = translucentBegin, count = translucentCount, indexBuffer = m_assets.indexBuffer()](const TransData& d, RGContext& ctx) mutable {
                    CommandList& cmd = ctx.cmd;
                    if (d.atlas.isValid()) cb.shadowAtlasSrv = ctx.srv(d.atlas);
                    if (d.ddgiIrr.isValid())
                    {
                        cb.ddgiIrradianceSrv = ctx.srv(d.ddgiIrr);
                        cb.ddgiVisibilitySrv = ctx.srv(d.ddgiVis);
                        if (d.ddgiProbe.isValid()) cb.ddgiProbeSrv = ctx.srv(d.ddgiProbe);
                    }
                    if (d.grid.isValid())
                    {
                        cb.clusterGridSrv  = ctx.srv(d.grid);
                        cb.clusterIndexSrv = ctx.srv(d.list);
                    }
                    const D3D12_CPU_DESCRIPTOR_HANDLE rtvs[2] = { ctx.rtv(d.color), ctx.rtv(d.reactive) };
                    const f32 zero[4] = { 0, 0, 0, 0 };
                    cmd.clearRenderTarget(rtvs[1], zero);
                    cmd.setRenderTargets(rtvs, nullptr);
                    cmd.setViewportAndScissor(width, height);
                    cmd.setPipeline(m_translucent);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    cmd.setIndexBuffer(ctx.device().get(indexBuffer));
                    cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    if (d.rate.isValid()) cmd.setShadingRateImage(ctx.texture(d.rate).resource.Get());
                    u32 push[5] = { 0, ctx.srv(d.mips), ctx.texture(d.mips).desc.mipLevels, ctx.srv(d.depth), d.fog.isValid() ? ctx.srv(d.fog) : kInvalidIndex };
                    for (usize i = begin; i < begin + count; ++i)
                    {
                        const TranslucentDraw& t = m_translucentDraws[i];
                        push[0] = t.instance;  // DrawId(): the indirect signature normally writes dword 0
                        cmd.setPushConstants(push, 5, 0);
                        cmd.drawIndexed(t.indexCount, 1, t.firstIndex, 0, 0);
                    }
                    if (d.rate.isValid()) cmd.setShadingRateImage(nullptr);
                });
            sceneColor   = tr.color;
            reactiveMask = tr.reactive;
        }

        if (vtWanted.isValid()) m_terrain->vt()->addReadback(graph, vtWanted);  // T11.2

        // ---- 4d. T14.2: save opaque+water reversed-Z depth for next frame's GPU particle collisions ----
        if (prevSceneDepthNode.isValid() && m_device.pipelines().get(m_hzbCopy) != nullptr)
        {
            struct PrevDepthCopyData { RGTexture src, dst; };
            graph.addPass<PrevDepthCopyData>("Particle PrevDepth Copy", RGQueue::Graphics,
                [&](RGBuilder& b, PrevDepthCopyData& d) {
                    b.computePass();
                    d.src = b.read(sceneDepth);
                    d.dst = b.write(prevSceneDepthNode, RGAccess::UnorderedAccess);
                    b.sideEffect();
                },
                [this, cb, width, height](const PrevDepthCopyData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_hzbCopy);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 c[4] = { ctx.srv(d.src), ctx.uav(d.dst, 0), width, height };
                    cmd.setPushConstants(c, 4);
                    cmd.dispatch((width + 7) / 8, (height + 7) / 8);
                });
            vp.prevSceneDepthValid = true;
        }

        // ---- 4e. GPU Particles (lit/unlit billboards, flipbooks, ribbons/trails, mesh particles) ----
        if (m_particles && litView && (!particleFrame.jobs.empty() || !particleFrame.ribbonJobs.empty()))
        {
            ParticleLightingInputs partLight{};
            partLight.shadowAtlas    = atlas;
            partLight.vsmPool        = fogIn.vsmPool;
            partLight.vsmTable       = fogIn.vsmTable;
            partLight.vsmTags        = fogIn.vsmTags;
            partLight.ddgiIrr        = m_frameDdgiIrr;
            partLight.ddgiVis        = m_frameDdgiVis;
            partLight.ddgiProbe      = m_frameDdgiProbe;
            partLight.clusterGrid    = clusterGrid;
            partLight.clusterList    = clusterList;
            partLight.fogVolume      = fogVolume;
            partLight.aerial         = atmo.aerial;
            partLight.skyEnv         = atmo.skyEnv;
            partLight.skySh          = atmo.skySh;
            partLight.skyEnvPrev     = atmo.skyEnvPrev;
            partLight.skyShPrev      = atmo.skyShPrev;
            partLight.cloudShadow    = atmo.cloudShadow;
            partLight.cloudShadowFar = atmo.cloudShadowFar;
            partLight.wetMask        = wetPixels;
            partLight.vertices       = vertices;
            partLight.indices        = indices;
            if (!view.stage) m_particles->addRenderPasses(graph, particleFrame, cb, partLight, width, height, sceneColor, sceneDepth, settings.particleOit, &reactiveMask);
            if (isPrimary)
            {
                const auto& ps = m_particles->stats();
                m_stats.particleEmitters       = ps.emitters;
                m_stats.litParticlesActive     = ps.litActive;
                m_stats.particleFogActive      = ps.fogCouplingActive;
                m_stats.particleFeaturesActive = ps.featuresActive;
                m_stats.particleRibbons        = ps.ribbonEmitters;
                m_stats.particleMeshEmitters   = ps.meshEmitters;
                m_stats.particleLightSlots     = ps.lightSlots;
            }
        }

        // ---- 4f. T7.7 GPU falling rain, distant rain veil & surface splashes (before TAA, shares reactiveMask) ----
        const bool bolts = strike != nullptr;
        if (isPrimary && m_weather && ((weather.active && (weather.rainIntensity > 0.005f || (settings.weatherFlakes && weather.flakes > 0.003f))) || bolts) && litView && !view.orthographic &&
            sceneColor.isValid() && sceneDepth.isValid())
        {
            detail::RainRenderInputs ri{};
            ri.sceneColor     = sceneColor;
            ri.sceneDepth     = sceneDepth;
            ri.rainOccl       = m_frameRoofs[0];
            ri.roofs          = m_frameRoofs[1];
            ri.shadowAtlas    = atlas;
            ri.vsmPool        = fogIn.vsmPool;
            ri.vsmTable       = fogIn.vsmTable;
            ri.vsmTags        = fogIn.vsmTags;
            ri.ddgiIrr        = m_frameDdgiIrr;
            ri.ddgiVis        = m_frameDdgiVis;
            ri.ddgiProbe      = m_frameDdgiProbe;
            ri.clusterGrid    = clusterGrid;
            ri.clusterList    = clusterList;
            ri.skyEnv         = atmo.skyEnv;
            ri.skySh          = atmo.skySh;
            ri.skyEnvPrev     = atmo.skyEnvPrev;
            ri.skyShPrev      = atmo.skyShPrev;
            ri.cloudShadow    = atmo.cloudShadow;
            ri.cloudShadowFar = atmo.cloudShadowFar;
            ri.cameraWorld    = view.position;
            ri.renderOrigin   = renderOrigin;
            ri.width          = width;
            ri.height         = height;
            ri.dt             = view.deltaTime;
            ri.cameraCut      = view.cameraCut;
            ri.deterministic  = settings.deterministic;
            ri.maxDrops       = settings.rainDrops;
            ri.splashesOn     = settings.rainSplashes;
            if (weather.rainIntensity > 0.005f) m_stats.rainDropCount = m_weather->addRainPasses(graph, cb, weather, ri, sceneColor, reactiveMask);
            ri.sceneColor = sceneColor;
            WeatherValues air = weather;  // T26.1
            if (!settings.weatherFlakes) air.flakes = 0.0f;
            m_stats.weatherFlakes = m_weather->addAirPasses(graph, cb, air, ri, bolts ? std::span<const WeatherStrike>(weatherNow.strikes) : std::span<const WeatherStrike>{},
                                                            weather.lightningColor * (strikePower * 60.0f), sceneColor, reactiveMask);
        }

        // ---- 5. temporal AA / upscaling ------------------------------------------------------
        RGTexture resolved = sceneColor;
        const bool useEnhancedTaau = taa && !settings.legacyTaau && m_device.pipelines().get(m_temporal) != nullptr;
        if (isPrimary)
        {
            m_stats.enhancedUpscaler   = useEnhancedTaau;
            m_stats.reactiveMaskActive = useEnhancedTaau && reactiveMask.isValid();
        }
        if (taa)
        {
            const RGTexture historyCur = graph.importTexture(vp.history[vp.historyIndex]);
            if (useEnhancedTaau)
            {
                const RGTexture depthPrev = graph.importTexture(vp.historyDepth[vp.historyIndex ^ 1]);
                const RGTexture depthCur  = graph.importTexture(vp.historyDepth[vp.historyIndex]);
                struct TemporalEnhData { RGTexture color, depth, velocity, history, output, reactive, prevDepth, curDepth; };
                const u32 flags = (vp.historyValid ? 1u : 0u) | (vp.historyDepthValid ? 2u : 0u) | (reactiveMask.isValid() ? 4u : 0u);
                const TemporalEnhData& td = graph.addPass<TemporalEnhData>("Temporal AA", RGQueue::Graphics,
                    [&](RGBuilder& b, TemporalEnhData& d) { b.computePass();
                        d.color     = b.read(sceneColor);
                        d.depth     = b.read(sceneDepth);
                        d.velocity  = b.read(sceneVelocity);
                        d.history   = b.read(historyPrev);
                        d.output    = b.write(historyCur, RGAccess::UnorderedAccess);
                        if (reactiveMask.isValid()) d.reactive = b.read(reactiveMask);
                        d.prevDepth = b.read(depthPrev);
                        d.curDepth  = b.write(depthCur, RGAccess::UnorderedAccess);
                    },
                    [this, cb, flags, outW, outH, scale](const TemporalEnhData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_temporal);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const f32 w = static_cast<f32>(outW), h = static_cast<f32>(outH);
                        u32 args[12] = {
                            ctx.srv(d.color), ctx.srv(d.depth), ctx.srv(d.velocity),
                            ctx.srv(d.history), ctx.uav(d.output), flags,
                            0, 0,
                            d.reactive.isValid() ? ctx.srv(d.reactive) : kInvalidIndex,
                            ctx.srv(d.prevDepth), ctx.uav(d.curDepth), 0
                        };
                        std::memcpy(&args[6],  &w, 4);
                        std::memcpy(&args[7],  &h, 4);
                        std::memcpy(&args[11], &scale, 4);
                        cmd.setPushConstants(args, 12);
                        cmd.dispatch((outW + 7) / 8, (outH + 7) / 8);
                    });
                resolved = td.output;
            }
            else
            {
                struct TemporalData { RGTexture color, depth, velocity, history, output; };
                const u32 flags = vp.historyValid ? 1u : 0u;
                const TemporalData& td = graph.addPass<TemporalData>("Temporal AA", RGQueue::Graphics,
                    [&](RGBuilder& b, TemporalData& d) { b.computePass();
                        d.color    = b.read(sceneColor);
                        d.depth    = b.read(sceneDepth);
                        d.velocity = b.read(sceneVelocity);
                        d.history  = b.read(historyPrev);
                        d.output   = b.write(historyCur, RGAccess::UnorderedAccess);
                    },
                    [this, cb, flags, outW, outH](const TemporalData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_temporalLegacy);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const f32 w = static_cast<f32>(outW), h = static_cast<f32>(outH);
                        u32 args[8] = { ctx.srv(d.color), ctx.srv(d.depth), ctx.srv(d.velocity), ctx.srv(d.history), ctx.uav(d.output), flags, 0, 0 };
                        std::memcpy(&args[6], &w, 4);
                        std::memcpy(&args[7], &h, 4);
                        cmd.setPushConstants(args, 8);
                        cmd.dispatch((outW + 7) / 8, (outH + 7) / 8);
                    });
                resolved = td.output;
            }
        }

        const bool lit = settings.debugView == DebugView::Lit;

        // ---- 5a. physical bokeh depth of field (T14.4, output resolution, after TAA, before motion blur) ----
        const bool dofOn = settings.depthOfField && view.dof.enabled && lit && !view.orthographic &&
                           view.dof.focusDistance > 0.05f && view.dof.fStop > 0.1f && view.dof.focalLengthMm > 1.0f &&
                           m_depthOfField && m_depthOfField->ready();
        if (isPrimary)
        {
            m_stats.dofActive        = dofOn;
            m_stats.dofCinematic     = dofOn && view.dof.cinematic;
            m_stats.dofFocusDistance = dofOn ? view.dof.focusDistance : 0.0f;
            m_stats.dofFStop         = dofOn ? view.dof.fStop : 0.0f;
            m_stats.dofFocalLengthMm = dofOn ? view.dof.focalLengthMm : 0.0f;
        }
        if (dofOn)
        {
            detail::DepthOfFieldInputs dof{};
            dof.color            = resolved;
            dof.depth            = sceneDepth;
            dof.outWidth         = outW;
            dof.outHeight        = outH;
            dof.nearPlane        = view.nearPlane;
            dof.focusDistance    = view.dof.focusDistance;
            dof.fStop            = view.dof.fStop;
            dof.focalLengthMm    = view.dof.focalLengthMm;
            dof.sensorHeightMm   = view.dof.sensorHeightMm;
            dof.bladeCount       = view.dof.bladeCount;
            dof.bladeRotationDeg = view.dof.bladeRotationDeg;
            dof.cinematic        = view.dof.cinematic;
            dof.anamorphic       = view.dof.anamorphic;
            dof.catsEye          = view.dof.catsEye;
            resolved = m_depthOfField->addPasses(graph, cb, dof);
        }

        // ---- 5b. per-object + camera motion blur (T14.3, output resolution, before exposure/bloom) ----
        const bool physExpActive = settings.colorGrading && env.physicalExposure && lit && m_colorGrading && m_colorGrading->ready();
        const f32 mbShutterAngle = physExpActive
            ? std::clamp((1.0f / std::clamp(env.cameraShutterSpeed, 1.0f, 8000.0f)) / (std::max)(view.deltaTime, 1.0f / 240.0f) * 360.0f, 0.0f, 360.0f)
            : std::clamp(settings.motionBlurShutterAngle, 0.0f, 360.0f);
        const bool motionBlurOn = settings.motionBlur && lit && !view.orthographic && !view.cameraCut && vp.prevValid &&
                                  mbShutterAngle > 0.0f &&
                                  (settings.motionBlurCameraScale > 0.0f || settings.motionBlurObjectScale > 0.0f) &&
                                  m_motionBlur && m_motionBlur->ready();
        if (isPrimary) m_stats.motionBlurActive = motionBlurOn;
        if (motionBlurOn)
        {
            detail::MotionBlurInputs mb{};
            mb.color        = resolved;
            mb.depth        = sceneDepth;
            mb.velocity     = sceneVelocity;
            mb.outWidth     = outW;
            mb.outHeight    = outH;
            mb.shutterAngle = mbShutterAngle;
            mb.cameraScale  = std::clamp(settings.motionBlurCameraScale, 0.0f, 2.0f);
            mb.objectScale  = std::clamp(settings.motionBlurObjectScale, 0.0f, 2.0f);
            resolved = m_motionBlur->addPasses(graph, cb, mb);
        }

        // ---- 5c. T7.7 optional rain on the camera lens (off by default, zero passes when off) ----
        if (m_weather && settings.rainOnCamera && weather.active && weather.rainIntensity > 0.005f && lit && !view.orthographic)
        {
            resolved = m_weather->addLensPass(graph, cb, weather, resolved, atmo.skyEnv, atmo.skyEnvPrev, outW, outH);
        }

        // ---- 6. auto exposure (skipped when T14.5 physical exposure replaces it) ------------
        RGBuffer exposureState{};
        if (settings.autoExposure && !physExpActive && lit)
        {
            const RGBuffer histogram = graph.importBuffer(vp.histogramBuffer);
            const RGBuffer state     = graph.importBuffer(vp.exposureState);
            struct HistData { RGTexture src; RGBuffer histogram; };
            const HistData& hd = graph.addPass<HistData>("Exposure Histogram", RGQueue::Graphics,
                [&](RGBuilder& b, HistData& d) { b.computePass();
                    d.src       = b.read(resolved);
                    d.histogram = b.write(histogram, RGAccess::UnorderedAccess);
                },
                [this, cb, outW, outH](const HistData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_histogramClear);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 extent[2] = { ctx.extent(d.src).width, ctx.extent(d.src).height };
                    const u32 args[4] = { ctx.srv(d.src), ctx.uav(d.histogram), extent[0], extent[1] };
                    cmd.setPushConstants(args, 4);
                    cmd.dispatch(1);
                    cmd.uavBarrier(ctx.buffer(d.histogram).resource.Get());
                    cmd.setPipeline(m_histogram);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setPushConstants(args, 4);
                    cmd.dispatch((extent[0] + 31) / 32, (extent[1] + 31) / 32);
                    (void)outW;
                    (void)outH;
                });
            struct AdaptData { RGBuffer histogram, state; };
            const u32 resetFlag = vp.exposureReset ? 1u : 0u;
            const f32 dt = std::clamp(view.deltaTime, 0.0f, 0.25f) * (strike ? 0.1f : 1.0f);  // T26.1: a flash is over before eyes get used to it
            const f32 eyes = settings.nightLight ? 4.0f : 0.0f;  // T20.2
            const f32 comp = std::exp2(env.exposureEV), minL = settings.minLuminance, maxL = (std::max)(settings.maxLuminance, settings.minLuminance * 2.0f);
            const AdaptData& ad = graph.addPass<AdaptData>("Exposure Adapt", RGQueue::Graphics,
                [&](RGBuilder& b, AdaptData& d) { b.computePass();
                    d.histogram = b.write(hd.histogram, RGAccess::UnorderedAccess);
                    d.state     = b.write(state, RGAccess::UnorderedAccess);
                },
                [this, cb, resetFlag, dt, comp, minL, maxL, eyes, pixels = outW * outH](const AdaptData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_exposure);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    u32 args[9] = { ctx.uav(d.histogram), ctx.uav(d.state), pixels, 0, resetFlag, 0, 0, 0, std::bit_cast<u32>(eyes) };
                    std::memcpy(&args[3], &dt, 4);
                    std::memcpy(&args[5], &comp, 4);
                    std::memcpy(&args[6], &minL, 4);
                    std::memcpy(&args[7], &maxL, 4);
                    cmd.setPushConstants(args, 9);
                    cmd.dispatch(1);
                });
            exposureState = ad.state;
            vp.exposureReset = false;
        }

        // ---- 6b. local exposure (T20.2): regions of the picture at an eighth of its size ----
        RGTexture localRegions{};
        if (settings.localExposure && lit && (env.localShadows > 0.0f || env.localHighlights > 0.0f) && m_device.pipelines().get(m_localDown) && m_device.pipelines().get(m_localBlur))
        {
            const u32 w = (std::max)(1u, (outW + 7) / 8), h = (std::max)(1u, (outH + 7) / 8);
            localRegions = resolved;
            for (u32 step = 0; step < 5; ++step)  // smaller; along x, along y and the filter's a and b; the same for those
            {
                struct LocalData { RGTexture src, dst; };
                const LocalData& ld = graph.addPass<LocalData>("Local Exposure", RGQueue::Graphics,
                    [&](RGBuilder& b, LocalData& d) { b.computePass();
                        RGTextureDesc t{};
                        t.width  = w;
                        t.height = h;
                        t.format = DXGI_FORMAT_R16G16_FLOAT;
                        d.src = b.read(localRegions);
                        d.dst = b.write(b.createTexture("LocalExposure", t), RGAccess::UnorderedAccess);
                    },
                    [this, cb, w, h, step](const LocalData& d, RGContext& ctx) {
                        ctx.cmd.setPipeline(step == 0 ? m_localDown : m_localBlur);
                        if (!ctx.cmd.hasValidPipeline()) return;
                        ctx.cmd.setViewConstants(cb);
                        const u32 args[7] = { ctx.srv(d.src), ctx.uav(d.dst), w, h, step % 2, 1u - step % 2, step == 2 ? 1u : 0u };
                        ctx.cmd.setPushConstants(args, 7);
                        ctx.cmd.dispatch((w + 7) / 8, (h + 7) / 8);
                    });
                localRegions = ld.dst;
            }
        }

        // ---- 7. bloom ---------------------------------------------------------------------------
        RGTexture bloomResult{};
        RGTexture bloomFlareSrc{};
        const bool needBloom = settings.bloom && lit &&
                               (settings.bloomIntensity > 0.0f || (settings.colorGrading && env.lensFlareIntensity > 1e-4f));
        if (needBloom)
        {
            const u32 minDim = (std::min)(outW, outH);
            u32 levels = 0;
            while (levels < kMaxBloomLevels && (minDim >> (levels + 1)) >= 8) ++levels;
            if (isPrimary) m_stats.bloomLevels = levels;
            std::array<RGTexture, kMaxBloomLevels> down{};
            RGTexture src = resolved;
            for (u32 i = 0; i < levels; ++i)
            {
                const u32 w = (std::max)(1u, outW >> (i + 1)), h = (std::max)(1u, outH >> (i + 1));
                struct DownData { RGTexture src, dst; };
                const DownData& dd = graph.addPass<DownData>(i == 0 ? "Bloom Down 0" : "Bloom Down", RGQueue::Graphics,
                    [&](RGBuilder& b, DownData& d) { b.computePass();
                        RGTextureDesc t{};
                        t.width = w;
                        t.height = h;
                        t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                        d.src = b.read(src);
                        d.dst = b.write(b.createTexture("BloomDown", t), RGAccess::UnorderedAccess);
                    },
                    [this, cb, w, h, first = (i == 0)](const DownData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_bloomDown);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const f32 fw = static_cast<f32>(w), fh = static_cast<f32>(h);
                        u32 args[5] = { ctx.srv(d.src), ctx.uav(d.dst), 0, 0, first ? 1u : 0u };
                        std::memcpy(&args[2], &fw, 4);
                        std::memcpy(&args[3], &fh, 4);
                        cmd.setPushConstants(args, 5);
                        cmd.dispatch((w + 7) / 8, (h + 7) / 8);
                    });
                down[i] = dd.dst;
                src = dd.dst;
            }
            RGTexture up = levels > 0 ? down[levels - 1] : RGTexture{};
            for (i32 i = static_cast<i32>(levels) - 2; i >= 0; --i)
            {
                const u32 w = (std::max)(1u, outW >> (i + 1)), h = (std::max)(1u, outH >> (i + 1));
                struct UpData { RGTexture low, high, dst; };
                const RGTexture low = up, high = down[static_cast<u32>(i)];
                const UpData& ud = graph.addPass<UpData>("Bloom Up", RGQueue::Graphics,
                    [&](RGBuilder& b, UpData& d) { b.computePass();
                        RGTextureDesc t{};
                        t.width = w;
                        t.height = h;
                        t.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                        d.low  = b.read(low);
                        d.high = b.read(high);
                        d.dst  = b.write(b.createTexture("BloomUp", t), RGAccess::UnorderedAccess);
                    },
                    [this, cb, w, h](const UpData& d, RGContext& ctx) {
                        CommandList& cmd = ctx.cmd;
                        cmd.setPipeline(m_bloomUp);
                        if (!cmd.hasValidPipeline()) return;
                        cmd.setViewConstants(cb);
                        const f32 fw = static_cast<f32>(w), fh = static_cast<f32>(h), radius = 1.0f;
                        u32 args[6] = { ctx.srv(d.low), ctx.srv(d.high), ctx.uav(d.dst), 0, 0, 0 };
                        std::memcpy(&args[3], &fw, 4);
                        std::memcpy(&args[4], &fh, 4);
                        std::memcpy(&args[5], &radius, 4);
                        cmd.setPushConstants(args, 6);
                        cmd.dispatch((w + 7) / 8, (h + 7) / 8);
                    });
                up = ud.dst;
            }
            bloomResult   = up;
            bloomFlareSrc = levels >= 2 ? down[1] : (levels >= 1 ? down[0] : RGTexture{});
        }

        // ---- 7b. color grading (32^3 3D LUT), physical exposure & lens flare (T14.5) --------
        f32 effectiveFStop = env.cameraApertureFStop;
        if (view.dof.enabled && view.dof.fStop > 0.5f)
        {
            effectiveFStop = view.dof.fStop;
        }
        else
        {
            bool foundCam = false;
            reg.each<CameraComponent>([&](ecs::EntityId, const CameraComponent& cc) {
                if (foundCam && !cc.primary) return;
                effectiveFStop = cc.dofFStop;
                foundCam       = cc.primary || foundCam;
            });
        }
        const detail::ColorPipelineResult colorPipe = m_colorGrading
            ? m_colorGrading->addPasses(graph, cb, env, settings.colorGrading, lit, settings.deterministic,
                                        static_cast<u32>(m_device.frameIndex()), effectiveFStop, outW, outH, bloomFlareSrc)
            : detail::ColorPipelineResult{};
        if (isPrimary)
        {
            m_stats.colorGradingActive     = colorPipe.lutActive;
            m_stats.filmicTonemap          = settings.colorGrading && lit && env.tonemapCurve == TonemapCurve::Filmic;
            m_stats.physicalExposureActive = colorPipe.physicalExposureActive;
            m_stats.physicalEv100          = colorPipe.physicalEv100;
            m_stats.lensFlareActive        = colorPipe.lensFlareActive;
            m_stats.lensEffectsActive      = settings.colorGrading && lit &&
                                             (colorPipe.lensFlareActive || env.chromaticAberration > 1e-4f ||
                                              env.vignetteIntensity > 1e-4f || env.filmGrainIntensity > 1e-4f);
        }

        // ---- 8. composite + editor lines (output resolution) ----------------------------------
        u32 lineSrv = kInvalidIndex, lineCount = 0, topSrv = kInvalidIndex, topCount = 0;
        if (overlay && !overlay->lines.empty())
        {
            lineCount = static_cast<u32>(overlay->lines.size());
            lineSrv   = m_device.uploadFrameStructured(relativeLines(overlay->lines, renderOrigin), lineCount);
        }
        if (overlay && !overlay->overlayLines.empty())
        {
            topCount = static_cast<u32>(overlay->overlayLines.size());
            topSrv   = m_device.uploadFrameStructured(relativeLines(overlay->overlayLines, renderOrigin), topCount);
        }
        const u32 compositeFlags = (settings.grid ? 1u : 0u) | (settings.selectionOutline ? 2u : 0u) | (exposureState.isValid() ? 4u : 0u) |
                                   (bloomResult.isValid() && settings.bloomIntensity > 0.0f ? 8u : 0u) | (view.stage ? 16u : 0u);
        const f32 bloomIntensity = std::clamp(settings.bloomIntensity, 0.0f, 1.0f);
        const f32 sharpen = taa ? std::clamp(settings.sharpen, 0.0f, 1.0f) : 0.0f;
        const f32 idScale = static_cast<f32>(width) / static_cast<f32>(outW);

        struct CompositeData { RGTexture color, ids, depth, bloom, lut3d, lensFlare, local, output, outDepth; RGBuffer exposure; };
        graph.addPass<CompositeData>("Composite", RGQueue::Graphics,
            [&](RGBuilder& b, CompositeData& d) {
                d.color = b.read(resolved);
                d.ids   = b.read(sceneIds);
                d.depth = b.read(sceneDepth);
                if (bloomResult.isValid()) d.bloom = b.read(bloomResult);
                if (colorPipe.lut3d.isValid()) d.lut3d = b.read(colorPipe.lut3d);
                if (colorPipe.lensFlare.isValid()) d.lensFlare = b.read(colorPipe.lensFlare);
                if (localRegions.isValid()) d.local = b.read(localRegions);
                if (exposureState.isValid()) d.exposure = b.read(exposureState);
                RGTextureDesc od{};
                od.width  = outW;
                od.height = outH;
                od.format = DXGI_FORMAT_D32_FLOAT;
                d.output   = b.write(output, RGAccess::RenderTarget);
                d.outDepth = b.write(b.createTexture("CompositeDepth", od), RGAccess::DepthWrite);
                b.sideEffect();
            },
            [this, cb, compositeFlags, playerDisplay = settings.playerDisplay(), bloomIntensity, sharpen, idScale, localStrength = static_cast<u32>(std::clamp(env.localShadows, 0.0f, 1.0f) * 65535.0f) | static_cast<u32>(std::clamp(env.localHighlights, 0.0f, 1.0f) * 65535.0f) << 16, colorParamsSrv = colorPipe.paramsSrv, lineSrv, lineCount, topSrv, topCount](const CompositeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.output);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.outDepth);
                cmd.clearDepthStencil(dsv, 0.0f);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                const Extent2u e = ctx.extent(d.output);
                cmd.setViewportAndScissor(e.width, e.height);
                cmd.setPipeline(m_composite);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                u32 args[16] = { 0, ctx.srv(d.color), ctx.srv(d.ids), ctx.srv(d.depth), compositeFlags,
                                 d.bloom.isValid() ? ctx.srv(d.bloom) : kInvalidIndex, d.exposure.isValid() ? ctx.srv(d.exposure) : kInvalidIndex, 0, 0, 0,
                                 colorParamsSrv,
                                 d.lut3d.isValid() ? ctx.srv(d.lut3d) : kInvalidIndex,
                                 d.lensFlare.isValid() ? ctx.srv(d.lensFlare) : kInvalidIndex, d.local.isValid() ? ctx.srv(d.local) : kInvalidIndex, localStrength, playerDisplay };
                std::memcpy(&args[7], &bloomIntensity, 4);
                std::memcpy(&args[8], &sharpen, 4);
                std::memcpy(&args[9], &idScale, 4);
                cmd.setPushConstants(args + 1, 15, 1);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd.draw(3);

                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
                if (lineCount > 0)
                {
                    cmd.setPipeline(m_lines);
                    if (cmd.hasValidPipeline()) { cmd.setPushConstants(&lineSrv, 1); cmd.draw(lineCount); }
                }
                if (topCount > 0)
                {
                    cmd.setPipeline(m_linesOnTop);
                    if (cmd.hasValidPipeline()) { cmd.setPushConstants(&topSrv, 1); cmd.draw(topCount); }
                }
            });

        // ---- 9. pick readback ---------------------------------------------------------------
        if (vp.pickRequest && !vp.pickInFlight)
        {
            const u32 px = (std::min)(static_cast<u32>(vp.pickRequest->first * idScale), width - 1);
            const u32 py = (std::min)(static_cast<u32>(vp.pickRequest->second * idScale), height - 1);
            vp.pickRequest.reset();
            vp.pickSlot     = m_device.frameSlot();
            vp.pickFrame    = m_device.frameIndex();
            vp.pickInFlight = true;
            const RGBuffer rb = graph.importBuffer(vp.pickReadback[vp.pickSlot]);
            struct PickData { RGTexture ids; RGBuffer dst; };
            graph.addPass<PickData>("Pick Readback", RGQueue::Graphics,
                [&](RGBuilder& b, PickData& d) {
                    d.ids = b.read(sceneIds, RGAccess::CopySource);
                    d.dst = b.write(rb, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [px, py](const PickData& d, RGContext& ctx) {
                    D3D12_TEXTURE_COPY_LOCATION dst{};
                    dst.pResource = ctx.buffer(d.dst).resource.Get();
                    dst.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                    dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R32_UINT, 1, 1, 1, 256 };
                    D3D12_TEXTURE_COPY_LOCATION src{};
                    src.pResource        = ctx.texture(d.ids).resource.Get();
                    src.Type             = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                    src.SubresourceIndex = 0;
                    const D3D12_BOX box{ px, py, 0, px + 1, py + 1, 1 };
                    ctx.cmd.flushBarriers();
                    ctx.cmd.native()->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);
                });
        }

        lap.next("Render: bookkeeping");
        // ---- temporal bookkeeping ------------------------------------------------------------
        vp.prevViewProj = viewProjNoJitter;
        vp.prevOrigin   = renderOrigin;
        vp.prevValid    = true;
        if (taa)
        {
            vp.historyValid      = true;
            vp.historyDepthValid = useEnhancedTaau;
            vp.historyIndex     ^= 1;
        }
    }

    void WorldRenderer::prepareGraphMaterials(const RenderSettings& settings)
    {
        std::vector<u64> graphs;
        for (const u64 material : m_assets.materials())
        {
            const content::MaterialAsset* mat = m_assets.material(material);
            if (mat && mat->materialGraph.isValid() && std::find(graphs.begin(), graphs.end(), mat->materialGraph.id) == graphs.end()) graphs.push_back(mat->materialGraph.id);
        }
        for (const u64 id : graphs)
        {
            if (settings.meshletPipeline) (void)ensureCustomMaterialPso(id);
            else (void)ensureCustomMaterialForwardPso(id, false);
        }
    }

    // Once a graph's pipeline is compiled: report how it went. A broken one keeps its (failed) handle, so nothing retries it.
    void WorldRenderer::checkCustomMaterialPso(CustomMatPso& entry, content::MaterialGraphAsset& graph, std::unordered_map<u64, gfx::PipelineHandle>& byHash)
    {
        if (entry.checked || m_device.pipelines().isPending(entry.pso)) return;
        entry.checked = true;
        if (!m_device.pipelines().hasFailed(entry.pso))
        {
            ACH_LOG_INFO("MatGraph", "Compiled custom material shader '{}' (rev {}).", graph.name, graph.revision);
            return;
        }
        graph.compileError = "DXC compilation failed (see Console log).";
        entry.error        = graph.compileError;
        byHash.erase(entry.hlslHash);
    }

    gfx::PipelineHandle WorldRenderer::ensureCustomMaterialPso(u64 graphId)
    {
        content::MaterialGraphAsset* graph = m_assets.materialGraph(graphId);
        if (!graph) return {};

        CustomMatPso& entry = m_customMatPsos[graphId];
        checkCustomMaterialPso(entry, *graph, m_customMatPsoByHash);
        if (!graph->dirty && entry.revision == graph->revision && entry.pso.isValid()) return entry.pso;

        std::string hlsl, err;
        if (!content::generateMaterialGraphHlsl(*graph, m_assets, hlsl, err))
        {
            entry.revision = graph->revision;
            entry.error    = err;
            graph->dirty   = false;
            return {};
        }

        const u64 hlslHash = gfx::hashString(hlsl);
        if (auto it = m_customMatPsoByHash.find(hlslHash); it != m_customMatPsoByHash.end() && it->second.isValid())
        {
            entry.pso      = it->second;
            entry.revision = graph->revision;
            entry.hlslHash = hlslHash;
            entry.error.clear();
            graph->compileError.clear();
            graph->dirty = false;
            return entry.pso;
        }

        ComputePipelineDesc desc{};
        desc.name       = std::format("MatGraph.{}.{:X}", graph->name, hlslHash & 0xFFFFu);
        desc.cs.file    = std::format("World/MatGraph_{:X}.hlsl", hlslHash);
        desc.cs.entry   = "MaterialShadeCS";
        desc.cs.profile = "cs_6_6";
        desc.cs.source  = std::move(hlsl);

        entry.pso      = m_device.pipelines().createCompute(desc, /*async=*/false);
        entry.revision = graph->revision;
        entry.hlslHash = hlslHash;
        graph->dirty   = false;
        entry.checked  = false;
        graph->compileError.clear();
        entry.error.clear();
        m_customMatPsoByHash[hlslHash] = entry.pso;
        checkCustomMaterialPso(entry, *graph, m_customMatPsoByHash);
        return entry.pso;
    }

    // T19.1: a graph's shader without the code this view has no use for; the full one until it is compiled.
    gfx::PipelineHandle WorldRenderer::leanCustomMaterialPso(u64 graphId, u32 features)
    {
        const CustomMatPso& entry = m_customMatPsos[graphId];
        features |= 8u;  // one model anyway
        if (features >= kShadeFeaturesAll || !entry.pso.isValid()) return entry.pso;
        gfx::PipelineHandle& lean = m_customMatPsoByHash[entry.hlslHash ^ (0x9E3779B97F4A7C15ull * (features + 1u))];
        if (!lean.isValid())
        {
            content::MaterialGraphAsset* graph = m_assets.materialGraph(graphId);
            std::string hlsl, err;
            if (!graph || !content::generateMaterialGraphHlsl(*graph, m_assets, hlsl, err) || gfx::hashString(hlsl) != entry.hlslHash) return entry.pso;
            ComputePipelineDesc desc{};
            desc.name       = std::format("MatGraphLean.{}.{:X}.{}", graph->name, entry.hlslHash & 0xFFFFu, features);
            desc.cs.file    = std::format("World/MatGraph_{:X}.hlsl", entry.hlslHash);
            desc.cs.entry   = "MaterialShadeCS";
            desc.cs.profile = "cs_6_6";
            desc.cs.defines = { std::format("SHADE_FEATURES={}", features) };
            desc.cs.source  = std::move(hlsl);
            lean = m_device.pipelines().createCompute(desc, /*async=*/true);
        }
        return m_device.pipelines().get(lean) ? lean : entry.pso;
    }

    // T17.1: the same graph as a forward pixel shader, so the forward path evaluates graph
    // materials exactly like the binned material resolve does.
    gfx::PipelineHandle WorldRenderer::ensureCustomMaterialForwardPso(u64 graphId, bool sss)
    {
        content::MaterialGraphAsset* graph = m_assets.materialGraph(graphId);
        if (!graph) return {};
        const u32 slot = sss ? 1u : 0u;
        CustomMatPso& entry = m_customMatFwdPsos[slot][graphId];
        checkCustomMaterialPso(entry, *graph, m_customMatFwdPsoByHash[slot]);
        if (!graph->dirty && entry.revision == graph->revision && entry.pso.isValid()) return entry.pso;

        std::string hlsl, err;
        if (!content::generateMaterialGraphHlsl(*graph, m_assets, hlsl, err, "World/Forward.hlsl"))
        {
            entry.revision = graph->revision;
            entry.error    = err;
            graph->dirty   = false;
            return {};
        }

        const u64 hlslHash = gfx::hashString(hlsl);
        if (auto it = m_customMatFwdPsoByHash[slot].find(hlslHash); it != m_customMatFwdPsoByHash[slot].end() && it->second.isValid())
        {
            entry.pso      = it->second;
            entry.revision = graph->revision;
            entry.hlslHash = hlslHash;
            graph->dirty   = false;
            return entry.pso;
        }

        GraphicsPipelineDesc desc = makeForwardDesc(sss);
        desc.name    = std::format("MatGraphFwd{}.{:X}", sss ? "Sss" : "", hlslHash & 0xFFFFu);
        desc.ps.file = std::format("World/MatGraphFwd_{:X}.hlsl", hlslHash);
        desc.ps.source = std::move(hlsl);

        entry.pso      = m_device.pipelines().createGraphics(desc, /*async=*/false);
        entry.revision = graph->revision;
        entry.hlslHash = hlslHash;
        graph->dirty   = false;
        entry.checked  = false;
        entry.error.clear();
        m_customMatFwdPsoByHash[slot][hlslHash] = entry.pso;
        checkCustomMaterialPso(entry, *graph, m_customMatFwdPsoByHash[slot]);
        return entry.pso;
    }
}

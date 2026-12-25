#include "GroundDeform.h"
#include "WorldViewConstants.h"
#include <Acheron/Content/Phase3Assets.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace world;

    namespace { constexpr f64 kTile = 0.5; }

    GroundDeform::GroundDeform(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        if (device.caps().meshShaderTier == D3D12_MESH_SHADER_TIER_NOT_SUPPORTED) return;
        PipelineCache& pc = device.pipelines();
        m_update = pc.createCompute({ "Deform.Update", { "World/GroundDeform.hlsl", "DeformCS", "cs_6_6" } });
        m_tiles  = pc.createCompute({ "Deform.Tiles", { "World/GroundDeform.hlsl", "DeformTilesCS", "cs_6_6" } });
        m_args   = pc.createCompute({ "Deform.Args", { "World/GroundDeform.hlsl", "DeformArgsCS", "cs_6_6" } });
        m_list   = pc.createCompute({ "Deform.List", { "World/GroundDeform.hlsl", "DeformListCS", "cs_6_6" } });
        GraphicsPipelineDesc d{};
        d.name                   = "Deform.Draw";
        d.ms                     = { "World/GroundDeform.hlsl", "DeformMS", "ms_6_6" };
        d.ps                     = { "World/GroundDeform.hlsl", "DeformPS", "ps_6_6" };
        d.renderTargetCount      = 1;
        d.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
        d.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_draw = pc.createGraphics(d);
    }

    GroundDeform::~GroundDeform()
    {
        for (auto& [id, v] : m_views)
            for (gfx::TextureHandle t : { v.map, v.mask }) if (t.isValid()) m_device.destroy(t);
    }

    bool GroundDeform::ready() const
    {
        PipelineCache& pc = m_device.pipelines();
        for (PipelineHandle p : { m_tiles, m_update, m_args, m_list, m_draw })
            if (!p.isValid() || !pc.get(p)) return false;
        return true;
    }

    // The soles: the lowest vertices that hang on a foot bone (or the shin, where a skeleton has no feet).
    const std::vector<GroundDeform::Foot>& GroundDeform::feetOf(u64 meshId, u64 skeletonId)
    {
        const auto [it, isNew] = m_feet.try_emplace(meshId ^ (skeletonId * 0x9E3779B97F4A7C15ull));
        if (!isNew) return it->second;
        const content::MeshAsset* mesh = m_assets.mesh(meshId);
        const content::SkeletonAsset* skeleton = m_assets.skeleton(skeletonId);
        if (!mesh || !skeleton || mesh->cpuSkinWeights.size() != mesh->cpuVertices.size()) return it->second;
        const auto named = [&](std::initializer_list<const char*> words) {
            std::vector<u32> bones;
            for (u32 i = 0; i < skeleton->bones.size(); ++i)
            {
                std::string n = skeleton->bones[i].name;
                for (char& c : n) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                for (const char* w : words) if (n.find(w) != std::string::npos) { bones.push_back(i); break; }
            }
            return bones;
        };
        std::vector<u32> bones = named({ "foot", "ankle" });
        if (bones.empty()) bones = named({ "shin", "calf", "leglower", "lowerleg" });
        for (const u32 bone : bones)
        {
            std::vector<Vec3> points;
            f32 low = 1e30f;
            for (usize i = 0; i < mesh->cpuVertices.size(); ++i)
            {
                const content::SkinWeight& w = mesh->cpuSkinWeights[i];
                f32 share = 0.0f;
                for (u32 k = 0; k < 4; ++k) if (w.joints[k] == bone) share += w.weights[k];
                if (share < 0.5f) continue;
                points.push_back(mesh->cpuVertices[i].position);
                low = (std::min)(low, points.back().y);
            }
            std::erase_if(points, [&](const Vec3& p) { return p.y > low + 0.06f; });
            if (points.empty()) continue;
            Vec3 lo = points[0], hi = points[0];
            for (const Vec3& p : points)
            {
                lo = { (std::min)(lo.x, p.x), (std::min)(lo.y, p.y), (std::min)(lo.z, p.z) };
                hi = { (std::max)(hi.x, p.x), (std::max)(hi.y, p.y), (std::max)(hi.z, p.z) };
            }
            Foot f{};
            f.bone   = bone;
            f.radius = std::clamp(0.5f * (hi.x - lo.x), 0.03f, 0.2f);
            const f32 x = 0.5f * (lo.x + hi.x), half = (std::max)(0.5f * (hi.z - lo.z) - f.radius, 0.0f), z = 0.5f * (lo.z + hi.z);
            f.heel = { x, low + f.radius, z - half };
            f.toe  = { x, low + f.radius, z + half };
            it->second.push_back(f);
        }
        return it->second;
    }

    GroundDeform::Frame GroundDeform::beginView(Scene& scene, const TerrainSystem& terrain, u32 viewport, bool primary, const DVec3& camera, const DVec3& renderOrigin, f32 weatherSnow, f32 dt)
    {
        Frame f{};
        auto& reg = scene.registry();
        const LargeTerrainComponent* ground = nullptr;
        reg.each<LargeTerrainComponent>([&](ecs::EntityId, const LargeTerrainComponent& c) { if (!ground && c.store == terrain.sharedStore()) ground = &c; });
        if (!ground || !terrain.store() || !ready() || (ground->snowDepth <= 0.0f && ground->mudDepth <= 0.0f)) return f;

        ViewState& v = m_views[viewport];
        if (!v.map.isValid())
        {
            TextureDesc td{};
            td.width = td.height = kSide;
            td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
            td.format = DXGI_FORMAT_R16_FLOAT;
            td.name   = "Deform.Map";
            v.map     = m_device.createTexture(td);
            td.width = td.height = kTiles;
            td.format = DXGI_FORMAT_R8_UINT;
            td.name   = "Deform.Mask";
            v.mask    = m_device.createTexture(td);
        }
        const DVec3 local = camera - terrain.corner();
        const i64 tx = static_cast<i64>(std::floor(local.x / kTile)) - kTiles / 2, tz = static_cast<i64>(std::floor(local.z / kTile)) - kTiles / 2;
        const u64 key = reinterpret_cast<u64>(terrain.store());
        const auto clampMove = [](i64 d) { return static_cast<i32>(std::clamp<i64>(d, -4096, 4096)); };
        const bool keeps = v.valid && v.terrain == key;
        f.moved[0] = keeps ? clampMove(tx - v.tile[0]) : 4096;
        f.moved[1] = keeps ? clampMove(tz - v.tile[1]) : 4096;
        v.tile[0] = tx;
        v.tile[1] = tz;
        v.terrain = key;
        v.valid   = true;

        GpuView g{};
        g.corner      = Vec2(static_cast<f32>(terrain.corner().x + static_cast<f64>(tx) * kTile - renderOrigin.x), static_cast<f32>(terrain.corner().z + static_cast<f64>(tz) * kTile - renderOrigin.z));
        g.tile[0]     = static_cast<i32>(tx);
        g.tile[1]     = static_cast<i32>(tz);
        g.mapSrv      = m_device.get(v.map).srv;
        g.maskSrv     = m_device.get(v.mask).srv;
        g.snowDepth   = std::clamp(ground->snowDepth, 0.0f, 0.5f);
        g.mudDepth    = std::clamp(ground->mudDepth, 0.0f, 0.5f);
        g.fineEnd     = 24.0f;
        g.weatherSnow = std::clamp(weatherSnow, 0.0f, 1.0f);
        f.active   = true;
        f.viewport = viewport;
        f.viewSrv  = m_device.uploadFrameStructured(&g, 1);
        // Snowfall fills it up to ten times as fast.
        f.refill   = ground->trailLifetime > 0.0f ? (std::min)(dt / ground->trailLifetime * (1.0f + 9.0f * g.weatherSnow), 1.0f) : 0.0f;

        // ---- what presses: the soles of characters, and bodies along the way they moved ----
        m_stamps.clear();
        const auto toView = [&](const DVec3& p) { return (p - renderOrigin).toFloat(); };
        const auto add = [&](const Vec3& a, const Vec3& b, f32 radius, f32 rim) {
            if (m_stamps.size() < kMaxStamps) m_stamps.push_back({ a, radius, b, rim });
        };
        reg.each<SkinnedMeshComponent, MeshRendererComponent, TransformComponent>([&](ecs::EntityId, const SkinnedMeshComponent& s, const MeshRendererComponent& m, const TransformComponent& t) {
            if ((t.worldPosition - camera).lengthSq() > 34.0 * 34.0 || s.skinMatrices.empty()) return;
            const f32 scale = (std::max)({ t.scale.x, t.scale.y, t.scale.z });
            for (const Foot& foot : feetOf(m.mesh.id, s.skeleton.id))
            {
                if (foot.bone >= s.skinMatrices.size()) continue;
                const Mat4 w = t.world.withTranslation(toView(t.worldPosition));
                const auto place = [&](const Vec3& p) { return w.transformPoint(s.skinMatrices[foot.bone].transformPoint(p)); };
                add(place(foot.heel), place(foot.toe), foot.radius * scale, 0.10f);
            }
        });
        reg.each<RigidBodyComponent, TransformComponent>([&](ecs::EntityId e, const RigidBodyComponent& b, const TransformComponent& t) {
            if (b.bodyType == RigidBodyType::Static || reg.has<CharacterControllerComponent>(e) || (t.worldPosition - camera).lengthSq() > 34.0 * 34.0) return;
            const auto* mr = reg.tryGet<MeshRendererComponent>(e);
            const content::MeshAsset* mesh = mr ? m_assets.mesh(mr->mesh.id) : nullptr;
            const f32 scale = (std::max)({ t.scale.x, t.scale.y, t.scale.z });
            const Vec3 half = mesh ? (mesh->bounds.max - mesh->bounds.min) * 0.5f : Vec3{ 0.5f, 0.5f, 0.5f };
            const f32 radius = (std::min)({ half.x, half.y, half.z }) * scale;  // the ball inside it
            DVec3 before = t.worldPosition;
            if (const auto it = m_last.find(e.pack()); it != m_last.end() && (it->second - before).lengthSq() < 4.0) before = it->second;
            if (primary) m_last[e.pack()] = t.worldPosition;
            add(toView(before), toView(t.worldPosition), radius, 0.16f);
        });
        reg.each<GrassPusherComponent, TransformComponent>([&](ecs::EntityId e, const GrassPusherComponent& c, const TransformComponent& t) {
            if (reg.has<RigidBodyComponent>(e) || (t.worldPosition - camera).lengthSq() > 34.0 * 34.0) return;
            DVec3 before = t.worldPosition;
            if (const auto it = m_last.find(e.pack()); it != m_last.end() && (it->second - before).lengthSq() < 4.0) before = it->second;
            if (primary) m_last[e.pack()] = t.worldPosition;
            add(toView(before), toView(t.worldPosition), c.radius, 0.16f);
        });
        if (primary && m_last.size() > 512) m_last.clear();
        f.stamps   = static_cast<u32>(m_stamps.size());
        f.stampSrv = m_device.uploadFrameStructured(m_stamps.data(), f.stamps);
        if (primary) m_count = f.stamps;
        return f;
    }

    GroundDeform::Nodes GroundDeform::addUpdatePass(RenderGraph& graph, const WorldViewCB& cb, const Frame& f)
    {
        const ViewState& v = m_views[f.viewport];
        const RGTexture mapIn = graph.importTexture(v.map), maskIn = graph.importTexture(v.mask);
        struct TileData { RGTexture mask; RGBuffer list, args; };
        const TileData& w = graph.addPass<TileData>("Ground Deformation Tiles", RGQueue::Graphics,
            [&](RGBuilder& b, TileData& d) { b.computePass();
                d.mask = b.write(maskIn, RGAccess::UnorderedAccess);
                d.list = b.write(b.createBuffer("Deform.Tiles", { u64{ kTiles } * kTiles * 4, 0 }), RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Deform.TileArgs", { 16, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, f](const TileData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 z[2] = { ctx.uav(d.args), 1 };
                cmd.setPushConstants(z, 2);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_tiles);
                if (!cmd.hasValidPipeline()) return;
                const u32 a[7] = { ctx.uav(d.mask), ctx.uav(d.list), f.stampSrv, f.stamps, ctx.uav(d.args), static_cast<u32>(f.moved[0]), static_cast<u32>(f.moved[1]) };
                cmd.setPushConstants(a, 7);
                cmd.dispatch(kTiles / 8, kTiles / 8);
            });
        struct Data { RGTexture map, mask; RGBuffer list, args; };
        const Data& r = graph.addPass<Data>("Ground Deformation", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.map  = b.write(mapIn, RGAccess::UnorderedAccess);
                d.mask = b.write(w.mask, RGAccess::UnorderedAccess);
                d.list = b.read(w.list);
                d.args = b.read(w.args, RGAccess::IndirectArgs);
            },
            [this, cb, f](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_update);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[6] = { ctx.uav(d.map), ctx.uav(d.mask), f.stampSrv, f.stamps, std::bit_cast<u32>(f.refill), ctx.srv(d.list) };
                cmd.setPushConstants(a, 6);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
            });
        return { r.map, r.mask };
    }

    std::pair<RGTexture, RGTexture> GroundDeform::addDrawPasses(RenderGraph& graph, const WorldViewCB& cb, const Nodes& n, std::span<const u8> cull, RGTexture vis, RGTexture depth, u32 width, u32 height)
    {
        struct ListData { RGBuffer list, args; };
        const ListData& l = graph.addPass<ListData>("Ground Deformation List", RGQueue::Graphics,
            [&](RGBuilder& b, ListData& d) { b.computePass();
                n.read(b);
                d.list = b.write(b.createBuffer("Deform.List", { u64{ kListCapacity } * 4, 0 }), RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Deform.Args", { 16, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, planes = std::vector<u8>(cull.begin(), cull.end())](const ListData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.uav(d.args), 0 };
                cmd.setPushConstants(a, 2);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_list);
                if (!cmd.hasValidPipeline()) return;
                cmd.setPassConstants(cmd.uploadTransient(planes.data(), planes.size(), 256).gpu);
                const u32 p[3] = { ctx.uav(d.list), ctx.uav(d.args), kListCapacity };
                cmd.setPushConstants(p, 3);
                cmd.dispatch(kTiles / 8, kTiles / 8);
            });
        struct DrawData { RGTexture vis, depth; RGBuffer list, args; };
        const DrawData& r = graph.addPass<DrawData>("Deformed Ground", RGQueue::Graphics,
            [&](RGBuilder& b, DrawData& d) {
                n.read(b);
                d.vis   = b.write(vis, RGAccess::RenderTarget);
                d.depth = b.write(depth, RGAccess::DepthWrite);
                d.list  = b.read(l.list);
                d.args  = b.read(l.args, RGAccess::IndirectArgs);
            },
            [this, cb, width, height](const DrawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis), dsv = ctx.dsv(d.depth);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_draw);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[1] = { ctx.srv(d.list) };
                cmd.setPushConstants(a, 1);
                cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
            });
        return { r.vis, r.depth };
    }
}

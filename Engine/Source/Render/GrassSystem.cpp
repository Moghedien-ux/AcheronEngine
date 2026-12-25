#include "GrassSystem.h"
#include <Acheron/World/LargeTerrain.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace world;

    namespace
    {
        constexpr f32 kMapTexel = 0.5f, kBendTexel = 0.125f, kWindTexel = 2.0f;
        constexpr u32 kRanks = 800;                                  // == kGrassRanks
        constexpr u32 kBlades[5] = { 32, 48, 80, 80, 80 };           // == kGrassBlades
        constexpr u32 kGroupLanes = 128;                             // GrassCullCS: groups per block
        constexpr u32 kMaxPushers = 64, kMaxBlockers = 256;
        constexpr f32 kMaxReach = 220.0f;                            // the map reaches 256 m / 2 around the camera, less its corners' margin

    }

    GrassSystem::GrassSystem(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        if (device.caps().meshShaderTier == D3D12_MESH_SHADER_TIER_NOT_SUPPORTED) return;
        PipelineCache& pc = device.pipelines();
        m_map  = pc.createCompute({ "Grass.Map", { "World/Grass.hlsl", "GrassMapCS", "cs_6_6" } });
        m_bend = pc.createCompute({ "Grass.Bend", { "World/Grass.hlsl", "GrassBendCS", "cs_6_6" } });
        m_wind = pc.createCompute({ "Grass.Wind", { "World/Grass.hlsl", "GrassWindCS", "cs_6_6" } });
        m_args = pc.createCompute({ "Grass.Args", { "World/Grass.hlsl", "GrassArgsCS", "cs_6_6" } });
        m_cull = pc.createCompute({ "Grass.Cull", { "World/Grass.hlsl", "GrassCullCS", "cs_6_6" } });
        GraphicsPipelineDesc d{};
        d.name                   = "Grass.Draw";
        d.ms                     = { "World/Grass.hlsl", "GrassMS", "ms_6_6" };
        d.ps                     = { "World/Grass.hlsl", "GrassPS", "ps_6_6" };
        d.cullMode               = D3D12_CULL_MODE_NONE;
        d.renderTargetCount      = 1;
        d.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
        d.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_draw = pc.createGraphics(d);
    }

    GrassSystem::~GrassSystem()
    {
        for (auto& [id, v] : m_views)
        {
            for (gfx::TextureHandle t : { v.height, v.ground, v.bend, v.wind }) if (t.isValid()) m_device.destroy(t);
            if (v.list.isValid()) m_device.destroy(v.list);
        }
        for (BufferHandle b : m_readback) if (b.isValid()) m_device.destroy(b);
        for (PipelineHandle p : { m_map, m_bend, m_wind, m_args, m_cull, m_draw }) if (p.isValid()) m_device.pipelines().destroy(p);
    }

    bool GrassSystem::ready() const
    {
        for (PipelineHandle p : { m_map, m_bend, m_wind, m_args, m_cull, m_draw })
            if (!p.isValid() || !m_device.pipelines().get(p)) return false;
        return true;
    }

    GrassSystem::Frame GrassSystem::beginView(Scene& scene, const TerrainSystem& terrain, u32 viewport, bool primary, const DVec3& camera, const DVec3& renderOrigin, f32 focalPx, f32 time, f32 dt,
                                              const Vec2& windDir, f32 windStrength)
    {
        Frame f{};
        if (primary)
        {
            ++m_frame;
            m_stats = {};
            const u32 slot = m_device.frameSlot();
            if (m_pending[slot])
            {
                u32 args[4];
                std::memcpy(args, m_device.get(m_readback[slot]).mapped, sizeof(args));
                m_stats.groups = args[1];
                m_stats.blades = u64{ args[1] } * 80;
                m_pending[slot] = false;
            }
        }
        const GrassComponent* grass = nullptr;
        u32 entity = 0;
        scene.registry().each<GrassComponent>([&](ecs::EntityId e, const GrassComponent& c) { if (c.enabled && !grass) { grass = &c; entity = e.index; } });
        if (!grass || !terrain.store() || grass->density <= 0.0f || !ready()) return f;
        const content::MaterialAsset* material = m_assets.material(grass->material.id);
        if (!material) material = m_assets.material(m_assets.defaultMaterial);

        ViewState& v = m_views[viewport];
        v.frame = m_frame;
        if (!v.height.isValid())
        {
            const auto create = [&](u32 side, DXGI_FORMAT format, const char* name) {
                TextureDesc td{};
                td.width  = side;
                td.height = side;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.format = format;
                td.name   = name;
                return m_device.createTexture(td);
            };
            v.height = create(kMapSide, DXGI_FORMAT_R32_FLOAT, "Grass.Height");
            v.ground = create(kMapSide, DXGI_FORMAT_R8G8B8A8_UNORM, "Grass.Ground");
            v.bend   = create(kBendSide, DXGI_FORMAT_R16G16_FLOAT, "Grass.Bend");
            v.wind   = create(kWindSide, DXGI_FORMAT_R16G16B16A16_FLOAT, "Grass.Wind");
            BufferDesc bd{};
            bd.size   = u64{ kListCapacity } * 16;
            bd.stride = 16;
            bd.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            bd.name   = "Grass.List";
            v.list = m_device.createBuffer(bd);
        }

        const DVec3 local = camera - terrain.corner();
        const auto toView = [&](f64 x, f64 z) { return Vec2(static_cast<f32>(terrain.corner().x + x - renderOrigin.x), static_cast<f32>(terrain.corner().z + z - renderOrigin.z)); };
        const auto cell = [](f64 p, f64 texel, u32 side, f64 step) { return static_cast<i64>(std::floor(p / step)) * static_cast<i64>(std::llround(step / texel)) - side / 2; };

        f.active       = true;
        f.viewport     = viewport;
        f.windDir      = windDir;
        f.windStrength = windStrength;
        f.list         = v.list;
        GpuGrassView& g = f.view;
        // Whole metres: cells keep their name, texels lie on terrain samples.
        const i64 mx = cell(local.x, kMapTexel, kMapSide, 1.0), mz = cell(local.z, kMapTexel, kMapSide, 1.0);
        g.cellBase[0] = static_cast<i32>((mx / 2) & 0xFFFF);
        g.cellBase[1] = static_cast<i32>((mz / 2) & 0xFFFF);
        g.mapCorner   = toView(mx * f64{ kMapTexel }, mz * f64{ kMapTexel });
        const i64 bx = cell(local.x, kBendTexel, kBendSide, 0.5), bz = cell(local.z, kBendTexel, kBendSide, 0.5);
        const auto clampMove = [](i64 d) { return static_cast<i32>(std::clamp<i64>(d, -4096, 4096)); };
        f.moved[0]    = v.valid ? clampMove(bx - v.bendCell[0]) : 4096;
        f.moved[1]    = v.valid ? clampMove(bz - v.bendCell[1]) : 4096;
        v.bendCell[0] = bx;
        v.bendCell[1] = bz;
        v.valid       = true;
        g.bendWrap[0] = static_cast<u32>(bx & (kBendSide - 1));
        g.bendWrap[1] = static_cast<u32>(bz & (kBendSide - 1));
        g.bendCorner  = toView(bx * f64{ kBendTexel }, bz * f64{ kBendTexel });
        const f64 wx = std::floor(local.x / kWindTexel) - kWindSide / 2.0, wz = std::floor(local.z / kWindTexel) - kWindSide / 2.0;
        g.windCorner  = toView(wx * kWindTexel, wz * kWindTexel);
        g.heightSrv   = m_device.get(v.height).srv;
        g.groundSrv   = m_device.get(v.ground).srv;
        g.bendSrv     = m_device.get(v.bend).srv;
        g.windSrv     = m_device.get(v.wind).srv;
        g.height      = std::clamp(grass->height, 0.05f, 3.0f);
        g.width       = std::clamp(grass->width, 0.001f, 0.2f);
        g.bend        = std::clamp(grass->bend, 0.0f, 2.0f);
        g.wind        = (std::max)(grass->windStrength, 0.0f);
        g.fullDensity = std::clamp(grass->fullDensityDistance * m_distanceScale, 2.0f, 40.0f);
        g.reach       = std::clamp(grass->reach * m_distanceScale, 10.0f, 120.0f);
        g.density     = std::clamp(grass->density * m_densityScale, 0.0f, 1.0f);
        g.pixel       = 1.0f / (std::max)(focalPx, 1.0f);
        g.material    = material ? material->tableIndex : 0;
        g.entityId    = entity + 1;
        g.listSrv     = m_device.get(v.list).srv;
        g.time        = time;
        g.prevTime    = (std::max)(time - dt, 0.0f);
        g.tipColor    = grass->tipColor;
        g.baseColor   = grass->baseColor;
        g.roughness   = std::clamp(grass->roughness, 0.05f, 1.0f);
        f.keep        = std::exp(-dt / (std::max)(grass->recoverSeconds, 0.05f));

        // ---- blocks: a quadtree of 16 m cells, split where a mesh shader group list would not hold their blades ----
        auto& blocks = m_blocks;
        blocks.clear();
        const f32 ex = static_cast<f32>(local.x - mx * f64{ kMapTexel }), ez = static_cast<f32>(local.z - mz * f64{ kMapTexel });
        const auto visit = [&](auto&& self, i32 x, i32 z, u32 level) -> void {
            const f32 side = static_cast<f32>(1u << level);
            const f32 dx = (std::max)({ static_cast<f32>(x) - ex, ex - static_cast<f32>(x) - side, 0.0f }), dz = (std::max)({ static_cast<f32>(z) - ez, ez - static_cast<f32>(z) - side, 0.0f });
            const f32 d = std::sqrt(dx * dx + dz * dz);
            if (d >= g.reach) return;
            const f32 share = g.density * (d <= g.fullDensity ? 1.0f : g.fullDensity / d);
            const f32 groups = share * kRanks * side * side / static_cast<f32>(kBlades[level]);
            const bool coarse = level >= 2 && d < 14.0f, middle = level >= 1 && d < 7.0f;     // blades with more vertices up close
            if (level > 0 && (coarse || middle || groups > static_cast<f32>(kGroupLanes)))
            {
                const i32 half = 1 << (level - 1);
                for (i32 q = 0; q < 4; ++q) self(self, x + (q & 1) * half, z + (q >> 1) * half, level - 1);
                return;
            }
            blocks.push_back({ { x, z }, level, 0 });
        };
        const i32 blocksPerMap = static_cast<i32>(kMapSide * kMapTexel) / 16;
        for (i32 z = 0; z < blocksPerMap; ++z)
            for (i32 x = 0; x < blocksPerMap; ++x) visit(visit, x * 16, z * 16, kLevels - 1);
        f.blocks   = static_cast<u32>(blocks.size());
        f.blockSrv = m_device.uploadFrameStructured(blocks.data(), f.blocks);

        // ---- roads and clearings ----
        auto& blockers = m_blockers;
        blockers.clear();
        auto& reg = scene.registry();
        const f32 nearest = g.reach + 20.0f;
        const auto add = [&](const Vec4& a, const Vec4& b) {
            const f32 lx = static_cast<f32>(local.x), lz = static_cast<f32>(local.z), m = nearest + (std::max)(a.z, b.z);
            if (blockers.size() >= kMaxBlockers || (std::max)(a.x, b.x) < lx - m || (std::min)(a.x, b.x) > lx + m || (std::max)(a.y, b.y) < lz - m || (std::min)(a.y, b.y) > lz + m) return;
            blockers.push_back({ toView(a.x, a.y), toView(b.x, b.y), a.z, b.z, {} });
        };
        reg.each<RoadComponent>([&](ecs::EntityId e, const RoadComponent& rc) {
            if (!rc.enabled) return;
            m_knots.clear();
            for (const ecs::EntityId c : scene.childrenOf(e))
                if (const auto* t = reg.tryGet<TransformComponent>(c))
                {
                    const DVec3 p = t->worldPosition - terrain.corner();
                    m_knots.push_back(Vec4(static_cast<f32>(p.x), static_cast<f32>(p.z), 0.5f * rc.width * (std::max)(t->scale.x, 0.05f), 0.0f));
                }
            if (m_knots.size() < 2) return;
            m_curve.clear();
            TerrainVt::roadCurve(m_knots, rc.closed, 4.0f, m_curve);
            for (usize i = 1; i < m_curve.size(); ++i) add(m_curve[i - 1], m_curve[i]);
        });
        if (terrain.waterBanks) eachWaterBank(scene,terrain.corner(),m_knots,[&](u32) {
            m_curve.clear();
            TerrainVt::roadCurve(m_knots,false,1.5f,m_curve);
            for (usize i=1;i<m_curve.size();++i) add(m_curve[i-1],m_curve[i]);
        });
        f.blockers   = static_cast<u32>(blockers.size());
        f.blockerSrv = m_device.uploadFrameStructured(blockers.data(), f.blockers);

        // ---- what pushes the blades: characters, moving bodies, and entities that ask for it ----
        auto& pushers = m_pushers;
        pushers.clear();
        const auto push = [&](ecs::EntityId e, const DVec3& p, f32 radius) {
            if (pushers.size() >= kMaxPushers || (p - camera).lengthSq() > 40.0 * 40.0) return;
            Pusher o{};
            o.position = (p - renderOrigin).toFloat();
            o.radius   = radius;
            if (const auto it = m_last.find(e.pack()); it != m_last.end() && dt > 1e-5f)
            {
                const Vec3 moved = (p - it->second).toFloat() * (1.0f / dt);
                if (moved.lengthSq() < 60.0f * 60.0f) o.velocity = Vec2(moved.x, moved.z);
            }
            if (primary) m_last[e.pack()] = p;
            pushers.push_back(o);
        };
        reg.each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId e, const CharacterControllerComponent& c, const TransformComponent& t) {
            push(e, t.worldPosition + DVec3{ 0.0, c.radius, 0.0 }, c.radius * 1.4f);  // the position is at the feet
        });
        reg.each<RigidBodyComponent, TransformComponent>([&](ecs::EntityId e, const RigidBodyComponent& b, const TransformComponent& t) {
            if (b.bodyType == RigidBodyType::Static || reg.has<CharacterControllerComponent>(e)) return;
            const auto* mr = reg.tryGet<MeshRendererComponent>(e);
            const content::MeshAsset* mesh = mr ? m_assets.mesh(mr->mesh.id) : nullptr;
            push(e, t.worldPosition, (mesh ? mesh->sphere.w : 0.5f) * (std::max)({ t.scale.x, t.scale.y, t.scale.z }) * 0.8f);
        });
        reg.each<GrassPusherComponent, TransformComponent>([&](ecs::EntityId e, const GrassPusherComponent& c, const TransformComponent& t) { push(e, t.worldPosition, c.radius); });
        if (primary && m_last.size() > 512) m_last.clear();
        f.pushers   = static_cast<u32>(pushers.size());
        f.pusherSrv = m_device.uploadFrameStructured(pushers.data(), f.pushers);

        f.viewSrv = m_device.uploadFrameStructured(&g, 1);
        if (primary)
        {
            m_stats.active  = true;
            m_stats.blocks  = f.blocks;
            m_stats.pushers = f.pushers;
        }
        return f;
    }

    void GrassSystem::Outputs::read(RGBuilder& b) const
    {
        if (!vis.isValid()) return;
        for (RGTexture t : { height, ground, bend, wind }) b.read(t);
        b.read(list);
    }

    GrassSystem::Outputs GrassSystem::addPasses(RenderGraph& graph, const WorldViewCB& cb, const Frame& f, std::span<const u8> cull, RGTexture vis, RGTexture depth, RGTexture hzb, u32 width, u32 height, bool primary)
    {
        const ViewState& v = m_views.at(f.viewport);
        struct MapData { RGTexture height, ground; };
        const RGTexture heightIn = graph.importTexture(v.height), groundIn = graph.importTexture(v.ground), bendIn = graph.importTexture(v.bend), windIn = graph.importTexture(v.wind);
        const MapData& m = graph.addPass<MapData>("Grass Maps", RGQueue::Graphics,
            [&](RGBuilder& b, MapData& d) { b.computePass();
                d.height = b.write(heightIn, RGAccess::UnorderedAccess);
                d.ground = b.write(groundIn, RGAccess::UnorderedAccess);
            },
            [this, cb, f](const MapData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_map);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[5] = { f.viewSrv, ctx.uav(d.height), ctx.uav(d.ground), f.blockerSrv, f.blockers };
                cmd.setPushConstants(a, 5);
                cmd.dispatch(kMapSide / 8, kMapSide / 8);
            });
        struct WindData { RGTexture wind; };
        const WindData& wd = graph.addPass<WindData>("Grass Wind", RGQueue::Graphics,  // T26.3: reads the height of the ground, for pushes
            [&](RGBuilder& b, WindData& d) { b.computePass(); b.read(m.height); d.wind = b.write(windIn, RGAccess::UnorderedAccess); },
            [this, cb, f](const WindData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_wind);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                u32 w[5] = { f.viewSrv, ctx.uav(d.wind) };
                w[2] = std::bit_cast<u32>(f.windDir.x);
                w[3] = std::bit_cast<u32>(f.windDir.y);
                w[4] = std::bit_cast<u32>(f.windStrength);
                cmd.setPushConstants(w, 5);
                cmd.dispatch(kWindSide / 8, kWindSide / 8);
            });
        struct BendData { RGTexture bend; };
        const BendData& n = graph.addPass<BendData>("Grass Bend", RGQueue::Graphics,
            [&](RGBuilder& b, BendData& d) { b.computePass();
                b.read(m.height);
                d.bend = b.write(bendIn, RGAccess::UnorderedAccess);
            },
            [this, cb, f](const BendData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_bend);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[7] = { f.viewSrv, ctx.uav(d.bend), f.pusherSrv, f.pushers, std::bit_cast<u32>(f.keep), static_cast<u32>(f.moved[0]), static_cast<u32>(f.moved[1]) };
                cmd.setPushConstants(a, 7);
                cmd.dispatch(kBendSide / 8, kBendSide / 8);
            });

        const auto readMaps = [&](RGBuilder& b) { b.read(m.height); b.read(m.ground); b.read(n.bend); b.read(wd.wind); };
        struct CullData { RGTexture hzb; RGBuffer list, args; };
        const RGBuffer listIn = graph.importBuffer(v.list);
        const CullData& c = graph.addPass<CullData>("Grass Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) { b.computePass();
                readMaps(b);
                if (hzb.isValid()) d.hzb = b.read(hzb);
                d.list = b.write(listIn, RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Grass.Args", { 16, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, f, planes = std::vector<u8>(cull.begin(), cull.end())](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[1] = { ctx.uav(d.args) };
                cmd.setPushConstants(a, 1);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_cull);
                if (!cmd.hasValidPipeline() || f.blocks == 0) return;
                cmd.setPassConstants(cmd.uploadTransient(planes.data(), planes.size(), 256).gpu);
                const u32 p[8] = { f.viewSrv, f.blockSrv, f.blocks, ctx.uav(d.list), ctx.uav(d.args), kListCapacity,
                                   d.hzb.isValid() ? ctx.srv(d.hzb) : kInvalidIndex, d.hzb.isValid() ? ctx.texture(d.hzb).desc.mipLevels : 1u };
                cmd.setPushConstants(p, 8);
                cmd.dispatch(f.blocks);
            });
        struct DrawData { RGTexture vis, depth; RGBuffer list, args; };
        const DrawData& r = graph.addPass<DrawData>("Grass", RGQueue::Graphics,
            [&](RGBuilder& b, DrawData& d) {
                readMaps(b);
                d.vis   = b.write(vis, RGAccess::RenderTarget);
                d.depth = b.write(depth, RGAccess::DepthWrite);
                d.list  = b.read(c.list);
                d.args  = b.read(c.args, RGAccess::IndirectArgs);
            },
            [this, cb, f, width, height](const DrawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_draw);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { f.viewSrv, ctx.srv(d.list) };
                cmd.setPushConstants(a, 2);
                cmd.executeIndirect(ctx.device().dispatchMeshIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
            });
        if (primary)
        {
            const u32 slot = m_device.frameSlot();
            if (!m_readback[slot].isValid())
            {
                BufferDesc bd{};
                bd.size   = 64;
                bd.usage  = BufferUsage::None;
                bd.memory = MemoryType::Readback;
                bd.name   = "Grass.StatsReadback";
                m_readback[slot] = m_device.createBuffer(bd);
            }
            struct ReadData { RGBuffer src, dst; };
            const RGBuffer dst = graph.importBuffer(m_readback[slot]);
            graph.addPass<ReadData>("Grass Readback", RGQueue::Graphics,
                [&](RGBuilder& b, ReadData& d) {
                    d.src = b.read(c.args, RGAccess::CopySource);
                    d.dst = b.write(dst, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [](const ReadData& d, RGContext& ctx) {
                    ctx.cmd.flushBarriers();
                    ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 0, 16);
                });
            m_pending[slot] = true;
        }
        return { r.vis, r.depth, m.height, m.ground, n.bend, wd.wind, c.list };
    }
}

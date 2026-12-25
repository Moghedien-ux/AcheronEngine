// T26.3 (see AirSystem.h).
#include "AirSystem.h"
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/Scene.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <format>

namespace acheron::render::detail
{
    using namespace gfx;
    using namespace world;

    AirSystem::AirSystem(GfxDevice& device) : m_device(device)
    {
        m_map = device.pipelines().createCompute({ "Air.Map", { "World/Air.hlsl", "AirMapCS", "cs_6_6" } });
    }
    AirSystem::~AirSystem()
    {
        for (const gfx::TextureHandle t : m_maps) if (t.isValid()) m_device.destroy(t);
    }

    void AirSystem::off(Scene& scene)
    {
        scene.air().shared = false;
        scene.air().pushes.clear();
        scene.air().blasts.clear();
        m_last.clear();
        m_on      = false;
        m_written = 0;
        m_pushes = m_bodies = 0;
    }

    void AirSystem::beginFrame(Scene& scene, const Vec3& wind, const DVec3& eye, const DVec3& renderOrigin, f32 dt, bool cut)
    {
        if (!m_device.pipelines().get(m_map)) { off(scene); return; }
        if (!m_maps[0].isValid())
            for (gfx::TextureHandle& t : m_maps)
            {
                TextureDesc td{};
                td.width = td.height = kSide;
                td.usage  = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
                td.name   = "Air.Map";
                t = m_device.createTexture(td);
            }
        // Played time stands still in a pause, and so does the air.
        const f64 played = scene.playTime();
        if (played > 0.0) dt = static_cast<f32>(played - m_played);
        m_played = played;
        updateAir(scene, wind, eye, std::clamp(dt, 0.0f, 0.1f));

        AirNow& air = scene.air();
        m_wind = air.wind;
        m_way  = air.way;
        const Vec3 origin = renderOrigin.toFloat();
        m_gpuPushes.assign(air.pushes.begin(), air.pushes.end());
        for (AirPush& p : m_gpuPushes) p.center = p.center - origin;
        m_pushes  = static_cast<u32>(m_gpuPushes.size());
        m_pushSrv = m_pushes ? m_device.uploadFrameStructured(m_gpuPushes.data(), m_pushes) : kInvalidIndex;

        // ---- bodies that part plants: the nearest ones ----
        m_near.clear();
        ecs::Registry& reg = scene.registry();
        const auto add = [&](ecs::EntityId e, const DVec3& foot, f32 radius, f32 height) {
            const f64 d = (foot - eye).lengthSq();
            if (d > 45.0 * 45.0) return;
            const Near n{ static_cast<f32>(d), e.pack(), foot, radius, height };
            if (m_near.size() < kMaxBodies) m_near.push_back(n);
            else if (const auto most = std::ranges::max_element(m_near, {}, &Near::distance); most->distance > n.distance) *most = n;
        };
        reg.each<CharacterControllerComponent, TransformComponent>([&](ecs::EntityId e, const CharacterControllerComponent& c, const TransformComponent& t) { add(e, t.worldPosition, c.radius, c.height); });
        reg.each<RigidBodyComponent, ColliderComponent, TransformComponent>([&](ecs::EntityId e, const RigidBodyComponent& b, const ColliderComponent& c, const TransformComponent& t) {
            if (b.bodyType == RigidBodyType::Static || c.isTrigger || reg.has<CharacterControllerComponent>(e)) return;
            const Vec3 half = c.shape == ColliderShape::Box ? c.halfExtents : c.shape == ColliderShape::Sphere ? Vec3{ c.radius, c.radius, c.radius } : Vec3{ c.radius, c.height * 0.5f, c.radius };
            add(e, t.worldPosition - DVec3{ 0.0, half.y, 0.0 }, std::clamp((std::max)(half.x, half.z), 0.1f, 2.5f), half.y * 2.0f);
        });
        std::vector<Body>& bodies = m_gpuBodies;
        bodies.clear();
        m_lastNew.clear();
        for (const Near& n : m_near)
        {
            DVec3 before = n.foot;
            if (const auto it = std::ranges::find(m_last, n.entity, &Last::entity); it != m_last.end() && !cut && (it->foot - n.foot).lengthSq() < 9.0) before = it->foot;
            bodies.push_back({ (n.foot - renderOrigin).toFloat(), n.radius, (before - renderOrigin).toFloat(), n.height });
            m_lastNew.push_back({ n.entity, n.foot });
        }
        std::swap(m_last, m_lastNew);
        m_bodies  = static_cast<u32>(bodies.size());
        m_bodySrv = m_bodies ? m_device.uploadFrameStructured(bodies.data(), m_bodies) : kInvalidIndex;

        m_on = m_written > 0;  // the first frame has no map to read yet
        if (m_on)
        {
            m_nowSrv    = m_device.get(m_maps[(m_next + kRing - 1) % kRing]).srv;
            m_beforeSrv = m_written > 1 && !cut ? m_device.get(m_maps[(m_next + kRing - 2) % kRing]).srv : m_nowSrv;
        }
    }

    void AirSystem::fillView(WorldViewCB& cb) const
    {
        cb.airWind     = Vec4(m_wind, 0.0f);
        cb.air[0]      = m_on ? m_nowSrv : kInvalidIndex;
        cb.air[1]      = m_on ? m_beforeSrv : kInvalidIndex;
        cb.air[2]      = m_pushSrv;
        cb.air[3]      = m_bodySrv;
        cb.airCount[0] = m_pushes;
        cb.airCount[1] = m_bodies;
    }

    void AirSystem::addPass(RenderGraph& graph, const WorldViewCB& cb)
    {
        if (!m_maps[0].isValid() || !m_device.pipelines().get(m_map)) return;
        const RGTexture map = graph.importTexture(m_maps[m_next], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        struct Data { RGTexture map; };
        graph.addPass<Data>("Air Map", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass(); b.sideEffect(); d.map = b.write(map, RGAccess::UnorderedAccess); },
            [this, cb, way = m_way](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_map);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.map), std::bit_cast<u32>(way.x), std::bit_cast<u32>(way.y) };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(kSide / 8, kSide / 8);
            });
        m_next = (m_next + 1) % kRing;
        ++m_written;
    }

}

namespace acheron::render
{
    using namespace gfx;
    using namespace world;

    std::string checkAirOnGpu(GfxDevice& device)
    {
        using detail::WorldViewCB;
        AirNow air;
        air.wind = { 7.0f, 0.4f, -3.0f };
        air.way  = { 5301.7f, 9120.3f };
        air.pushes.push_back({ { 10, 2, 5 }, 12, { 0, 1, 0 }, 9, 0.5f, 0, AirPushKind::Wind });
        air.pushes.push_back({ { -20, 0, 8 }, 15, { 0, 1, 0 }, 6, 1.0f, 0, AirPushKind::Pull });
        air.pushes.push_back({ { 30, 3, -20 }, 18, { 0.6f, 0.8f, 0 }, 14, 0.3f, 0, AirPushKind::Whirl });
        air.pushes.push_back({ { 0, 0, -30 }, 25, { 0, 1, 0 }, 30, 1.0f, 14, AirPushKind::Blast });
        AirPush box{ { 5, 1, 25 }, 14, { 1, 0, 0 }, 8, 0.6f, 0, AirPushKind::Wind };
        box.box = 1; box.side[0] = Vec4(0.08f, 0, 0.06f, 0); box.side[1] = Vec4(0, 0.25f, 0, 0); box.side[2] = Vec4(-0.06f, 0, 0.08f, 0);
        air.pushes.push_back(box);

        constexpr u32 kPlaces = 512;
        std::vector<Vec4> places(kPlaces);
        for (u32 i = 0; i < kPlaces; ++i)
            places[i] = Vec4(static_cast<f32>(i % 32u) * 2.7f - 41.0f, static_cast<f32>(i % 5u) * 1.3f, static_cast<f32>(i / 32u) * 5.1f - 39.0f, 0.0f);

        BufferDesc od{}; od.size = kPlaces * sizeof(Vec4); od.stride = sizeof(Vec4); od.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess; od.name = "AirTest.Out";
        BufferDesc rd{}; rd.size = od.size; rd.usage = BufferUsage::None; rd.memory = MemoryType::Readback; rd.name = "AirTest.Readback";
        const BufferHandle out = device.createBuffer(od), back = device.createBuffer(rd);
        const PipelineHandle test = device.pipelines().createCompute({ "Air.Test", { "World/Air.hlsl", "AirTestCS", "cs_6_6" } });
        const u32 placeSrv = device.uploadFrameStructured(places.data(), kPlaces), pushSrv = device.uploadFrameStructured(air.pushes.data(), static_cast<u32>(air.pushes.size()));
        RenderGraph graph(device);
        graph.reset();
        const RGBuffer outIn = graph.importBuffer(out), backIn = graph.importBuffer(back);
        struct Data { RGBuffer out; };
        const Data& r = graph.addPass<Data>("AirTest", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass(); b.sideEffect(); d.out = b.write(outIn, RGAccess::UnorderedAccess); },
            [&](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(test);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(WorldViewCB{});
                const u32 a[11] = { placeSrv, ctx.uav(d.out), pushSrv, static_cast<u32>(air.pushes.size()), std::bit_cast<u32>(air.wind.x), std::bit_cast<u32>(air.wind.y), std::bit_cast<u32>(air.wind.z),
                                    std::bit_cast<u32>(air.way.x), std::bit_cast<u32>(air.way.y), 0u, kPlaces };
                cmd.setPushConstants(a, 11);
                cmd.dispatch(kPlaces / 64);
            });
        struct Copy { RGBuffer from, to; };
        graph.addPass<Copy>("AirTestReadback", RGQueue::Graphics,
            [&](RGBuilder& b, Copy& d) { b.sideEffect(); d.from = b.read(r.out, RGAccess::CopySource); d.to = b.write(backIn, RGAccess::CopyDest); },
            [](const Copy& d, RGContext& ctx) { ctx.cmd.flushBarriers(); ctx.cmd.native()->CopyResource(ctx.buffer(d.to).resource.Get(), ctx.buffer(d.from).resource.Get()); });
        graph.execute();
        device.waitIdle();
        std::vector<Vec4> got(kPlaces);
        std::memcpy(got.data(), device.get(back).mapped, od.size);
        device.destroy(out);
        device.destroy(back);
        f32 worst = 0.0f;
        u32 pushed = 0;
        for (u32 i = 0; i < kPlaces; ++i)
        {
            const Vec3 p = places[i].xyz(), want = airAt(air, p);
            worst = (std::max)(worst, (want - got[i].xyz()).length());
            if (airPushes(air, p).length() > 0.5f) ++pushed;
        }
        if (pushed < 50) return std::format("the test pushes only {} of its places", pushed);
        if (!(worst < 0.02f)) return std::format("processor and graphics card differ by {:.4f} m/s", worst);
        return {};
    }
}

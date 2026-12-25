#include <Acheron/World/Combat.h>
#include "FurSystem.h"
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/CommandList.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace acheron::render::detail
{
    using namespace gfx;

    namespace
    {
        constexpr u32 kVolume = 128, kSplatRanks = 8;     // == kFurVolume, kFurSplatRanks
        constexpr u64 kSumBytes = u64{ kVolume } * kVolume * kVolume * 4;

        struct GpuFurSim        // == FurSimJob (FurSim.hlsl)
        {
            Vec3 shift; f32 dt;
            Vec3 wind;  f32 time;
            u32 fur, guides, capsules, capsuleCount;
            f32 stiffness, damping;
            u32 fresh; f32 catches;
        };
        static_assert(sizeof(GpuFurSim) == 64);
        struct GpuFurCapsule { Vec3 a; f32 radius; Vec3 b; f32 pad; };
    }

    FurSystem::FurSystem(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        PipelineCache& pc = device.pipelines();
        m_args    = pc.createCompute({ "Fur.Args", { "World/Fur.hlsl", "FurArgsCS", "cs_6_6" } });
        m_cull    = pc.createCompute({ "Fur.Cull", { "World/Fur.hlsl", "FurCullCS", "cs_6_6" } });
        m_raster  = pc.createCompute({ "Fur.Raster", { "World/Fur.hlsl", "FurRasterCS", "cs_6_6" } });
        m_density = pc.createCompute({ "Fur.Density", { "World/Fur.hlsl", "FurDensityCS", "cs_6_6" } });
        m_volume  = pc.createCompute({ "Fur.Volume", { "World/Fur.hlsl", "FurVolumeCS", "cs_6_6" } });
        m_zero    = pc.createCompute({ "Fur.Zero", { "World/Fur.hlsl", "FurZeroCS", "cs_6_6" } });
        m_sim     = pc.createCompute({ "Fur.Sim", { "World/FurSim.hlsl", "FurSimCS", "cs_6_6" } });
        GraphicsPipelineDesc d{};
        d.name                   = "Fur.Merge";
        d.vs                     = { "World/Fur.hlsl", "FurMergeVS", "vs_6_6" };
        d.ps                     = { "World/Fur.hlsl", "FurMergePS", "ps_6_6" };
        d.cullMode               = D3D12_CULL_MODE_NONE;
        d.depthClip              = false;
        d.renderTargetCount      = 1;
        d.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
        d.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_merge = pc.createGraphics(d);
    }

    FurSystem::~FurSystem()
    {
        for (auto& [id, g] : m_grooms)
        {
            if (g.growing.valid()) g.growing.wait();
            for (BufferHandle b : { g.buffer, g.links, g.coat }) if (b.isValid()) m_device.destroy(b);
        }
        for (auto& [id, v] : m_views)
            for (BufferHandle b : { v.vis64, v.drawn }) if (b.isValid()) m_device.destroy(b);
        for (auto& [id, e] : m_entities)
        {
            if (e.volume.isValid()) m_device.destroy(e.volume);
            for (BufferHandle b : { e.guides, e.sway }) if (b.isValid()) m_device.destroy(b);
        }
        for (BufferHandle b : m_readback) if (b.isValid()) m_device.destroy(b);
        for (PipelineHandle p : { m_args, m_cull, m_raster, m_merge, m_density, m_volume, m_zero, m_sim }) if (p.isValid()) m_device.pipelines().destroy(p);
    }

    bool FurSystem::ready() const
    {
        for (PipelineHandle p : { m_args, m_cull, m_raster, m_merge, m_density, m_volume, m_zero, m_sim })
            if (!p.isValid() || !m_device.pipelines().get(p)) return false;
        return true;
    }

    f32 FurSystem::shareOf(const content::MeshAsset& mesh)
    {
        const content::MeshAsset* body = m_assets.mesh(world::bodyOfCovered(mesh.path));
        if (!body) return 1.0f;
        const auto [it, fresh] = m_shares.try_emplace(mesh.id, 1.0f);
        if (!fresh) return it->second;
        const auto area = [](const content::MeshAsset& m) {
            const usize n = m.lods.empty() ? m.cpuIndices.size() : (std::min)(m.cpuIndices.size(), static_cast<usize>(m.lods[0].indexCount));
            f64 sum = 0.0;
            for (usize i = 0; i + 2 < n; i += 3)
            {
                const Vec3 a = m.cpuVertices[m.cpuIndices[i]].position;
                sum += Vec3::cross(m.cpuVertices[m.cpuIndices[i + 1]].position - a, m.cpuVertices[m.cpuIndices[i + 2]].position - a).length();
            }
            return sum;
        };
        return it->second = static_cast<f32>(std::clamp(area(mesh) / (std::max)(area(*body), 1e-9), 0.0, 1.0));
    }

    const FurSystem::Groom* FurSystem::groom(const content::MeshAsset& mesh, u32 strands, bool wait)
    {
        if (const f32 share = shareOf(mesh); share < 1.0f) strands = (std::max)(static_cast<u32>(static_cast<f32>(strands) * share), world::kFurChunk);
        Groom& g = m_grooms[mesh.id];
        if (!g.growing.valid() && (g.wanted != strands || g.revision != mesh.revision) && !mesh.cpuIndices.empty())
        {
            if (g.revision != mesh.revision && g.buffer.isValid()) { m_device.destroy(g.buffer); g.buffer = {}; g.count = 0; ++g.stamp; }  // its triangles are gone
            g.wanted   = strands;
            g.revision = mesh.revision;
            const usize used = mesh.lods.empty() ? mesh.cpuIndices.size() : (std::min)(mesh.cpuIndices.size(), static_cast<usize>(mesh.lods[0].indexCount));
            g.growing = std::async(std::launch::async,
                [vertices = mesh.cpuVertices, weights = mesh.cpuSkinWeights, indices = std::vector<u32>(mesh.cpuIndices.begin(), mesh.cpuIndices.begin() + static_cast<std::ptrdiff_t>(used)), style = world::furStyleOf(mesh), strands, name = mesh.name] {
                    const auto t0 = std::chrono::steady_clock::now();
                    Grown r{ world::growFur(vertices, indices, strands, style), world::furCoat(vertices, style) };
                    r.area  = world::furArea(vertices, indices, r.coat);
                    r.links = world::linkFur(vertices, indices, r.strands);
                    r.body  = world::bodyCapsules(vertices, weights);
                    u32 top = 0;
                    for (const world::FurStrand& s : r.strands) top = (std::max)(top, s.shape >> 20);
                    r.longest = static_cast<f32>(top) / 4095.0f * world::kFurMaxLength;
                    ACH_LOG_INFO("Fur", "'{}': {} strands up to {:.0f} mm, grown in {:.0f} ms.", name, r.strands.size(), r.longest * 1000.0f,
                        std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count());
                    return r;
                });
        }
        if (g.growing.valid() && (wait || g.growing.wait_for(std::chrono::seconds(0)) == std::future_status::ready))
        {
            Grown r = g.growing.get();
            for (BufferHandle b : { g.buffer, g.links, g.coat }) if (b.isValid()) m_device.destroy(b);
            g.buffer  = g.links = g.coat = {};
            g.area    = r.area;
            g.body    = std::move(r.body);
            ++g.stamp;
            g.count   = static_cast<u32>(r.strands.size());
            g.longest = r.longest;
            if (g.count > 0)
            {
                BufferDesc d{};
                d.size   = r.strands.size() * sizeof(world::FurStrand);
                d.stride = sizeof(world::FurStrand);
                d.usage  = BufferUsage::ShaderResource;
                d.name   = "Fur.Strands";
                g.buffer = m_device.createBuffer(d, r.strands.data());
                d.size   = r.links.size() * 4;
                d.stride = 8;
                d.name   = "Fur.Links";
                g.links  = m_device.createBuffer(d, r.links.data());
                d.size   = r.coat.size() * sizeof(world::FurCoatVertex);
                d.name   = "Fur.Coat";
                g.coat   = m_device.createBuffer(d, r.coat.data());
            }
        }
        return g.buffer.isValid() ? &g : nullptr;
    }

    FurSystem::Coat FurSystem::coat(const world::FurComponent& fur, const content::MeshAsset& mesh, bool wait)
    {
        const Groom* g = groom(mesh, static_cast<u32>(std::clamp(fur.strands, 1, 4000)) * 1000u, wait);
        return g && g->coat.isValid() ? Coat{ m_device.get(g->coat).srv, g->longest * fur.length } : Coat{};
    }

    u32 FurSystem::addCoat(const CoatSource& s)
    {
        const Groom& g = m_grooms.at(s.mesh->id);
        if (m_coats.size() >= 4095 || !g.coat.isValid()) return 0;
        GpuFurView v{};
        v.strands     = m_device.get(g.coat).srv;
        v.material    = s.skin;
        v.entityId    = s.entityId;
        v.volumeSrv   = v.prevBase = v.links = v.sway = v.instance = kInvalidIndex;
        // Side area of the hair per area of skin and length: strands per area times their mean width (FurWidth).
        v.width       = static_cast<f32>(g.count) / (std::max)(g.area, 1e-4f) * std::clamp(s.fur->density, 0.01f, 1.0f) * (std::max)(s.fur->width, 0.005f) * 0.001f * 0.76f;
        v.gravity     = Vec3{ 0.0f, -s.fur->gravity, 0.0f };
        v.lengthScale = s.fur->length;
        v.tint        = s.fur->tint;
        v.roughness   = s.fur->roughness;
        v.density     = s.share;
        v.shadow      = s.fur->selfShadow;
        m_coats.push_back(v);
        return static_cast<u32>(m_coats.size());
    }

    FurSystem::Frame FurSystem::beginView(std::span<const Source> sources, u32 viewport, bool primary, bool deterministic, bool cut, const Mat4& viewProj, f32 projScale, u32 width, u32 height,
                                          f32 minPixels, f32 time, f32 dt, const DVec3& renderOrigin, bool simulate, const Vec2& windDir, f32 windStrength)
    {
        Frame f{};
        f.viewport = viewport;
        std::vector<GpuFurView> views;
        const auto upload = [&] {   // coats have fixed places behind the strands
            const f32 pixel = 2.0f / (projScale * static_cast<f32>(height));
            std::vector<GpuFurView> all = views;
            if (!m_coats.empty()) all.resize(kMaxFurs);
            for (GpuFurView c : m_coats) { c.pixel = pixel; all.push_back(c); }
            if (!all.empty()) f.viewSrv = m_device.uploadFrameStructured(all.data(), static_cast<u32>(all.size()));
        };
        if (primary)
        {
            ++m_frame;
            m_stats = {};
            const u32 slot = m_device.frameSlot();
            if (m_pending[slot])
            {
                std::memcpy(&m_stats.drawn, m_device.get(m_readback[slot]).mapped, 4);
                m_pending[slot] = false;
            }
            for (auto it = m_entities.begin(); it != m_entities.end();)
            {
                if (it->second.frame + 120 < m_frame)
                {
                    m_device.destroy(it->second.volume);
                    for (BufferHandle b : { it->second.guides, it->second.sway }) if (b.isValid()) m_device.destroy(b);
                    it = m_entities.erase(it);
                }
                else ++it;
            }
        }
        std::vector<GpuFurSim> sims;                                   // T13.4, by view; guides 0 = none
        std::vector<EntityState*> states;
        Vec2 lo{ 1e9f, 1e9f }, hi{ -1e9f, -1e9f };
        bool everywhere = false;
        const content::MaterialAsset* material = m_assets.material(m_assets.furMaterial);
        for (const Source& s : sources)
        {
            if (views.size() >= kMaxFurs || !material) break;
            const u32 wanted = static_cast<u32>(std::clamp(s.fur->strands, 1, 4000)) * 1000u;
            const Groom* g = groom(*s.mesh, wanted, deterministic);
            if (!g || f.strands + g->count > kMaxStrands) continue;
            const f32 scale = (std::max)({ Vec3(s.world.m._11, s.world.m._12, s.world.m._13).length(), Vec3(s.world.m._21, s.world.m._22, s.world.m._23).length(), Vec3(s.world.m._31, s.world.m._32, s.world.m._33).length() });

            // World box of the pose and its fur.
            Vec3 a{ 1e9f, 1e9f, 1e9f }, b{ -1e9f, -1e9f, -1e9f };
            const auto add = [&](const Vec3& p, f32 r) {
                a = { (std::min)(a.x, p.x - r), (std::min)(a.y, p.y - r), (std::min)(a.z, p.z - r) };
                b = { (std::max)(b.x, p.x + r), (std::max)(b.y, p.y + r), (std::max)(b.z, p.z + r) };
            };
            if (s.skin && s.skinnedVertex != kInvalidIndex)
                for (const auto& [joint, ball] : s.mesh->jointBounds)
                {
                    if (joint >= s.skin->skinMatrices.size()) continue;
                    const auto& J = s.skin->skinMatrices[joint].m;
                    const f32 grow = (std::max)({ Vec3(J._11, J._12, J._13).length(), Vec3(J._21, J._22, J._23).length(), Vec3(J._31, J._32, J._33).length() });
                    add(s.world.transformPoint(s.skin->skinMatrices[joint].transformPoint(ball.xyz())), ball.w * grow * scale);
                }
            if (a.x > b.x)
                for (u32 c = 0; c < 8; ++c)
                    add(s.world.transformPoint({ c & 1 ? s.mesh->bounds.max.x : s.mesh->bounds.min.x, c & 2 ? s.mesh->bounds.max.y : s.mesh->bounds.min.y, c & 4 ? s.mesh->bounds.max.z : s.mesh->bounds.min.z }), 0.0f);
            const f32 reach = g->longest * s.fur->length * 1.25f + 0.03f;
            a = a - Vec3{ reach, reach, reach };
            b = b + Vec3{ reach, reach, reach };

            EntityState& e = m_entities[s.entity ^ (u64{ viewport + 1 } << 56)];
            if (!e.volume.isValid())
            {
                TextureDesc td{};
                td.dimension        = TextureDimension::Texture3D;
                td.width            = td.height = kVolume;
                td.depthOrArraySize = kVolume;
                td.format           = DXGI_FORMAT_R16_FLOAT;
                td.usage            = TextureUsage::ShaderResource | TextureUsage::UnorderedAccess;
                td.name             = "Fur.Density";
                e.volume = m_device.createTexture(td);
            }
            // A light swing in the direction of the wind.
            const f32 phase = static_cast<f32>(s.entity % 97u), gust = 0.55f + 0.30f * std::sin(time * 1.7f + phase) + 0.15f * std::sin(time * 4.3f + phase * 1.7f);
            const bool simulated = simulate && s.fur->simulate && g->links.isValid();
            const Vec3 wind = simulated ? Vec3{} : Vec3{ windDir.x, 0.0f, windDir.y } * ((std::min)(windStrength, 2.0f) * s.fur->windStrength * 0.35f * gust);

            GpuFurView v{};
            v.strands    = m_device.get(g->buffer).srv;
            v.count      = g->count;
            v.first      = f.strands;
            v.instance   = s.instance;
            v.vertexBase = s.skinnedVertex != kInvalidIndex ? s.skinnedVertex : s.mesh->firstVertex;
            v.firstIndex = s.mesh->firstIndex;
            v.material   = material->tableIndex;
            v.entityId   = s.entityId;
            // Whole voxels: the box changes its size in steps and its place by voxels, so that the volume does not swim.
            const auto side = [](f32 w) { return std::ceil(w / 0.16f) * 0.16f; };
            v.volumeSize = { side(b.x - a.x), side(b.y - a.y), side(b.z - a.z) };
            const auto low = [](f32 from, f32 to, f32 size) { const f32 voxel = size / static_cast<f32>(kVolume); return std::floor(((from + to - size) * 0.5f) / voxel) * voxel; };
            v.volumeLow  = { low(a.x, b.x, v.volumeSize.x), low(a.y, b.y, v.volumeSize.y), low(a.z, b.z, v.volumeSize.z) };
            v.volumeSrv  = m_device.get(e.volume).srv;
            v.width      = (std::max)(s.fur->width, 0.005f) * 0.001f;
            v.gravity    = Vec3{ 0.0f, -s.fur->gravity, 0.0f };
            v.lengthScale = s.fur->length;
            v.wind       = wind;
            v.prevWind   = e.frame + 1 == m_frame && !cut ? e.wind : wind;
            v.clump      = s.fur->clump;
            v.tint       = s.fur->tint;
            v.roughness  = s.fur->roughness;
            v.minPixels  = minPixels;
            v.pixel      = 2.0f / (projScale * static_cast<f32>(height));
            v.curl       = s.fur->curl;
            v.density    = std::clamp(s.fur->density, 0.01f, 1.0f) * s.share;
            v.shadow     = s.fur->selfShadow;
            v.prevBase   = s.skinnedVertex != kInvalidIndex ? s.skinnedVertex + s.mesh->vertexCount : kInvalidIndex;
            v.links      = v.sway = kInvalidIndex;
            GpuFurSim sim{};
            Item item{ e.volume, g->count };
            if (simulated)
            {
                const u32 guides = (std::min)(g->count / world::kFurChunk, 65536u);
                if (e.guideCount != guides || e.stamp != g->stamp)
                {
                    for (BufferHandle old : { e.guides, e.sway }) if (old.isValid()) m_device.destroy(old);
                    BufferDesc d{};
                    d.size   = u64{ guides } * 48;
                    d.stride = 48;
                    d.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
                    d.name   = "Fur.Guides";
                    e.guides = m_device.createBuffer(d);
                    d.name   = "Fur.Sway";
                    e.sway   = m_device.createBuffer(d);
                    e.guideCount = guides;
                    e.stamp      = g->stamp;
                    e.stepped    = 0;
                }
                v.links  = m_device.get(g->links).srv;
                v.sway   = m_device.get(e.sway).srv;
                v.guides = guides;
                item.guides     = e.guides;
                item.sway       = e.sway;
                item.guideCount = guides;

                std::vector<GpuFurCapsule> capsules;
                if (s.skin)
                    for (const world::BodyCapsule& c : g->body)
                    {
                        if (c.joint >= s.skin->skinMatrices.size()) continue;
                        const Mat4& J = s.skin->skinMatrices[c.joint];
                        capsules.push_back({ s.world.transformPoint(J.transformPoint(c.a)), c.radius * scale, s.world.transformPoint(J.transformPoint(c.b)), 0.0f });
                    }
                sim.shift        = (e.origin - renderOrigin).toFloat();
                sim.dt           = std::clamp(dt, 1e-4f, 0.05f);
                sim.wind         = Vec3{ windDir.x, 0.0f, windDir.y } * ((std::min)(windStrength, 2.0f) * s.fur->windStrength);
                sim.catches      = s.fur->windStrength;  // T26.3
                sim.time         = time;
                sim.fur          = static_cast<u32>(views.size());
                sim.guides       = guides;
                sim.capsuleCount = static_cast<u32>(capsules.size());
                sim.capsules     = m_device.uploadFrameStructured(capsules.data(), sim.capsuleCount);
                sim.stiffness    = std::clamp(s.fur->stiffness, 2.0f, 200.0f);
                sim.damping      = std::clamp(s.fur->damping, 0.02f, 2.0f);
                sim.fresh        = e.stepped == 0 || e.stepped + 1 != m_frame ? 1u : 0u;
            }
            views.push_back(v);
            sims.push_back(sim);
            states.push_back(&e);
            e.wind  = wind;
            e.frame = m_frame;
            f.items.push_back(item);
            f.strands += g->count;

            for (u32 c = 0; c < 8; ++c)
            {
                const Vec4 p = viewProj.transformVec4(Vec4(c & 1 ? b.x : a.x, c & 2 ? b.y : a.y, c & 4 ? b.z : a.z, 1.0f));
                if (p.w < 0.05f) { everywhere = true; continue; }
                lo = { (std::min)(lo.x, p.x / p.w), (std::min)(lo.y, p.y / p.w) };
                hi = { (std::max)(hi.x, p.x / p.w), (std::max)(hi.y, p.y / p.w) };
            }
        }
        upload();
        if (views.empty()) return f;
        const f32 w = static_cast<f32>(width), h = static_cast<f32>(height);
        f.rect = { 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
        if (!everywhere)
        {
            f.rect.left   = static_cast<LONG>(std::clamp((lo.x * 0.5f + 0.5f) * w - 16.0f, 0.0f, w));
            f.rect.right  = static_cast<LONG>(std::clamp((hi.x * 0.5f + 0.5f) * w + 17.0f, 0.0f, w));
            f.rect.top    = static_cast<LONG>(std::clamp((0.5f - hi.y * 0.5f) * h - 16.0f, 0.0f, h));
            f.rect.bottom = static_cast<LONG>(std::clamp((0.5f - lo.y * 0.5f) * h + 17.0f, 0.0f, h));
        }
        if (f.rect.right <= f.rect.left || f.rect.bottom <= f.rect.top) { f.items.clear(); return f; }  // out of sight

        ViewState& vs = m_views[viewport];
        if (!vs.vis64.isValid() || vs.width != width || vs.height != height)
        {
            if (vs.vis64.isValid()) m_device.destroy(vs.vis64);
            BufferDesc d{};
            d.size  = (u64{ width } * height * 8 + 15) & ~u64{ 15 };
            d.usage = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            d.name  = "Fur.Vis64";
            vs.vis64  = m_device.createBuffer(d);
            vs.width  = width;
            vs.height = height;
            vs.fresh  = true;
        }
        const u32 capacity = (std::min)((f.strands + 65535u) / 65536u * 65536u, kMaxDrawn);
        if (vs.capacity < capacity)
        {
            if (vs.drawn.isValid()) m_device.destroy(vs.drawn);
            BufferDesc d{};
            d.size   = u64{ capacity } * 64;
            d.stride = 64;      // FurDrawn
            d.usage  = BufferUsage::ShaderResource | BufferUsage::UnorderedAccess;
            d.name   = "Fur.Drawn";
            vs.drawn    = m_device.createBuffer(d);
            vs.capacity = capacity;
        }
        f.drawnSrv = m_device.get(vs.drawn).srv;
        for (usize i = 0; i < sims.size(); ++i)
            if (sims[i].guides > 0)
            {
                f.items[i].job     = m_device.uploadFrameStructured(&sims[i], 1);
                states[i]->stepped = m_frame;
                states[i]->origin  = renderOrigin;
                if (primary) m_stats.guides += sims[i].guides;
            }
        f.active  = true;
        if (primary)
        {
            m_stats.active  = true;
            m_stats.furs    = static_cast<u32>(views.size());
            m_stats.strands = f.strands;
        }
        return f;
    }

    void FurSystem::Outputs::read(RGBuilder& b) const
    {
        if (count == 0) return;
        b.read(drawn);
        for (u32 i = 0; i < count; ++i) b.read(volumes[i]);
    }

    FurSystem::Outputs FurSystem::addPasses(RenderGraph& graph, const WorldViewCB& cb, const Frame& f, RGBuffer vertices, RGBuffer indices, RGTexture vis, RGTexture depth, RGTexture hzb,
                                            u32 width, u32 height, bool primary)
    {
        ViewState& vs = m_views.at(f.viewport);
        Outputs out{};
        out.count    = static_cast<u32>(f.items.size());

        // ---- T13.4: the guides move ----
        struct SimData { std::array<RGBuffer, kMaxFurs> guides, sways; };
        std::array<RGBuffer, kMaxFurs> guidesIn{}, swaysIn{}, sways{};
        bool anySim = false;
        for (u32 i = 0; i < out.count; ++i)
            if (f.items[i].job != kInvalidIndex)
            {
                guidesIn[i] = graph.importBuffer(f.items[i].guides);
                swaysIn[i]  = graph.importBuffer(f.items[i].sway);
                anySim      = true;
            }
        if (anySim)
        {
            const SimData& sd = graph.addPass<SimData>("Fur Simulation", RGQueue::Graphics,
                [&](RGBuilder& b, SimData& d) { b.computePass();
                    b.read(vertices);
                    b.read(indices);
                    for (u32 i = 0; i < out.count; ++i)
                        if (guidesIn[i].isValid())
                        {
                            d.guides[i] = b.write(guidesIn[i], RGAccess::UnorderedAccess);
                            d.sways[i]  = b.write(swaysIn[i], RGAccess::UnorderedAccess);
                        }
                },
                [this, cb, items = f.items](const SimData& d, RGContext& ctx) {
                    CommandList& cmd = ctx.cmd;
                    cmd.setPipeline(m_sim);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    for (u32 i = 0; i < items.size(); ++i)
                    {
                        if (items[i].job == kInvalidIndex) continue;
                        const u32 a[3] = { items[i].job, ctx.uav(d.guides[i]), ctx.uav(d.sways[i]) };
                        cmd.setPushConstants(a, 3);
                        cmd.dispatch((items[i].guideCount + 63) / 64);
                    }
                });
            sways = sd.sways;
        }
        const auto readSways = [&sways](RGBuilder& b) { for (const RGBuffer s : sways) if (s.isValid()) b.read(s); };

        // ---- density, for the shadow of the fur on itself ----
        struct VolumeData { std::array<RGTexture, kMaxFurs> volumes; RGBuffer sums; };
        std::array<RGTexture, kMaxFurs> volumesIn{};
        for (u32 i = 0; i < out.count; ++i) volumesIn[i] = graph.importTexture(f.items[i].volume);
        const VolumeData& vd = graph.addPass<VolumeData>("Fur Density", RGQueue::Graphics,
            [&](RGBuilder& b, VolumeData& d) { b.computePass();
                b.read(vertices);
                b.read(indices);
                readSways(b);
                d.sums = b.write(b.createBuffer("Fur.Sums", { kSumBytes, 0 }), RGAccess::UnorderedAccess);
                for (u32 i = 0; i < out.count; ++i) d.volumes[i] = b.write(volumesIn[i], RGAccess::UnorderedAccess);
            },
            [this, cb, items = f.items](const VolumeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                for (u32 i = 0; i < items.size(); ++i)
                {
                    ID3D12Resource* sums = ctx.buffer(d.sums).resource.Get();
                    const u32 args[3] = { i, ctx.uav(d.sums), ctx.uav(d.volumes[i]) };
                    if (i > 0) cmd.uavBarrier(sums);
                    cmd.setPipeline(m_zero);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 z[3] = { ctx.uav(d.sums), kVolume * kVolume * 4, kVolume };
                    cmd.setPushConstants(z, 3);
                    cmd.dispatch(kVolume * kVolume / 4 / 64, kVolume);
                    cmd.uavBarrier(sums);
                    cmd.setPipeline(m_density);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setPushConstants(args, 3);
                    cmd.dispatch((items[i].strands / world::kFurChunk * kSplatRanks + 63) / 64);
                    cmd.uavBarrier(sums);
                    cmd.setPipeline(m_volume);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setPushConstants(args, 3);
                    cmd.dispatch(kVolume / 8, kVolume / 8, kVolume / 8);
                }
            });
        out.volumes = vd.volumes;

        // ---- which strands ----
        struct CullData { RGTexture hzb; RGBuffer list, args; };
        const CullData& c = graph.addPass<CullData>("Fur Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) { b.computePass();
                b.read(vertices);
                b.read(indices);
                if (hzb.isValid()) d.hzb = b.read(hzb);
                d.list = b.write(b.createBuffer("Fur.List", { u64{ vs.capacity } * 4, 4 }), RGAccess::UnorderedAccess);
                d.args = b.write(b.createBuffer("Fur.Args", { 16, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, items = f.items, capacity = vs.capacity](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                ID3D12Resource* args = ctx.buffer(d.args).resource.Get();
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                u32 a[3] = { ctx.uav(d.args), 0, capacity };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
                cmd.uavBarrier(args);
                cmd.setPipeline(m_cull);
                if (!cmd.hasValidPipeline()) return;
                for (u32 i = 0; i < items.size(); ++i)
                {
                    const u32 p[6] = { i, ctx.uav(d.list), ctx.uav(d.args), capacity, d.hzb.isValid() ? ctx.srv(d.hzb) : kInvalidIndex, d.hzb.isValid() ? ctx.texture(d.hzb).desc.mipLevels : 1u };
                    cmd.setPushConstants(p, 6);
                    cmd.dispatch(items[i].strands / world::kFurChunk);
                }
                cmd.uavBarrier(args);
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                a[1] = 1;
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
            });

        // ---- lines, then into the visibility buffer ----
        const RGBuffer vis64In = graph.importBuffer(vs.vis64);
        const RGBuffer drawnIn = graph.importBuffer(vs.drawn);
        struct RasterData { RGBuffer vis64, list, args, drawn; RGTexture depth; };
        const RasterData& r = graph.addPass<RasterData>("Fur Raster", RGQueue::Graphics,
            [&](RGBuilder& b, RasterData& d) { b.computePass();
                b.read(vertices);
                b.read(indices);
                readSways(b);
                d.list  = b.read(c.list);
                d.args  = b.read(c.args, RGAccess::IndirectArgs);
                b.read(c.args);     // the shader reads the count too: without this the buffer has no SRV
                d.depth = b.read(depth);
                d.vis64 = b.write(vis64In, RGAccess::UnorderedAccess);
                d.drawn = b.write(drawnIn, RGAccess::UnorderedAccess);
            },
            [this, cb, width, height, fresh = vs.fresh](const RasterData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                if (fresh)
                {
                    cmd.setPipeline(m_zero);
                    if (!cmd.hasValidPipeline()) return;
                    cmd.setViewConstants(cb);
                    const u32 rowBytes = 64 * 1024, rows = static_cast<u32>((ctx.buffer(d.vis64).desc.size + rowBytes - 1) / rowBytes);
                    const u32 z[3] = { ctx.uav(d.vis64), rowBytes, rows };
                    cmd.setPushConstants(z, 3);
                    cmd.dispatch(rowBytes / 16 / 64, rows);
                    cmd.uavBarrier(ctx.buffer(d.vis64).resource.Get());
                }
                cmd.setPipeline(m_raster);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[7] = { ctx.srv(d.list), ctx.srv(d.args), ctx.uav(d.vis64), ctx.srv(d.depth), width, height, ctx.uav(d.drawn) };
                cmd.setPushConstants(a, 7);
                cmd.executeIndirect(ctx.device().dispatchIndirectSignature(), 1, ctx.buffer(d.args), 0, nullptr, 0);
            });
        vs.fresh = false;
        out.drawn = r.drawn;
        struct MergeData { RGTexture vis, depth; RGBuffer vis64; };
        const MergeData& m = graph.addPass<MergeData>("Fur Merge", RGQueue::Graphics,
            [&](RGBuilder& b, MergeData& d) {
                d.vis   = b.write(vis, RGAccess::RenderTarget);
                d.depth = b.write(depth, RGAccess::DepthWrite);
                d.vis64 = b.write(r.vis64, RGAccess::UnorderedAccess);
            },
            [this, cb, width, height, rect = f.rect](const MergeData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.native()->RSSetScissorRects(1, &rect);
                cmd.setPipeline(m_merge);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.uav(d.vis64), width };
                cmd.setPushConstants(a, 2);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd.draw(3);
            });
        out.vis   = m.vis;
        out.depth = m.depth;
        if (primary)
        {
            const u32 slot = m_device.frameSlot();
            if (!m_readback[slot].isValid())
            {
                BufferDesc bd{};
                bd.size   = 64;
                bd.usage  = BufferUsage::None;
                bd.memory = MemoryType::Readback;
                bd.name   = "Fur.StatsReadback";
                m_readback[slot] = m_device.createBuffer(bd);
            }
            struct ReadData { RGBuffer src, dst; };
            const RGBuffer dst = graph.importBuffer(m_readback[slot]);
            graph.addPass<ReadData>("Fur Readback", RGQueue::Graphics,
                [&](RGBuilder& b, ReadData& d) {
                    d.src = b.read(c.args, RGAccess::CopySource);
                    d.dst = b.write(dst, RGAccess::CopyDest);
                    b.sideEffect();
                },
                [](const ReadData& d, RGContext& ctx) {
                    ctx.cmd.flushBarriers();
                    ctx.cmd.native()->CopyBufferRegion(ctx.buffer(d.dst).resource.Get(), 0, ctx.buffer(d.src).resource.Get(), 12, 4);
                });
            m_pending[slot] = true;
        }
        return out;
    }
}

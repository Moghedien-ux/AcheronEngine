#include "ImpostorSystem.h"
#include <Acheron/Content/ImpostorAsset.h>
#include <Acheron/Core/Logger.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/World/Components.h>
#include <algorithm>
#include <chrono>
#include <cmath>

namespace acheron::render::detail
{
    using namespace gfx;
    using world::FoliageComponent;
    using world::MeshRendererComponent;

    void packRotation(const Quat& q, u32 out[2])
    {
        const auto s = [](f32 v) { return static_cast<u32>(static_cast<u16>(static_cast<i16>(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f)))); };
        out[0] = s(q.x) | (s(q.y) << 16);
        out[1] = s(q.z) | (s(q.w) << 16);
    }

    namespace
    {
        constexpr u32 kBuckets        = 8;        // == kImpostorBuckets (Impostor.hlsl)
        constexpr u32 kChunk          = 64;       // records per culling group
        constexpr u32 kShadowPairs    = 1u << 18; // (record, page) pairs per frame
        constexpr u32 kDrawArgsStride = 20;       // draw id + D3D12_DRAW_ARGUMENTS
        constexpr u32 kSupersample    = 4;        // bake samples per texel and axis
        constexpr u32 kSettleFrames   = 30;       // an edited material is baked again after this many unchanged frames
        constexpr u32 kGroupCastShadows = 1u, kGroupOnly = 2u;

        // Rotation of a matrix whose rows are the scaled axes (row vectors). `scale` = the largest axis.
        bool decompose(const Mat4& w, Quat& rotation, f32& scale)
        {
            const auto& M = w.m;
            Vec3 x{ M._11, M._12, M._13 }, y{ M._21, M._22, M._23 }, z{ M._31, M._32, M._33 };
            const f32 sx = x.length(), sy = y.length(), sz = z.length();
            scale = (std::max)({ sx, sy, sz });
            if (scale <= 1e-8f || (std::min)({ sx, sy, sz }) < scale * 0.97f || Vec3::dot(Vec3::cross(x, y), z) < 0.0f) return false;
            Mat4 r = Mat4::identity();
            r.m._11 = x.x / sx; r.m._12 = x.y / sx; r.m._13 = x.z / sx;
            r.m._21 = y.x / sy; r.m._22 = y.y / sy; r.m._23 = y.z / sy;
            r.m._31 = z.x / sz; r.m._32 = z.y / sz; r.m._33 = z.z / sz;
            rotation = Quat(DirectX::XMQuaternionRotationMatrix(r.toXM())).normalized();
            return true;
        }

        u32 spread(u32 v)  // 16 bits -> every other bit
        {
            v = (v | (v << 8)) & 0x00FF00FFu;
            v = (v | (v << 4)) & 0x0F0F0F0Fu;
            v = (v | (v << 2)) & 0x33333333u;
            return (v | (v << 1)) & 0x55555555u;
        }

        u64 materialOf(content::AssetDatabase& assets, u64 id) { return assets.material(id) ? id : assets.defaultMaterial; }
    }

    u32 packImpostorDetail(f32 detail)
    {
        const f32 q = std::round(std::log2(std::clamp(detail, 0.05f, 20.0f)) * 16.0f) + 128.0f;
        return kInstanceImpostor | (static_cast<u32>(q) << 24);
    }
    f32 impostorDetail(u32 flagBits) { return std::exp2((static_cast<f32>(flagBits >> 24) - 128.0f) / 16.0f); }

    ImpostorSystem::ImpostorSystem(GfxDevice& device, content::AssetDatabase& assets) : m_device(device), m_assets(assets)
    {
        PipelineCache& pc = device.pipelines();
        m_args       = pc.createCompute({ "Impostor.Args", { "World/Impostor.hlsl", "ImpostorArgsCS", "cs_6_6" } });
        m_cull       = pc.createCompute({ "Impostor.Cull", { "World/Impostor.hlsl", "ImpostorCullCS", "cs_6_6" } });
        m_shadowCull = pc.createCompute({ "Impostor.ShadowCull", { "World/Impostor.hlsl", "ImpostorShadowCullCS", "cs_6_6" } });
        m_bakeDown   = pc.createCompute({ "Impostor.BakeDownsample", { "World/ImpostorBake.hlsl", "ImpostorDownsampleCS", "cs_6_6" } });

        GraphicsPipelineDesc d{};
        d.name                   = "Impostor.Draw";
        d.vs                     = { "World/Impostor.hlsl", "ImpostorVS", "vs_6_6" };
        d.ps                     = { "World/Impostor.hlsl", "ImpostorPS", "ps_6_6" };
        d.cullMode               = D3D12_CULL_MODE_NONE;
        d.renderTargetCount      = 1;
        d.renderTargetFormats[0] = DXGI_FORMAT_R32G32_UINT;
        d.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_draw = pc.createGraphics(d);
        d.name                   = "Impostor.DrawCards";
        d.vs                     = { "World/Impostor.hlsl", "ImpostorCardVS", "vs_6_6" };
        d.ps                     = { "World/Impostor.hlsl", "ImpostorCardPS", "ps_6_6" };
        m_drawCards = pc.createGraphics(d);

        GraphicsPipelineDesc s{};
        s.name        = "Impostor.Shadow";
        s.vs          = { "World/Impostor.hlsl", "ImpostorShadowVS", "vs_6_6" };
        s.ps          = { "World/Impostor.hlsl", "ImpostorShadowPS", "ps_6_6" };
        s.cullMode    = D3D12_CULL_MODE_NONE;
        s.depthClip   = false;
        s.depthFormat = DXGI_FORMAT_D32_FLOAT;
        m_shadowDraw = pc.createGraphics(s);

        GraphicsPipelineDesc b{};
        b.name                   = "Impostor.Bake";
        b.vs                     = { "World/ImpostorBake.hlsl", "ImpostorBakeVS", "vs_6_6" };
        b.ps                     = { "World/ImpostorBake.hlsl", "ImpostorBakePS", "ps_6_6" };
        b.cullMode               = D3D12_CULL_MODE_NONE;  // T16.7: the pixel shader drops the backs of materials that have none
        b.renderTargetCount      = 3;
        b.renderTargetFormats[0] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        b.renderTargetFormats[1] = DXGI_FORMAT_R16G16B16A16_FLOAT;
        b.renderTargetFormats[2] = DXGI_FORMAT_R8_UNORM;
        b.depthFormat            = DXGI_FORMAT_D32_FLOAT;
        m_bakeDraw = pc.createGraphics(b);
    }

    ImpostorSystem::~ImpostorSystem()
    {
        for (BufferHandle h : { m_records, m_chunks }) if (h.isValid()) m_device.destroy(h);
        for (PipelineHandle h : { m_args, m_cull, m_draw, m_drawCards, m_shadowCull, m_shadowDraw, m_bakeDraw, m_bakeDown }) m_device.pipelines().destroy(h);
    }

    bool ImpostorSystem::ready() const
    {
        for (PipelineHandle h : { m_args, m_cull, m_draw, m_drawCards, m_shadowCull, m_shadowDraw })
            if (!h.isValid() || m_device.pipelines().get(h) == nullptr) return false;
        return true;
    }

    // =================================================================================
    // Assets
    // =================================================================================
    void ImpostorSystem::updateAssets(world::Scene& scene, const content::AssetDatabase::GpuTables& tables, bool bakeAllowed)
    {
        m_stats.waiting = 0;
        bool baked = false;
        for (const Wanted& w : content::wantedImpostors(scene, m_assets))
        {
            const u64 key = content::impostorKey(w.mesh->id, w.material->id);
            const content::ImpostorAsset* have = m_assets.impostor(w.mesh->id, w.material->id);
            if (!bakeAllowed) { if (!have) ++m_stats.waiting; continue; }
            const content::MaterialAsset& m = *w.material;
            const f32 f[] = { m.baseColor.x, m.baseColor.y, m.baseColor.z, m.metallic, m.roughness, m.normalStrength, m.uvScale };
            const u64 ids[] = { m.baseColorTexture.id, m.normalTexture.id, m.metallicRoughnessTexture.id, m.materialGraph.id, w.mesh->revision, w.fullSphere ? 1ull : 0ull, w.pictures };
            u64 signature = content::hashBytes(ids, sizeof(ids), content::hashBytes(f, sizeof(f), 0x51ull));
            for (const content::ImpostorPart& p : w.more)
            {
                const content::MaterialAsset& o = *p.material;
                const u64 more[] = { p.mesh->id, p.mesh->revision, o.id, o.baseColorTexture.id, o.normalTexture.id, o.metallicRoughnessTexture.id };
                const f32 look[] = { o.baseColor.x, o.baseColor.y, o.baseColor.z, o.metallic, o.roughness, o.normalStrength, o.uvScale };
                signature = content::hashBytes(more, sizeof(more), content::hashBytes(look, sizeof(look), signature));
            }
            Source& s = m_sources[key];
            if (s.signature != signature)
            {
                s = { .signature = signature, .pinned = s.pinned };
                if (!have) s.stableFrames = kSettleFrames;  // nothing to show meanwhile: no need to wait for the edit to settle
            }
            if (s.failed) continue;
            if (s.sourceHash != 0 && have && have->header.sourceHash == s.sourceHash) continue;
            ++m_stats.waiting;
            if (baked || ++s.stableFrames < kSettleFrames) continue;
            if (s.sourceHash == 0)
            {
                s.sourceHash = content::impostorSourceHash(w);
                if (have && have->header.sourceHash == s.sourceHash) continue;
                std::vector<u8> bytes;
                const auto file = content::impostorCachePath(w.mesh->id, m.id, s.sourceHash);
                if (content::readWholeFile(file, bytes) && m_assets.addImpostor(bytes.data(), bytes.size(), file.string()))
                {
                    ++m_stats.loaded;
                    continue;
                }
            }
            if (m.materialGraph.isValid())
            {
                ACH_LOG_WARN("Impostor", "'{}' uses a material graph, which cannot be baked: it keeps its mesh at every distance.", w.mesh->name);
                s.failed = true;
                continue;
            }
            if (!m_bakeDraw.isValid() || !m_device.pipelines().get(m_bakeDraw) || !m_device.pipelines().get(m_bakeDown)) continue;
            s.pinned = true;
            bool texturesHere = texturesReady(m, true);  // else their fine mips are on the way
            for (const content::ImpostorPart& p : w.more) texturesHere &= texturesReady(*p.material, true);
            if (!texturesHere) continue;

            const auto t0 = std::chrono::steady_clock::now();
            const std::vector<u8> bytes = bake(w, s.sourceHash, tables);
            const auto file = content::impostorCachePath(w.mesh->id, m.id, s.sourceHash);
            const bool written = !bytes.empty() && content::writeFileAtomic(file, bytes);
            s.failed = bytes.empty() || !m_assets.addImpostor(bytes.data(), bytes.size(), written ? file.string() : std::string());
            m_stats.lastBakeMs = std::chrono::duration<f32, std::milli>(std::chrono::steady_clock::now() - t0).count();
            baked = true;
            if (!s.failed) ++m_stats.baked;
            if (!s.failed) ACH_LOG_INFO("Impostor", "Baked '{}' / '{}': {} views, {:.1f} MiB, {:.0f} ms.", w.mesh->name, m.name, content::kImpostorFrames * content::kImpostorFrames, static_cast<f32>(bytes.size()) / 1048576.0f, m_stats.lastBakeMs);
            else ACH_LOG_WARN("Impostor", "Baking '{}' failed.", w.mesh->name);
            const auto unpin = [&](const content::MaterialAsset& o) {
                for (const content::AssetRef& r : { o.baseColorTexture, o.normalTexture, o.metallicRoughnessTexture })
                    if (const auto* t = r.isValid() ? m_assets.texture(r.id) : nullptr; t && t->streamSlot != kInvalidIndex) m_assets.streamer().pinMip(t->streamSlot, content::kCookedMaxMips);
            };
            unpin(m);
            for (const content::ImpostorPart& p : w.more) unpin(*p.material);
            s.pinned = false;
        }
    }

    // A view covers 512 samples, so 1024 texels per texture are plenty.
    bool ImpostorSystem::texturesReady(const content::MaterialAsset& m, bool pin) const
    {
        bool ready = true;
        for (const content::AssetRef& r : { m.baseColorTexture, m.normalTexture, m.metallicRoughnessTexture })
        {
            const auto* t = r.isValid() ? m_assets.texture(r.id) : nullptr;
            if (!t || t->streamSlot == kInvalidIndex) continue;
            u32 mip = 0;
            while (((std::max)(t->width, t->height) >> mip) > 1024) ++mip;
            if (pin) m_assets.streamer().pinMip(t->streamSlot, mip);
            const i32 resident = m_assets.streamer().residentMip(t->streamSlot);
            ready = ready && resident >= 0 && resident <= static_cast<i32>(mip);
        }
        return ready;
    }

    std::vector<u8> ImpostorSystem::bake(const Wanted& w, u64 sourceHash, const content::AssetDatabase::GpuTables& tables)
    {
        content::ImpostorHeader h{};
        h.meshId     = w.mesh->id;
        h.materialId = w.material->id;
        h.sourceHash = sourceHash;
        h.flags      = w.fullSphere ? content::kImpostorFullSphere : 0u;
        h.sphere     = w.mesh->sphere;
        h.boxMin     = w.mesh->bounds.min;
        h.boxMax     = w.mesh->bounds.max;
        for (const content::ImpostorPart& p : w.more)
        {
            h.sphere = content::sphereAround(h.sphere, p.mesh->sphere);
            h.boxMin = Vec3((std::min)(h.boxMin.x, p.mesh->bounds.min.x), (std::min)(h.boxMin.y, p.mesh->bounds.min.y), (std::min)(h.boxMin.z, p.mesh->bounds.min.z));
            h.boxMax = Vec3((std::max)(h.boxMax.x, p.mesh->bounds.max.x), (std::max)(h.boxMax.y, p.mesh->bounds.max.y), (std::max)(h.boxMax.z, p.mesh->bounds.max.z));
        }
        if (h.sphere.w <= 0.0f) return {};
        const u32 atlas = h.frames * h.tile, view = h.tile * kSupersample, rowW = atlas * kSupersample;

        const auto texture = [&](u32 width, u32 height, DXGI_FORMAT format, TextureUsage usage, const char* name) {
            TextureDesc td{};
            td.width  = width;
            td.height = height;
            td.format = format;
            td.usage  = usage;
            td.name   = name;
            return m_device.createTexture(td);
        };
        constexpr auto kRt = TextureUsage::RenderTarget | TextureUsage::ShaderResource;
        constexpr auto kUav = TextureUsage::UnorderedAccess | TextureUsage::ShaderResource;
        const gfx::TextureHandle rt[3] = { texture(rowW, view, DXGI_FORMAT_R16G16B16A16_FLOAT, kRt, "ImpostorBake.Color"), texture(rowW, view, DXGI_FORMAT_R16G16B16A16_FLOAT, kRt, "ImpostorBake.Surface"),
                                      texture(rowW, view, DXGI_FORMAT_R8_UNORM, kRt, "ImpostorBake.Metallic") };
        const gfx::TextureHandle depth = texture(rowW, view, DXGI_FORMAT_D32_FLOAT, TextureUsage::DepthStencil, "ImpostorBake.Depth");
        const gfx::TextureHandle out[3] = { texture(atlas, atlas, DXGI_FORMAT_R32G32B32A32_FLOAT, kUav, "ImpostorBake.AtlasColor"), texture(atlas, atlas, DXGI_FORMAT_R32G32B32A32_FLOAT, kUav, "ImpostorBake.AtlasSurface"),
                                       texture(atlas, atlas, DXGI_FORMAT_R32G32_FLOAT, kUav, "ImpostorBake.AtlasExtra") };
        static constexpr u32 kTexel[3] = { 16, 16, 8 };
        BufferHandle readback[3];
        u32 pitch[3];
        for (u32 i = 0; i < 3; ++i)
        {
            pitch[i] = (atlas * kTexel[i] + 255u) & ~255u;
            BufferDesc bd{};
            bd.size   = u64{ pitch[i] } * atlas;
            bd.usage  = BufferUsage::None;
            bd.memory = MemoryType::Readback;
            bd.name   = "ImpostorBake.Readback";
            readback[i] = m_device.createBuffer(bd);
        }

        WorldViewCB cb{};
        cb.meshSrv            = tables.meshTableSrv;
        cb.materialSrv        = tables.materialTableSrv;
        cb.vertexSrv          = m_device.get(m_assets.vertexBuffer()).srv;
        cb.streamResidencySrv = tables.streamResidencySrv;
        cb.streamTileSrv      = tables.streamTileSrv;
        cb.streamFeedbackUav  = kInvalidIndex;
        struct { Vec4 sphere; u32 mesh, material, frames, flags; } bc{ h.sphere, w.mesh->tableIndex, w.material->tableIndex, h.frames, h.flags };

        m_device.syncUploads();  // the geometry may have been added this frame
        CommandQueue& queue = m_device.graphicsQueue();
        CommandList& cmd = *queue.acquireList();
        cmd.beginEvent("Impostor Bake");
        Buffer& indices = m_device.get(m_assets.indexBuffer());
        for (u32 fy = 0; fy < h.frames; ++fy)
        {
            D3D12_CPU_DESCRIPTOR_HANDLE rtv[3];
            for (u32 i = 0; i < 3; ++i)
            {
                cmd.transition(rt[i], D3D12_RESOURCE_STATE_RENDER_TARGET);
                rtv[i] = m_device.get(rt[i]).rtvs[0];
            }
            cmd.transition(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            const D3D12_CPU_DESCRIPTOR_HANDLE dsv = m_device.get(depth).dsv;
            const f32 zero[4]{};
            for (const auto& r : rtv) cmd.clearRenderTarget(r, zero);
            cmd.clearDepthStencil(dsv, 0.0f);
            cmd.setRenderTargets(rtv, &dsv);
            cmd.setViewportAndScissor(rowW, view);
            cmd.setPipeline(m_bakeDraw);
            cmd.setViewConstants(cb);
            cmd.setIndexBuffer(indices);
            cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            for (u32 fx = 0; fx < h.frames; ++fx)
            {
                const D3D12_VIEWPORT vp{ static_cast<f32>(fx * view), 0.0f, static_cast<f32>(view), static_cast<f32>(view), 0.0f, 1.0f };
                const D3D12_RECT sc{ static_cast<LONG>(fx * view), 0, static_cast<LONG>((fx + 1) * view), static_cast<LONG>(view) };
                cmd.native()->RSSetViewports(1, &vp);
                cmd.native()->RSSetScissorRects(1, &sc);
                const u32 a[2] = { fx, fy };
                cmd.setPushConstants(a, 2);
                bc.mesh     = w.mesh->tableIndex;
                bc.material = w.material->tableIndex;
                cmd.setPassConstants(bc);
                cmd.drawIndexed(w.mesh->indexCount, 1, w.mesh->firstIndex);
                for (const content::ImpostorPart& p : w.more)
                {
                    bc.mesh     = p.mesh->tableIndex;
                    bc.material = p.material->tableIndex;
                    cmd.setPassConstants(bc);
                    cmd.drawIndexed(p.mesh->indexCount, 1, p.mesh->firstIndex);
                }
            }
            for (u32 i = 0; i < 3; ++i)
            {
                cmd.transition(rt[i], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                cmd.transition(out[i], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            cmd.setPipeline(m_bakeDown);
            cmd.setViewConstants(cb);
            const u32 a[10] = { m_device.get(rt[0]).srv, m_device.get(rt[1]).srv, m_device.get(rt[2]).srv, m_device.get(out[0]).uav(), m_device.get(out[1]).uav(), m_device.get(out[2]).uav(),
                                kSupersample, fy * h.tile, atlas, h.tile };
            cmd.setPushConstants(a, 10);
            cmd.dispatch((atlas + 7) / 8, (h.tile + 7) / 8);
        }
        for (u32 i = 0; i < 3; ++i)
        {
            cmd.transition(out[i], D3D12_RESOURCE_STATE_COPY_SOURCE);
            cmd.flushBarriers();
            D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
            dst.pResource = m_device.get(readback[i]).resource.Get();
            dst.Type      = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            dst.PlacedFootprint.Footprint = { m_device.get(out[i]).desc.format, atlas, atlas, 1, pitch[i] };
            src.pResource = m_device.get(out[i]).resource.Get();
            src.Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            cmd.native()->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        }
        cmd.endEvent();
        queue.cpuWait(queue.submit(&cmd).value);

        content::ImpostorBakeImage img;
        const usize n = static_cast<usize>(atlas) * atlas;
        img.color.resize(n);
        img.surface.resize(n);
        img.coverage.resize(n);
        f64 metal = 0.0, weight = 0.0;
        for (u32 y = 0; y < atlas; ++y)
        {
            const usize row = static_cast<usize>(y) * atlas;
            std::memcpy(&img.color[row], m_device.get(readback[0]).mapped + static_cast<usize>(y) * pitch[0], static_cast<usize>(atlas) * 16);
            std::memcpy(&img.surface[row], m_device.get(readback[1]).mapped + static_cast<usize>(y) * pitch[1], static_cast<usize>(atlas) * 16);
            const f32* extra = reinterpret_cast<const f32*>(m_device.get(readback[2]).mapped + static_cast<usize>(y) * pitch[2]);
            for (u32 x = 0; x < atlas; ++x)
            {
                img.coverage[row + x] = extra[x * 2];
                metal  += static_cast<f64>(extra[x * 2]) * extra[x * 2 + 1];
                weight += extra[x * 2];
            }
        }
        for (gfx::TextureHandle t : { rt[0], rt[1], rt[2], depth, out[0], out[1], out[2] }) m_device.destroy(t);
        for (BufferHandle b : readback) m_device.destroy(b);
        if (weight <= 0.0) return {};
        h.metallic = static_cast<f32>(metal / weight);
        return content::cookImpostor(h, img, m_device.jobSystem());
    }

    // =================================================================================
    // Foliage records
    // =================================================================================
    FoliageSet* ImpostorSystem::foliage(u64 entityKey)
    {
        const auto it = m_foliage.find(entityKey);
        return it != m_foliage.end() ? &it->second : nullptr;
    }

    void ImpostorSystem::updateFoliage(world::Scene& scene)
    {
        struct Item { u64 entity; const FoliageComponent* fc; const content::MeshAsset* mesh; };
        std::vector<Item> items;
        u64 key = 0x7AB1Eull;
        auto& reg = scene.registry();
        reg.each<FoliageComponent>([&](ecs::EntityId e, FoliageComponent& fc) {
            if (!fc.impostor || fc.instanceWorlds.empty()) return;
            const content::MeshAsset* mesh = m_assets.mesh(fc.mesh.id);
            if (!mesh || !m_assets.impostor(fc.mesh.id, materialOf(m_assets, fc.material.id))) return;
            items.push_back({ e.pack(), &fc, mesh });
            const u64 k[] = { e.pack(), fc.generatedHash, fc.revision, fc.instanceWorlds.size(), fc.mesh.id, mesh->revision };
            key = content::hashBytes(k, sizeof(k), key);
        });
        if (key == m_foliageKey) return;
        m_foliageKey = key;
        m_foliage.clear();
        m_foliageOrder.clear();
        std::vector<GpuImpostorRecord> records;
        std::vector<GpuImpostorChunk> chunks;
        for (const Item& it : items)
        {
            const u32 count = static_cast<u32>(it.fc->instanceWorlds.size());
            FoliageSet set{};
            set.key       = gfx::hashCombine(key, it.entity);
            set.group     = kBiomeGroups + static_cast<u32>(m_foliageOrder.size());
            set.spheres.resize(count);
            std::vector<GpuImpostorRecord> rec(count);
            Vec3 lo(1e30f), hi(-1e30f);
            for (u32 i = 0; i < count; ++i)
            {
                const Mat4& w = it.fc->instanceWorlds[i];
                Quat q = Quat::identity();
                f32 scale = 1.0f;
                (void)decompose(w, q, scale);
                const Vec3 c = w.transformPoint(it.mesh->sphere.xyz());
                set.spheres[i] = Vec4(c, it.mesh->sphere.w * scale);
                rec[i].center = c;
                rec[i].radius = set.spheres[i].w;
                packRotation(q, rec[i].rotation);
                rec[i].group = set.group;
                rec[i].pad   = 0;
                lo = Vec3((std::min)(lo.x, c.x), 0.0f, (std::min)(lo.z, c.z));
                hi = Vec3((std::max)(hi.x, c.x), 0.0f, (std::max)(hi.z, c.z));
            }
            // Neighbours next to each other (Z order), so a chunk's bounds are small.
            const f32 extent = (std::max)({ hi.x - lo.x, hi.z - lo.z, 1e-3f });
            std::vector<std::pair<u32, u32>> order(count);
            for (u32 i = 0; i < count; ++i)
            {
                const auto cell = [&](f32 v) { return static_cast<u32>(std::clamp(v / extent, 0.0f, 1.0f) * 65535.0f); };
                order[i] = { spread(cell(rec[i].center.x - lo.x)) | (spread(cell(rec[i].center.z - lo.z)) << 1), i };
            }
            std::sort(order.begin(), order.end());
            for (u32 first = 0; first < count; first += kChunk)
            {
                const u32 n = (std::min)(kChunk, count - first);
                Vec3 a(1e30f), b(-1e30f);
                GpuImpostorChunk ch{};
                ch.first     = static_cast<u32>(records.size());
                ch.count     = n;
                ch.group     = set.group;
                ch.minRadius = 1e30f;
                for (u32 i = 0; i < n; ++i)
                {
                    const GpuImpostorRecord& r = rec[order[first + i].second];
                    records.push_back(r);
                    a = Vec3((std::min)(a.x, r.center.x), (std::min)(a.y, r.center.y), (std::min)(a.z, r.center.z));
                    b = Vec3((std::max)(b.x, r.center.x), (std::max)(b.y, r.center.y), (std::max)(b.z, r.center.z));
                    ch.minRadius = (std::min)(ch.minRadius, r.radius);
                }
                ch.center = (a + b) * 0.5f;
                for (u32 i = 0; i < n; ++i)
                {
                    const GpuImpostorRecord& r = records[ch.first + i];
                    ch.radius = (std::max)(ch.radius, (r.center - ch.center).length() + r.radius);
                }
                chunks.push_back(ch);
            }
            m_foliageOrder.push_back(it.entity);
            m_foliage.emplace(it.entity, std::move(set));
        }
        for (BufferHandle* h : { &m_records, &m_chunks })
        {
            if (h->isValid()) m_device.destroy(*h);
            *h = {};
        }
        m_recordCount = static_cast<u32>(records.size());
        m_chunkCount  = static_cast<u32>(chunks.size());
        if (m_recordCount == 0) return;
        const auto structured = [&](u32 count, const void* data, const char* name) {
            BufferDesc bd{};
            bd.size   = u64{ count } * 32;
            bd.stride = 32;
            bd.usage  = BufferUsage::ShaderResource;
            bd.name   = name;
            return m_device.createBuffer(bd, data);
        };
        m_records = structured(m_recordCount, records.data(), "Impostor.Records");
        m_chunks  = structured(m_chunkCount, chunks.data(), "Impostor.Chunks");
    }

    // =================================================================================
    // Per view
    // =================================================================================
    namespace
    {
        u32 infoOf(ImpostorFrame& f, const content::ImpostorAsset& a)
        {
            const auto [it, added] = f.infoIndex.try_emplace(&a, static_cast<u32>(f.infos.size()));
            if (added)
            {
                const content::ImpostorHeader& h = a.header;
                GpuImpostorInfo i{};
                i.center    = h.sphere.xyz();
                i.radius    = h.sphere.w;
                i.boxCenter = (h.boxMin + h.boxMax) * 0.5f - i.center;
                i.boxHalf   = (h.boxMax - h.boxMin) * 0.5f;
                i.frames    = h.frames;
                i.flags     = h.flags;
                i.colorSrv  = a.srv[0];
                i.normalSrv = a.srv[1];
                i.depthSrv  = a.srv[2];
                i.metallic  = h.metallic;
                i.tile      = static_cast<f32>(h.tile);
                i.maxLod    = static_cast<f32>(h.mips - 1);
                f.infos.push_back(i);
            }
            return it->second;
        }
    }

    ImpostorFrame ImpostorSystem::beginView(world::Scene& scene, const DVec3& renderOrigin, f32 focalPx) const
    {
        ImpostorFrame f{};
        f.active    = true;
        f.focalPx   = focalPx;
        f.swapScale = 2.0f * focalPx / static_cast<f32>(content::kImpostorTile);  // at detail 1 a view's texel covers one render pixel there
        f.groups.resize(kBiomeGroups + m_foliageOrder.size());
        scene.registry().each<FoliageComponent>([&](ecs::EntityId e, FoliageComponent& fc) {
            const auto it = m_foliage.find(e.pack());
            if (it == m_foliage.end()) return;
            const u64 materialId = materialOf(m_assets, fc.material.id);
            const content::ImpostorAsset* a = m_assets.impostor(fc.mesh.id, materialId);
            const content::MaterialAsset* mat = m_assets.material(materialId);
            if (!a || !mat) return;
            GpuImpostorGroup& g = f.groups[it->second.group];
            g.origin      = (fc.instanceOrigin - renderOrigin).toFloat();
            g.info        = infoOf(f, *a);
            g.material    = mat->tableIndex;
            g.entityId    = e.index + 1;
            g.flags       = fc.castShadows ? kGroupCastShadows : 0u;
            const content::MeshAsset* treeMesh = m_assets.mesh(fc.mesh.id);
            g.wind        = treeMesh && treeMesh->windHierarchy ? -fc.windStrength : fc.windStrength;  // T11.5
            g.detail      = impostorDetail(packImpostorDetail(fc.impostorDetail));
            g.maxDistance = fc.cullDistance;
        });
        f.staticRecords = m_recordCount;
        f.staticChunks  = m_chunkCount;
        return f;
    }

    bool ImpostorSystem::addObject(ImpostorFrame& f, const content::ImpostorAsset& a, const Mat4& world, const Vec4& sphere, u32 material, u32 entityId, f32 detail, bool only) const
    {
        Quat q;
        f32 scale;
        if (!decompose(world, q, scale)) return false;
        GpuImpostorGroup g{};
        g.info     = infoOf(f, a);
        g.material = material;
        g.entityId = entityId;
        g.flags    = only ? kGroupOnly : 0u;  // entities cast shadows with their mesh
        g.detail   = impostorDetail(packImpostorDetail(detail));
        GpuImpostorRecord r{};
        r.center = sphere.xyz();
        r.radius = sphere.w;
        r.group  = static_cast<u32>(f.groups.size());
        packRotation(q, r.rotation);
        f.dynamicChunks.push_back({ r.center, r.radius, static_cast<u32>(f.dynamicRecords.size()), 1u, r.group, r.radius });
        f.dynamicRecords.push_back(r);
        f.groups.push_back(g);
        return true;
    }

    bool ImpostorSystem::setGroup(ImpostorFrame& f, u32 index, u64 meshId, u64 materialId, u64 shownAs, const Vec3& origin, u32 entityId, f32 wind, f32 detail, f32 maxDistance, bool castShadows) const
    {
        GpuImpostorGroup& g = f.groups[index];
        g = {};
        g.maxDistance = 1e-3f;  // draws nothing
        const u64 material = materialOf(m_assets, materialId);
        const content::ImpostorAsset* a = m_assets.impostor(meshId, material);
        const content::MaterialAsset* mat = m_assets.material(materialOf(m_assets, shownAs));  // T16.8: how light behaves, that of the leaves
        if (!a || !mat) return false;
        g.origin      = origin;
        g.info        = infoOf(f, *a);
        g.material    = mat->tableIndex;
        g.entityId    = entityId;
        g.flags       = castShadows ? kGroupCastShadows : 0u;
        g.wind        = wind;  // T11.5: negative = a tree
        g.detail      = impostorDetail(packImpostorDetail(detail));
        g.maxDistance = maxDistance;
        return true;
    }

    void ImpostorSystem::upload(ImpostorFrame& f) const
    {
        if (f.records() == 0) f.active = false;
        if (!f.active) return;
        const u32 dynamicSrv = m_device.uploadFrameStructured(f.dynamicRecords.data(), static_cast<u32>(f.dynamicRecords.size()));
        f.srv[0] = m_records.isValid() ? m_device.get(m_records).srv : dynamicSrv;
        f.srv[1] = dynamicSrv;
        f.srv[2] = m_device.uploadFrameStructured(f.groups.data(), static_cast<u32>(f.groups.size()));
        f.srv[3] = m_device.uploadFrameStructured(f.infos.data(), static_cast<u32>(f.infos.size()));
        if (!f.biomeTiles.empty()) f.biomeTileSrv = m_device.uploadFrameStructured(f.biomeTiles.data(), static_cast<u32>(f.biomeTiles.size()));
        f.dynamicChunkSrv = m_device.uploadFrameStructured(f.dynamicChunks.data(), static_cast<u32>(f.dynamicChunks.size()));
    }

    ImpostorSystem::DrawOutputs ImpostorSystem::addDrawPasses(RenderGraph& graph, const WorldViewCB& cb, const ImpostorFrame& f, std::span<const u8> cull,
                                                              RGTexture vis, RGTexture depth, RGTexture hzb, RGBuffer stats, u32 width, u32 height)
    {
        struct CullData { RGTexture hzb; RGBuffer list, args, stats; };
        const u32 capacity = f.listCapacity();
        const u32 staticSrv = m_chunks.isValid() ? m_device.get(m_chunks).srv : kInvalidIndex;
        const u32 dynamicChunks = static_cast<u32>(f.dynamicChunks.size());
        const CullData& c = graph.addPass<CullData>("Impostor Culling", RGQueue::Graphics,
            [&](RGBuilder& b, CullData& d) { b.computePass();
                if (hzb.isValid()) d.hzb = b.read(hzb);
                d.list  = b.write(b.createBuffer("Impostor.List", { u64{ capacity } * kBuckets * 2 * 4, 0 }), RGAccess::UnorderedAccess);
                d.args  = b.write(b.createBuffer("Impostor.Args", { u64{ kBuckets * 2 } * kDrawArgsStride, 0 }), RGAccess::UnorderedAccess);
                d.stats = b.write(stats, RGAccess::UnorderedAccess);
            },
            [this, cb, planes = std::vector<u8>(cull.begin(), cull.end()), capacity, staticSrv, staticChunks = f.staticChunks, dynamicSrv = f.dynamicChunkSrv, dynamicChunks,
             cards = f.cards, biomeSrv = f.biomeChunkSrv, biome = f.biomeVisible](const CullData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.args), kBuckets * 2, 6 };
                cmd.setPushConstants(a, 3);
                cmd.dispatch((kBuckets * 2 + 7) / 8);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_cull);
                if (!cmd.hasValidPipeline()) return;
                cmd.setPassConstants(cmd.uploadTransient(planes.data(), planes.size()).gpu);
                const auto run = [&](u32 srv, u32 count, u32 idBits, u32 first = 0) {
                    if (count == 0) return;
                    const u32 p[11] = { srv, count, idBits, ctx.uav(d.list), ctx.uav(d.args), capacity, d.hzb.isValid() ? ctx.srv(d.hzb) : kInvalidIndex,
                                       d.hzb.isValid() ? ctx.texture(d.hzb).desc.mipLevels : 1u, ctx.uav(d.stats), first, cards ? 1u : 0u };
                    cmd.setPushConstants(p, 11);
                    cmd.dispatch((std::min)(count, 1024u), (count + 1023) / 1024);
                };
                run(staticSrv, staticChunks, 0u);
                run(dynamicSrv, dynamicChunks, 0x80000000u);
                for (const auto& [first, count] : biome) run(biomeSrv, count, 0x40000000u, first);  // T11.3
            });

        struct DrawData { RGTexture vis, depth; RGBuffer list, args; };
        const DrawData& r = graph.addPass<DrawData>("Impostors", RGQueue::Graphics,
            [&](RGBuilder& b, DrawData& d) {
                d.vis   = b.write(vis, RGAccess::RenderTarget);
                d.depth = b.write(depth, RGAccess::DepthWrite);
                d.list  = b.read(c.list);
                d.args  = b.read(c.args, RGAccess::IndirectArgs);
            },
            [this, cb, width, height, capacity](const DrawData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.vis);
                const D3D12_CPU_DESCRIPTOR_HANDLE dsv = ctx.dsv(d.depth);
                cmd.setRenderTargets({ &rtv, 1 }, &dsv);
                cmd.setViewportAndScissor(width, height);
                cmd.setPipeline(m_draw);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[2] = { ctx.srv(d.list), capacity };
                cmd.setPushConstants(a, 2);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                cmd.executeIndirect(ctx.device().drawIndirectSignature(), kBuckets, ctx.buffer(d.args), 0, nullptr, 0);
                cmd.setPipeline(m_drawCards);  // T16.8
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                cmd.setPushConstants(a, 2);
                cmd.executeIndirect(ctx.device().drawIndirectSignature(), kBuckets, ctx.buffer(d.args), u64{ kBuckets } * kDrawArgsStride, nullptr, 0);
            });
        return { r.vis, r.depth, c.stats };
    }

    ImpostorSystem::ShadowPass ImpostorSystem::addShadowCullPass(RenderGraph& graph, const WorldViewCB& cb, const ImpostorFrame& f, RGBuffer dirty, RGBuffer& counters,
                                                                 RGBuffer table, u32 maxDirty, bool layer)
    {
        if (f.staticChunks == 0 && f.biomeTiles.empty()) return {};
        struct Data { RGBuffer dirty, counters, pairs, args; };
        const Data& s = graph.addPass<Data>("Impostor Shadow Culling", RGQueue::Graphics,
            [&](RGBuilder& b, Data& d) { b.computePass();
                d.dirty    = b.read(dirty);
                d.counters = b.write(counters, RGAccess::UnorderedAccess);
                b.read(table);
                d.pairs = b.write(b.createBuffer("Impostor.ShadowPairs", { u64{ kShadowPairs } * 8, 0 }), RGAccess::UnorderedAccess);
                d.args  = b.write(b.createBuffer("Impostor.ShadowArgs", { kDrawArgsStride, 0 }), RGAccess::UnorderedAccess);
            },
            [this, cb, chunks = m_chunks.isValid() ? m_device.get(m_chunks).srv : kInvalidIndex, count = f.staticChunks, maxDirty, layer,
             biomeChunks = f.biomeChunkSrv, biomeTiles = f.biomeTileSrv, tiles = static_cast<u32>(f.biomeTiles.size())](const Data& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                cmd.setPipeline(m_args);
                if (!cmd.hasValidPipeline()) return;
                cmd.setViewConstants(cb);
                const u32 a[3] = { ctx.uav(d.args), 1, 6 };
                cmd.setPushConstants(a, 3);
                cmd.dispatch(1);
                cmd.uavBarrier(ctx.buffer(d.args).resource.Get());
                cmd.setPipeline(m_shadowCull);
                if (!cmd.hasValidPipeline()) return;
                const u32 p[11] = { ctx.srv(d.dirty), ctx.uav(d.counters), ctx.uav(d.pairs), ctx.uav(d.args), chunks, count, kShadowPairs, biomeChunks, biomeTiles, tiles, layer ? 1u : 0u };
                cmd.setPushConstants(p, 11);
                cmd.dispatch(maxDirty);
            });
        counters = s.counters;
        return { s.pairs, s.args };
    }

    void ImpostorSystem::drawShadows(RGContext& ctx, const ShadowPass& s, RGBuffer table, u32 half)
    {
        CommandList& cmd = ctx.cmd;
        cmd.setPipeline(m_shadowDraw);
        if (!cmd.hasValidPipeline()) return;
        const u32 a[3] = { ctx.srv(s.pairs), ctx.srv(table), half };
        cmd.setPushConstants(a, 3);
        cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cmd.executeIndirect(ctx.device().drawIndirectSignature(), 1, ctx.buffer(s.args), 0, nullptr, 0);
    }
}

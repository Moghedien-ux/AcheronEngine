#include <Acheron/UI/UiRenderer.h>
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/PipelineCache.h>
#include <Acheron/Gfx/UploadManager.h>
#include <algorithm>
#include <cstring>

namespace acheron::ui
{
    using namespace gfx;

    UiRenderer::UiRenderer(GfxDevice& device, DXGI_FORMAT targetFormat)
        : m_device(device)
    {
        GraphicsPipelineDesc d{};
        d.name                   = "UI";
        d.vs                     = { "UI/UI.hlsl", "UiVS", "vs_6_6" };
        d.ps                     = { "UI/UI.hlsl", "UiPS", "ps_6_6" };
        d.cullMode               = D3D12_CULL_MODE_NONE;
        d.depthTest              = false;
        d.depthWrite             = false;
        d.renderTargetCount      = 1;
        d.renderTargetFormats[0] = targetFormat;
        d.blend[0]               = BlendState::alpha();
        m_pso = device.pipelines().createGraphics(d);
    }

    UiRenderer::~UiRenderer()
    {
        for (const Atlas& a : m_fonts) m_device.destroy(a.texture);
        m_device.pipelines().destroy(m_pso);
    }

    void UiRenderer::uploadFont(Font& font)
    {
        std::erase_if(m_fonts, [&](const Atlas& a) { if (a.srv != font.textureSrv) return false; m_device.destroy(a.texture); return true; });
        TextureDesc td{};
        td.width  = font.atlasWidth;
        td.height = font.atlasHeight;
        td.format = DXGI_FORMAT_R8_UNORM;
        td.usage  = TextureUsage::ShaderResource;
        td.name   = "UI.FontAtlas";
        const auto texture = m_device.createTexture(td);
        SubresourceData sub{ font.atlas.data(), font.atlasWidth, static_cast<u64>(font.atlasWidth) * font.atlasHeight };
        m_device.uploads().uploadTexture(texture, { &sub, 1 });
        font.textureSrv = m_device.get(texture).srv | kFontTexture;
        m_fonts.push_back({ texture, font.textureSrv });
    }

    void UiRenderer::addPass(RenderGraph& graph, RGTexture target, const Context& ui, std::span<const RGTexture> sampled, const f32 clearColor[4])
    {
        // Merge main + overlay into one vertex/index stream (overlay indices rebased).
        const DrawList& a = ui.mainList();
        const DrawList& b = ui.overlayList();
        struct Cmd { Rect clip; u32 first, count; };
        std::vector<DrawVertex> verts;
        std::vector<u32> indices;
        std::vector<Cmd> cmds;
        verts.reserve(a.vertices.size() + b.vertices.size());
        indices.reserve(a.indices.size() + b.indices.size());
        verts.insert(verts.end(), a.vertices.begin(), a.vertices.end());
        indices.insert(indices.end(), a.indices.begin(), a.indices.end());
        for (const auto& c : a.commands) if (c.indexCount) cmds.push_back({ c.clip, c.indexOffset, c.indexCount });
        const u32 vBase = static_cast<u32>(verts.size()), iBase = static_cast<u32>(indices.size());
        verts.insert(verts.end(), b.vertices.begin(), b.vertices.end());
        for (u32 i : b.indices) indices.push_back(i + vBase);
        for (const auto& c : b.commands) if (c.indexCount) cmds.push_back({ c.clip, c.indexOffset + iBase, c.indexCount });

        u32 vertexSrv = kInvalidIndex;
        D3D12_GPU_VIRTUAL_ADDRESS ibAddress = 0;
        u32 ibSize = 0;
        if (!indices.empty())
        {
            vertexSrv = m_device.uploadFrameStructured(verts.data(), static_cast<u32>(verts.size()));
            const TransientAllocation ib = m_device.allocateFrameMemory(indices.size() * sizeof(u32), 256);
            std::memcpy(ib.cpu, indices.data(), indices.size() * sizeof(u32));
            ibAddress = ib.gpu;
            ibSize    = static_cast<u32>(indices.size() * sizeof(u32));
        }

        std::array<f32, 4> clear{};
        const bool clears = clearColor != nullptr;
        if (clears) std::copy_n(clearColor, 4, clear.begin());
        struct UiData { RGTexture target; };
        graph.addPass<UiData>("UI", RGQueue::Graphics,
            [&](RGBuilder& bld, UiData& d) {
                d.target = bld.write(target, RGAccess::RenderTarget);
                for (const RGTexture& t : sampled) bld.read(t);
            },
            [this, cmds = std::move(cmds), vertexSrv, ibAddress, ibSize, clear, clears](const UiData& d, RGContext& ctx) {
                CommandList& cmd = ctx.cmd;
                const D3D12_CPU_DESCRIPTOR_HANDLE rtv = ctx.rtv(d.target);
                if (clears) cmd.clearRenderTarget(rtv, clear.data());
                if (cmds.empty()) return;
                cmd.setRenderTargets({ &rtv, 1 }, nullptr);
                const Extent2u e = ctx.extent(d.target);
                cmd.setViewportAndScissor(e.width, e.height);
                cmd.setPipeline(m_pso);
                if (!cmd.hasValidPipeline()) return;
                const f32 iw = 1.0f / e.width, ih = 1.0f / e.height;
                u32 args[4] = { vertexSrv, 0, 0, playerDisplay };
                std::memcpy(&args[1], &iw, 4);
                std::memcpy(&args[2], &ih, 4);
                cmd.setPushConstants(args, 4);
                D3D12_INDEX_BUFFER_VIEW ibv{ ibAddress, ibSize, DXGI_FORMAT_R32_UINT };
                cmd.native()->IASetIndexBuffer(&ibv);
                cmd.setPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                for (const Cmd& c : cmds)
                {
                    const LONG l = static_cast<LONG>((std::max)(0.0f, c.clip.x));
                    const LONG t = static_cast<LONG>((std::max)(0.0f, c.clip.y));
                    const LONG r = static_cast<LONG>((std::min)(static_cast<f32>(e.width), c.clip.right()));
                    const LONG bt = static_cast<LONG>((std::min)(static_cast<f32>(e.height), c.clip.bottom()));
                    if (r <= l || bt <= t) continue;
                    const D3D12_RECT sc{ l, t, r, bt };
                    cmd.native()->RSSetScissorRects(1, &sc);
                    cmd.drawIndexed(c.count, 1, c.first, 0, 0);
                }
            });
    }
}

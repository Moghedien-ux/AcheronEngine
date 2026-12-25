#pragma once
// Internal to the world renderer: T9.7 many-light direct lighting. A world-space light grid (LightGrid.hlsl),
// ReSTIR with one shadow ray per pixel (ReStir.hlsl) and its denoiser (DenoiseDual.hlsl).
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <array>
#include <functional>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    struct LightGridBuffers { gfx::RGBuffer grid{}, list{}; };

    struct ManyLightsSurface
    {
        gfx::RGTexture surface{}, albedo{};  // written by the material resolve (WorldViewCB::restirSurfaceUav / restirAlbedoUav)
    };

    struct ManyLightsInputs
    {
        gfx::RGTexture color{}, depth{}, velocity{};
        gfx::RGBuffer tlas{};
        LightGridBuffers lights{};
        u32 neighbours{ 2 };
        bool unbiased{ true };    // shadow rays also for the neighbours' weights (off = shadow edges go dark)
        bool denoise{ true };
        bool reference{ false };  // every light with its own ray (verification)
    };

    class ManyLights : NonCopyable
    {
    public:
        explicit ManyLights(gfx::GfxDevice& device);
        ~ManyLights();

        [[nodiscard]] bool ready() const;
        LightGridBuffers addGridPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGBuffer combinedLights = {});
        // Call once per frame and view before the resolve; lightLayout identifies the light list (its indices persist in the reservoirs).
        ManyLightsSurface beginView(gfx::RenderGraph& graph, u32 viewportId, u32 width, u32 height, u32 frame, bool cut, u64 lightLayout);
        // Lights the surface and returns the scene colour with it added.
        gfx::RGTexture addLightingPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, u32 viewportId, const ManyLightsSurface& surface, const ManyLightsInputs& in);
        void releaseViews();  // the feature went off: give the history memory back

    private:
        struct View
        {
            std::array<gfx::TextureHandle, 2> reservoir{}, surface{}, diffuse{}, specular{}, length{};
            u32 width{ 0 }, height{ 0 }, index{ 0 }, lastFrame{ 0 };
            u64 lightLayout{ 0 };
            bool written{ false }, historyValid{ false }, reservoirsValid{ false };
        };
        void release(View& v);

        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_gridClear, m_gridCount, m_gridAlloc, m_gridFill;
        gfx::PipelineHandle m_temporal, m_spatial, m_reference, m_composite, m_dualTemporal, m_dualAtrous;
        std::unordered_map<u32, View> m_views;
    };
}

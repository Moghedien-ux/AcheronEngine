#pragma once
// Internal to the world renderer: T9.8 hybrid reflections (Reflections.hlsl). Screen-space hierarchical march first, a DXR ray for
// what the screen cannot answer, then a roughness-aware temporal + spatial denoiser. Runs after the material resolve, so normal maps,
// roughness maps, layers and decals are in the reflecting surface.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <array>
#include <functional>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    struct ReflectionInputs
    {
        gfx::RGTexture surface{}, factor{};  // written by the material resolve (WorldViewCB::reflSurfaceUav / reflFactorUav)
        gfx::RGTexture color{}, depth{}, velocity{}, vis{};
        gfx::RGTexture prevColor{};          // last frame's final image; invalid = hits read this frame's colour
        gfx::RGBuffer tlas{};                // invalid = screen space only
        bool screenTrace{ true };            // off = every ray goes to DXR (verification)
        bool showOnly{ false };              // debug view: the reflection instead of the scene
        gfx::RGTexture ddgiIrr{}, ddgiVis{};
        gfx::RGBuffer ddgiProbe{}, lightGrid{}, lightList{};
        std::vector<gfx::RGBuffer> geometry;
        std::function<void(gfx::RGBuilder&)> readSky;
    };

    class HybridReflections : NonCopyable
    {
    public:
        explicit HybridReflections(gfx::GfxDevice& device);
        ~HybridReflections();

        [[nodiscard]] bool ready() const;
        // Once per frame and view, before the resolve. Returns the surface target the resolve writes.
        gfx::RGTexture beginView(gfx::RenderGraph& graph, u32 viewportId, u32 width, u32 height, u32 frame, bool cut);
        // Returns the scene colour with the reflections added.
        gfx::RGTexture addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, u32 viewportId, const ReflectionInputs& in);
        void releaseViews();  // the feature went off: give the history memory back

    private:
        struct View
        {
            std::array<gfx::TextureHandle, 2> surface{}, radiance{}, length{};
            u32 width{ 0 }, height{ 0 }, index{ 0 }, lastFrame{ 0 };
            bool written{ false }, historyValid{ false };
        };
        void release(View& v);

        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_pyramid, m_init, m_classify, m_args, m_trace, m_rays, m_resolve, m_temporal, m_atrous, m_composite;
        std::unordered_map<u32, View> m_views;
    };
}

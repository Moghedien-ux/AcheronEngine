#pragma once
// Internal to the world renderer: T14.3 McGuire-style per-object + camera motion blur
// (Shaders/World/MotionBlur.hlsl): half-res prep + 16x16 tile max -> 3x3 neighbor max ->
// 12-tap IGN-jittered half-res gather -> full-res joint-bilateral depth-aware reconstruction.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>

namespace acheron::gfx { class GfxDevice; }

namespace acheron::render::detail
{
    struct MotionBlurInputs
    {
        gfx::RGTexture color{};     // output-resolution HDR color (after TAA, before exposure/bloom)
        gfx::RGTexture depth{};     // render-resolution reversed-Z D32F
        gfx::RGTexture velocity{};  // render-resolution R16G16F (prevUv - curUv, unjittered)
        u32 outWidth{ 0 };
        u32 outHeight{ 0 };
        f32 shutterAngle{ 180.0f }; // degrees (0..360); 180 = 0.5x frame displacement
        f32 cameraScale{ 0.75f };   // multiplier on camera-induced motion
        f32 objectScale{ 1.0f };    // multiplier on per-object motion
        f32 maxRadiusPx{ 16.0f };   // half-streak cap in output px (<= 16 px tile size for zero tile seams)
    };

    class MotionBlur : NonCopyable
    {
    public:
        explicit MotionBlur(gfx::GfxDevice& device);
        ~MotionBlur();

        [[nodiscard]] bool ready() const;

        // Returns the motion-blurred output-resolution HDR texture (leaves input `color` untouched
        // so TAA's persistent history buffer is never corrupted).
        gfx::RGTexture addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const MotionBlurInputs& in);

    private:
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_prepTileMax, m_neighborMax, m_gatherHalf, m_reconstruct;
    };
}

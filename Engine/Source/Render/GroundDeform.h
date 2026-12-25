#pragma once
// Internal to the world renderer: T11.6 deformable snow and mud on the large terrain (Shaders/World/GroundDeform.hlsl*).
//   * per view: a map of 64 m around the camera (3 cm texels) of how far the cover is pressed down, and which 0.5 m tiles were touched
//   * feet, rolling and sliding bodies press into it; it fills up again
//   * touched tiles near the camera are drawn with a vertex per texel
#include "TerrainSystem.h"

namespace acheron::render::detail
{
    class GroundDeform : NonCopyable
    {
    public:
        GroundDeform(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~GroundDeform();
        [[nodiscard]] bool ready() const;

        struct Frame
        {
            bool active{ false };
            u32 viewport{ 0 }, viewSrv{ kInvalidIndex }, stampSrv{ kInvalidIndex }, stamps{ 0 };
            i32 moved[2]{};       // tiles the window moved
            f32 refill{ 0.0f };   // of this frame, share of the depth
        };
        // Before the terrain's beginView, which takes Frame::viewSrv.
        Frame beginView(world::Scene& scene, const TerrainSystem& terrain, u32 viewport, bool primary, const DVec3& camera, const DVec3& renderOrigin, f32 weatherSnow, f32 dt);

        struct Nodes
        {
            gfx::RGTexture map, mask;
            void read(gfx::RGBuilder& b) const { if (map.isValid()) { b.read(map); b.read(mask); } }
        };
        Nodes addUpdatePass(gfx::RenderGraph& graph, const WorldViewCB& cb, const Frame& f);
        // The touched quads, after the terrain's first draw.
        std::pair<gfx::RGTexture, gfx::RGTexture> addDrawPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const Nodes& n, std::span<const u8> cull, gfx::RGTexture vis, gfx::RGTexture depth, u32 width, u32 height);

        [[nodiscard]] u32 stamps() const noexcept { return m_count; }

    private:
        static constexpr u32 kSide = 2048, kTiles = 128, kMaxStamps = 64, kListCapacity = 8192;
        struct Stamp { Vec3 a; f32 radius; Vec3 b; f32 rim; };      // == DeformStamp
        struct GpuView                                             // == DeformView (Terrain.hlsli)
        {
            Vec2 corner;
            i32 tile[2];
            u32 mapSrv, maskSrv;
            f32 snowDepth, mudDepth, fineEnd, weatherSnow;
            Vec2 pad;
        };
        static_assert(sizeof(GpuView) == 48);
        struct ViewState { gfx::TextureHandle map, mask; i64 tile[2]{}; u64 terrain{ 0 }; bool valid{ false }; };
        struct Foot { u32 bone; Vec3 heel, toe; f32 radius; };      // bind pose
        const std::vector<Foot>& feetOf(u64 mesh, u64 skeleton);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_tiles, m_update, m_args, m_list, m_draw;
        std::unordered_map<u32, ViewState> m_views;
        std::unordered_map<u64, std::vector<Foot>> m_feet;
        std::unordered_map<u64, DVec3> m_last;                     // where a body touched last frame
        std::vector<Stamp> m_stamps;
        u32 m_count{ 0 };
    };
}

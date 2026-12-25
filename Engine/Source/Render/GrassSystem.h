#pragma once
// Internal to the world renderer: T11.4 grass on the large terrain (Shaders/World/Grass.hlsl*).
//   * per view: a map of the ground around the camera, a map of blades pushed aside, and the wind
//   * GPU culling of blocks of 1 to 16 m, then blades from a mesh shader into the visibility buffer
#include "TerrainSystem.h"

namespace acheron::render::detail
{
    struct GpuGrassView      // == GrassView (Grass.hlsli)
    {
        i32 cellBase[2];
        u32 mapWrap[2];
        Vec2 mapCorner, bendCorner;
        u32 bendWrap[2];
        Vec2 windCorner;
        u32 heightSrv, groundSrv, bendSrv, windSrv;
        f32 height, width, bend, wind;
        f32 fullDensity, reach, density, pixel;
        u32 material, entityId, listSrv;
        f32 time, prevTime;
        Vec3 tipColor; f32 roughness;
        Vec3 baseColor; f32 pad;
    };
    static_assert(sizeof(GpuGrassView) == 148);

    class GrassSystem : NonCopyable
    {
    public:
        GrassSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~GrassSystem();
        void setQuality(f32 density, f32 distance) noexcept { m_densityScale = density; m_distanceScale = distance; }  // T15.3
        [[nodiscard]] bool ready() const;

        struct Frame
        {
            bool active{ false };
            GpuGrassView view{};
            u32 viewport{ 0 }, blocks{ 0 }, blockSrv{ kInvalidIndex }, blockerSrv{ kInvalidIndex }, blockers{ 0 }, pusherSrv{ kInvalidIndex }, pushers{ 0 };
            i32 moved[2]{};           // texels the bend window moved
            f32 keep{ 0.0f };         // share of the bend that stays this frame
            Vec2 windDir{ 1.0f, 0.0f };
            f32 windStrength{ 0.0f };
            u32 viewSrv{ kInvalidIndex };
            gfx::BufferHandle list;
        };
        // After the terrain's beginView. Inactive without a grass component or a large terrain.
        Frame beginView(world::Scene& scene, const TerrainSystem& terrain, u32 viewport, bool primary, const DVec3& camera, const DVec3& renderOrigin, f32 focalPx, f32 time, f32 dt, const Vec2& windDir, f32 windStrength);

        struct Outputs
        {
            gfx::RGTexture vis, depth, height, ground, bend, wind;
            gfx::RGBuffer list;
            void read(gfx::RGBuilder& b) const;     // everything the material resolve needs
        };
        // Maps, culling and the draw. `cull` = CullCB bytes (frustum planes), `hzb` may be invalid.
        Outputs addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const Frame& f, std::span<const u8> cull, gfx::RGTexture vis, gfx::RGTexture depth, gfx::RGTexture hzb, u32 width, u32 height, bool primary);

        [[nodiscard]] const GrassStats& stats() const noexcept { return m_stats; }

    private:
        f32 m_densityScale{ 1.0f }, m_distanceScale{ 1.0f };
        static constexpr u32 kMapSide = 512, kBendSide = 512, kWindSide = 128, kLevels = 5;
        static constexpr u32 kListCapacity = 65535;        // mesh shader groups per frame (the most one DispatchMesh takes)
        struct Pusher { Vec3 position; f32 radius; Vec2 velocity, pad; };
        struct ViewState
        {
            gfx::TextureHandle height, ground, bend, wind;
            gfx::BufferHandle list;
            i64 bendCell[2]{};                             // low corner of the bend window in texels from the terrain's corner
            bool valid{ false };
            u64 frame{ 0 };
        };
        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_map, m_bend, m_wind, m_args, m_cull, m_draw;
        std::unordered_map<u32, ViewState> m_views;
        std::unordered_map<u64, DVec3> m_last;             // positions of the pushers, for their velocity
        struct Block { i32 cell[2]; u32 level, pad; };
        struct Blocker { Vec2 a, b; f32 halfA, halfB; Vec2 pad; };
        std::vector<Block> m_blocks;
        std::vector<Blocker> m_blockers;
        std::vector<Pusher> m_pushers;
        std::vector<Vec4> m_knots, m_curve;
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_readback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_pending{};
        GrassStats m_stats{};
        u64 m_frame{ 0 };
    };
}

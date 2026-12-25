#pragma once
// Internal to the world renderer: T13.3 fur and hair as strands (Shaders/World/Fur.hlsl*).
//   * strands are grown on the CPU once per mesh and count (Engine/Source/World/Fur.cpp), on another thread
//   * T13.4: every 64th strand is a guide with two particles, moved on the GPU (FurSim.hlsl); the others bend with the guides near them
//   * per view: a density volume around each furry thing, culling, a compute line raster and a merge into the visibility buffer
#include "WorldViewConstants.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Fur.h>
#include <array>
#include <future>
#include <span>
#include <unordered_map>

namespace acheron::render::detail
{
    struct GpuFurView        // == FurView (Fur.hlsli)
    {
        u32 strands, count, first, instance;
        u32 vertexBase, firstIndex, material, entityId;
        Vec3 volumeLow;  u32 volumeSrv;
        Vec3 volumeSize; f32 width;
        Vec3 gravity;    f32 lengthScale;
        Vec3 wind;       f32 clump;
        Vec3 tint;       f32 roughness;
        f32 minPixels, pixel, curl, density;
        Vec3 prevWind;   f32 shadow;
        u32 prevBase, links, sway, guides;
    };
    static_assert(sizeof(GpuFurView) == 160);

    class FurSystem : NonCopyable
    {
    public:
        static constexpr u32 kMaxFurs = 8, kMaxStrands = 1u << 24;
        static constexpr u32 kMaxDrawn = 1u << 19;     // strands drawn in one view: 19 bits in the visibility buffer (3 for the fur), 64 bytes each

        FurSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~FurSystem();
        [[nodiscard]] bool ready() const;

        struct Source            // one instance of the view with a fur component
        {
            const world::FurComponent* fur{ nullptr };
            const world::SkinnedMeshComponent* skin{ nullptr };
            const content::MeshAsset* mesh{ nullptr };
            Mat4 world{};
            u64 entity{ 0 };
            u32 instance{ 0 }, entityId{ 0 }, skinnedVertex{ kInvalidIndex };   // skinnedVertex: first vertex of the posed copy
            f32 share{ 1.0f };       // T13.8: of the strands that grow
        };
        struct CoatSource       // T13.8: fur without strands; also what rays see of fur with strands
        {
            const world::FurComponent* fur{ nullptr };
            const content::MeshAsset* mesh{ nullptr };
            u32 skin{ 0 }, entityId{ 0 };       // material below
            f32 share{ 1.0f };                  // of the coat; the rest are strands
        };
        struct Coat { u32 srv{ kInvalidIndex }; f32 longest{ 0.0f }; };
        [[nodiscard]] Coat coat(const world::FurComponent& fur, const content::MeshAsset& mesh, bool wait);     // invalid while it is made
        void beginCoats() { m_coats.clear(); }                      // per view, before beginView
        [[nodiscard]] u32 addCoat(const CoatSource& s);             // number + 1, 0 = no room

        struct Item
        {
            gfx::TextureHandle volume;
            u32 strands{ 0 };
            gfx::BufferHandle guides, sway;       // T13.4; invalid = not simulated
            u32 guideCount{ 0 }, job{ kInvalidIndex };
        };
        struct Frame
        {
            bool active{ false };
            u32 viewport{ 0 }, viewSrv{ kInvalidIndex }, drawnSrv{ kInvalidIndex }, strands{ 0 };
            std::vector<Item> items;
            D3D12_RECT rect{};        // pixels the fur can touch
        };
        Frame beginView(std::span<const Source> sources, u32 viewport, bool primary, bool deterministic, bool cut, const Mat4& viewProj, f32 projScale, u32 width, u32 height,
                        f32 minPixels, f32 time, f32 dt, const DVec3& renderOrigin, bool simulate, const Vec2& windDir, f32 windStrength);

        struct Outputs
        {
            gfx::RGTexture vis, depth;
            std::array<gfx::RGTexture, kMaxFurs> volumes{};
            gfx::RGBuffer drawn;
            u32 count{ 0 };
            void read(gfx::RGBuilder& b) const;     // everything the material resolve needs
        };
        Outputs addPasses(gfx::RenderGraph& graph, const WorldViewCB& cb, const Frame& f, gfx::RGBuffer vertices, gfx::RGBuffer indices, gfx::RGTexture vis, gfx::RGTexture depth, gfx::RGTexture hzb,
                          u32 width, u32 height, bool primary);

        [[nodiscard]] const FurStats& stats() const noexcept { return m_stats; }

    private:
        struct Grown { std::vector<world::FurStrand> strands; std::vector<world::FurCoatVertex> coat; f32 area{ 0.0f }; std::vector<u32> links; std::vector<world::BodyCapsule> body; f32 longest{ 0.0f }; };
        struct Groom
        {
            u64 revision{ 0 };
            u32 wanted{ 0 }, count{ 0 };         // wanted: what `buffer` or `growing` was asked for
            f32 longest{ 0.0f };
            gfx::BufferHandle buffer, links, coat;
            f32 area{ 0.0f };                       // T13.8: skin under it, m^2
            std::vector<world::BodyCapsule> body;   // T13.4: of the rest pose
            u32 stamp{ 0 };                         // counts new strands
            std::future<Grown> growing;
        };
        struct ViewState                          // per view: the 64-bit buffer of the raster, and what it drew
        {
            gfx::BufferHandle vis64, drawn;
            u32 width{ 0 }, height{ 0 }, capacity{ 0 };
            bool fresh{ false };
        };
        struct EntityState
        {
            gfx::TextureHandle volume;
            Vec3 wind{};
            u64 frame{ 0 };
            gfx::BufferHandle guides, sway;         // T13.4
            u32 guideCount{ 0 }, stamp{ 0 };
            u64 stepped{ 0 };                       // frame of the last step
            DVec3 origin{};                         // render origin then
        };
        const Groom* groom(const content::MeshAsset& mesh, u32 strands, bool wait);
        f32 shareOf(const content::MeshAsset& mesh);  // T23.3: how much of its body a mesh without covered parts still has
        std::unordered_map<u64, f32> m_shares;

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_args, m_cull, m_raster, m_merge, m_density, m_volume, m_zero, m_sim;
        std::unordered_map<u64, Groom> m_grooms;                 // by mesh
        std::vector<GpuFurView> m_coats;
        std::unordered_map<u32, ViewState> m_views;
        std::unordered_map<u64, EntityState> m_entities;         // by entity and view
        std::array<gfx::BufferHandle, gfx::kMaxFramesInFlight> m_readback{};
        std::array<bool, gfx::kMaxFramesInFlight> m_pending{};
        FurStats m_stats{};
        u64 m_frame{ 0 };
    };
}

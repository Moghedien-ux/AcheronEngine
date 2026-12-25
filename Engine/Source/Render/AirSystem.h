#pragma once
// Internal to the world renderer: T26.3, the wind map of Shaders/World/Air.hlsl and the lists of pushes and bodies.
// Each frame writes the map of the next one. The two that are read (now, last frame) have been in the state of a shader resource
// since then, so none of the many passes that draw plants has to declare them.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/World/Air.h>
#include <array>
#include <string>
#include <vector>

namespace acheron::world { class Scene; }

namespace acheron::render::detail
{
    class AirSystem : NonCopyable
    {
    public:
        explicit AirSystem(gfx::GfxDevice& device);
        ~AirSystem();
        // First view of a frame, after the wind is known: lets the air of the scene go on and uploads its lists.
        void beginFrame(world::Scene& scene, const Vec3& wind, const DVec3& eye, const DVec3& renderOrigin, f32 dt, bool cut);
        void off(world::Scene& scene);
        void fillView(WorldViewCB& cb) const;
        void addPass(gfx::RenderGraph& graph, const WorldViewCB& cb);  // once per frame
        [[nodiscard]] u32 pushes() const noexcept { return m_pushes; }
        [[nodiscard]] u32 bodies() const noexcept { return m_bodies; }

        struct Body { Vec3 now; f32 radius; Vec3 before; f32 height; };  // == AirBody (WorldShared.hlsli)

    private:
        static constexpr u32 kSide = 256, kRing = 4, kMaxBodies = 8;
        gfx::GfxDevice& m_device;
        gfx::PipelineHandle m_map;
        std::array<gfx::TextureHandle, kRing> m_maps{};
        u32 m_written{ 0 };      // how many maps have been written without a pause
        u32 m_next{ 0 };
        bool m_on{ false };
        Vec3 m_wind{};
        Vec2 m_way{};
        f64 m_played{ 0.0 };
        struct Near { f32 distance; u64 entity; DVec3 foot; f32 radius, height; };
        struct Last { u64 entity; DVec3 foot; };
        std::vector<Near> m_near;
        std::vector<Last> m_last, m_lastNew;
        std::vector<world::AirPush> m_gpuPushes;
        std::vector<Body> m_gpuBodies;
        u32 m_nowSrv{ kInvalidIndex }, m_beforeSrv{ kInvalidIndex };
        u32 m_pushSrv{ kInvalidIndex }, m_bodySrv{ kInvalidIndex }, m_pushes{ 0 }, m_bodies{ 0 };
    };
}

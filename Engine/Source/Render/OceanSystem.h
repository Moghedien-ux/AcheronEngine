#pragma once
#include "AtmosphereRenderer.h"
#include <optional>

namespace acheron::world { class Scene; }
namespace acheron::render::detail
{
    struct InlandFrame
    {
        u32 strips{}, map{}, impulseSrv{}, count{};
        Vec4 center{};
        bool sea{}, reset{};
        gfx::RGTexture previous{}, next{};
    };

    struct WaterInputs
    {
        FogInputs lighting{};
        gfx::PipelineHandle copy{};
        gfx::RGBuffer tlas{};
        gfx::RGTexture foam{};
        bool keepFoam{};
        InlandFrame inland{};
        // T12.4: the water the camera is in or close above. Waves only on the sea.
        bool under{}, underSea{};
        float underLevel{};
    };

    class OceanSystem : NonCopyable
    {
    public:
        explicit OceanSystem(gfx::GfxDevice&);
        ~OceanSystem();
        bool selfTest();
        bool intersectsWater(Vec3 position, float radius) const;
        std::optional<float> inlandLevel(Vec3 position) const;     // surface of the river or lake over or right under a point
        InlandFrame prepare(world::Scene&, DVec3 origin);
        bool draw(gfx::RenderGraph&, const WorldViewCB&, const AtmosphereFrame&, const WaterInputs&, const world::OceanComponent&,
                  DVec3 origin, f32 previousTime, u32 width, u32 height,
                  gfx::RGTexture& color, gfx::RGTexture& depth, gfx::RGTexture& velocity, gfx::RGTexture& wet);
    private:
        gfx::RGTexture simulate(gfx::RenderGraph&, const world::OceanComponent&, f32 time, f32 previousTime, bool impulse);
        struct Row { Vec4 center, tangent; Vec4 flow[33]; };
        std::vector<Vec4> knots, path;
        std::vector<float> flight;
        std::vector<Row> grid;
        gfx::PipelineHandle ripple;
        gfx::GfxDevice& device;
        gfx::PipelineHandle rows, columns, normals, bottom, surface, shaded, traced, under;
    };
}

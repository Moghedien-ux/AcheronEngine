#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>

namespace acheron
{
    struct Material
    {
        std::string name{ "DefaultMaterial" };

        Vec4 baseColor{ 0.8f, 0.8f, 0.82f, 1.0f };
        f32 metallic{ 0.0f };
        f32 roughness{ 0.45f };
        f32 ao{ 1.0f };
        f32 normalStrength{ 1.0f };

        // Clearcoat dielectric top-layer (automotive lacquer, glazed porcelain, varnished wood)
        f32 clearcoat{ 0.0f };
        f32 clearcoatRoughness{ 0.12f };

        Vec3 emissiveColor{ 0.0f, 0.0f, 0.0f };
        f32 emissiveStrength{ 0.0f };

        Vec2 uvTiling{ 1.0f, 1.0f };
        Vec2 uvOffset{ 0.0f, 0.0f };

        TextureHandle albedoTexture{};
        TextureHandle normalTexture{};
        TextureHandle metallicRoughnessTexture{};

        std::string albedoTexName{ "White" };
        std::string normalTexName{ "FlatNormal" };
        std::string mrTexName{ "White" };

        // Advanced AAA surface properties
        f32 subsurfaceStrength{ 0.0f };     // Foliage / jade / skin backlit translucency
        f32 windStrength{ 0.0f };           // GPU vertex wind animation weight
        bool isTerrainSplat{ false };       // 4-layer triplanar landscape splatting
        bool isWater{ false };              // Animated Gerstner wave + Fresnel water surface
        bool doubleSided{ false };          // Disable backface culling (leaves, capes)
        std::string prismShaderName;        // Optional custom Prism Graph compiled HLSL PSO name

        bool wireframe{ false };
    };
}

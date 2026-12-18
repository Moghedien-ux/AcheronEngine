#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>

namespace acheron
{
    // General-purpose Per-Material Shading Model (allows photorealistic PBR, stylized cel/painterly,
    // botanical foliage, refractive glass/ice, and unlit FX to coexist seamlessly in the same engine!)
    enum class ShadingModel : u8
    {
        DefaultLit = 0,   // Standard Multi-Scatter GGX Metallic/Roughness PBR
        Subsurface,       // Skin / Wax / Jade (Separable SSSSS + Wrap Scatter)
        ClearCoat,        // Automotive Lacquer / Enamel / Glaze
        StylizedToon,     // Ramp-Mapped Cel / Painterly Shading + Colored Shadow Shift + Rim
        Foliage,          // Soft Botanical Canopy + Backlit Sun Translucency
        Unlit,            // Pure Emissive / Stylized Unlit Surface
        Refractive,       // Chromatic Dispersion Refractive Ice / Crystal / Glass
        Eye               // Corneal Parallax Refraction + Tear Clearcoat + Sclera SSS
    };

    struct Material
    {
        std::string name{ "DefaultMaterial" };
        ShadingModel shadingModel{ ShadingModel::DefaultLit };

        Vec4 baseColor{ 0.8f, 0.8f, 0.82f, 1.0f };
        f32 metallic{ 0.0f };
        f32 roughness{ 0.45f };
        f32 ao{ 1.0f };
        f32 normalStrength{ 1.0f };

        // Clearcoat dielectric top-layer (automotive lacquer, glazed porcelain, varnished wood)
        f32 clearcoat{ 0.0f };
        f32 clearcoatRoughness{ 0.12f };

        // Hero Material BRDF Extensions (Acheron 14.0 — micro-fiber cloth sheen, brushed metal anisotropy, thin-film iridescence)
        f32 sheenStrength{ 0.0f };
        f32 anisotropy{ 0.0f };
        f32 iridescence{ 0.0f };
        f32 heightScale{ 0.0f }; // > 0 overrides default POM relief depth (0 = auto fallback via global pomStrength)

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
        f32 subsurfaceStrength{ 0.0f };     // Foliage / jade / skin backlit translucency & SSSSS
        f32 windStrength{ 0.0f };           // GPU vertex wind animation weight
        f32 alphaCutoff{ 0.0f };            // > 0 enables perforated alpha-tested shadows for foliage/vines
        bool isTerrainSplat{ false };       // 4-layer triplanar landscape splatting
        bool isWater{ false };              // Animated Gerstner wave + Fresnel water surface
        bool isRefractive{ false };         // Chromatic dispersion refractive glacial ice / crystal / glass
        bool doubleSided{ false };          // Disable backface culling (leaves, capes)
        std::string prismShaderName;        // Optional custom Prism Graph compiled HLSL PSO name

        // Versatile Stylized / NPR / Botanical Controls (per-material — zero cost when unused on PBR assets!)
        f32  toonSteps{ 3.0f };
        f32  toonSmoothness{ 0.08f };
        Vec3 shadowTint{ 0.52f, 0.36f, 0.44f };
        Vec3 rimColor{ 1.0f, 0.90f, 0.72f };
        f32  rimStrength{ 0.0f };
        f32  outlineWidth{ 0.0f };          // > 0 draws distance-scaled inverted-hull ink silhouette outline!
        Vec3 outlineColor{ 0.12f, 0.06f, 0.06f };
        f32  foliageTranslucency{ 0.0f };

        bool wireframe{ false };
    };
}

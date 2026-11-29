#pragma once

#include <Acheron/Core/Types.h>
#include <Acheron/Math/Math.h>
#include <string>
#include <vector>

namespace acheron
{
    class SceneRenderer;
    class AssetManager;

    enum class PrismPinType : u8
    {
        Float = 0,
        Vec2,
        Vec3
    };

    enum class PrismNodeKind : u8
    {
        MasterSurface = 0,
        UVCoords,
        Time,
        WorldPos,
        WorldNormal,
        Fresnel,
        ConstFloat,
        ConstColor,
        SampleTexture,
        SimplexNoise,
        VoronoiCells,
        CheckerPattern,
        WavePulse,
        PannerUV,
        Add,
        Subtract,
        Multiply,
        Lerp,
        Smoothstep,
        Clamp,
        Pow
    };

    struct PrismPin
    {
        u32 id{ 0 };
        std::string name;
        PrismPinType type{ PrismPinType::Float };
        bool isOutput{ false };
        Vec3 defaultValue{ 0.0f };
    };

    struct PrismNode
    {
        u32 id{ 0 };
        PrismNodeKind kind{ PrismNodeKind::ConstFloat };
        std::string title;
        Vec2 pos{ 0.0f, 0.0f };
        std::vector<PrismPin> inputs;
        std::vector<PrismPin> outputs;

        // Node-editable parameters
        f32 paramFloat{ 1.0f };
        f32 paramFloatB{ 1.0f };
        Vec3 paramColor{ 0.2f, 0.85f, 1.0f };
        Vec2 paramVec2{ 1.0f, 1.0f };
        std::string paramString{ "StoneAshlar_Albedo" };
    };

    struct PrismLink
    {
        u32 id{ 0 };
        u32 fromNode{ 0 };
        u32 fromPin{ 0 };
        u32 toNode{ 0 };
        u32 toPin{ 0 };
    };

    class PrismGraph final
    {
    public:
        std::string name{ "Prism_HoloShield" };
        std::string targetMaterialName{ "PrismHoloMat" };
        std::vector<PrismNode> nodes;
        std::vector<PrismLink> links;
        u32 nextId{ 1 };

        std::string lastGeneratedHlsl;
        std::string lastCompileStatus{ "Not compiled yet" };
        bool lastCompileOk{ false };

        PrismNode& addNode(PrismNodeKind kind, Vec2 pos);
        void removeNode(u32 nodeId);
        void addLink(u32 fromNode, u32 fromPinIndex, u32 toNode, u32 toPinIndex);
        void removeLink(u32 linkId);
        void clear();

        [[nodiscard]] PrismNode* findNode(u32 id);
        [[nodiscard]] const PrismNode* findNode(u32 id) const;

        // Compile node graph -> full HLSL 2021 SM 6.0 Pixel Shader source
        [[nodiscard]] std::string generateHlsl(const AssetManager* assets = nullptr) const;

        // Compile live via DXC into a real D3D12 PSO and bind to target Material
        Result<void> compileAndApply(SceneRenderer& renderer, AssetManager& assets);

        // JSON persistence (.achprism)
        Result<void> saveToFile(const std::string& path) const;
        Result<void> loadFromFile(const std::string& path);

        // Built-in showcase shader graph presets
        static PrismGraph createHoloShieldPreset();
        static PrismGraph createMoltenMagmaPreset();
        static PrismGraph createIridescentCrystalPreset();
    };
}

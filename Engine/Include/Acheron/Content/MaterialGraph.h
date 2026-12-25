#pragma once
// =====================================================================================
// MaterialGraph — node-based PBR shader graph model, pin metadata, topological HLSL
// SM 6.6 code generator, preset material graphs, and JSON persistence.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Core/Json.h>
#include <string>
#include <vector>

namespace acheron::content
{
    enum class MatPinType : u8
    {
        Float = 0,
        Vec2,
        Vec3
    };

    struct MatPinSpec
    {
        const char* name;
        MatPinType type;
    };

    [[nodiscard]] const char* nodeKindName(MatNodeKind kind) noexcept;
    [[nodiscard]] u32 nodeHeaderColor(MatNodeKind kind) noexcept;
    [[nodiscard]] std::vector<MatPinSpec> nodeInputSpecs(MatNodeKind kind);
    [[nodiscard]] std::vector<MatPinSpec> nodeOutputSpecs(MatNodeKind kind);

    // Ensures the graph always has a PbrOutput node.
    void ensureValidMaterialGraph(MaterialGraphAsset& graph);

    // Compiles a MaterialGraphAsset into a complete SM 6.6 HLSL shader ready for DXC
    // in-memory compilation. `entryInclude` selects the shader that consumes
    // EvaluateCustomMaterial: World/Meshlet.hlsl (MaterialShadeCS, the material resolve)
    // or World/Forward.hlsl (ForwardPS, the forward pixel shader).
    bool generateMaterialGraphHlsl(MaterialGraphAsset& graph, const AssetDatabase& assets,
                                   std::string& outHlsl, std::string& outError,
                                   const char* entryInclude = "World/Meshlet.hlsl");

    struct BuiltinMatGraphIds
    {
        u64 plasmaGraph{ 0 }, plasmaMat{ 0 };
        u64 hologramGraph{ 0 }, hologramMat{ 0 };
        u64 marbleGraph{ 0 }, marbleMat{ 0 };
        u64 checkerGraph{ 0 }, checkerMat{ 0 };
    };

    BuiltinMatGraphIds registerBuiltinMaterialGraphs(AssetDatabase& assets);

    [[nodiscard]] JsonValue serializeMaterialGraphs(const AssetDatabase& assets);
    void deserializeMaterialGraphs(AssetDatabase& assets, const JsonValue& arr);
}

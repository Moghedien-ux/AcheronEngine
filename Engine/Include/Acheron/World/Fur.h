#pragma once
// =====================================================================================
// T13.3: strands of hair and fur on a mesh. A strand is 20 bytes that name a place on a triangle and a
// shape; its curve is rebuilt on the GPU from the skinned triangle every time it is needed
// (Shaders/World/Fur.hlsli, Engine/Source/Render/FurSystem.*). Docs/Graphics/Phase13.md.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <functional>

namespace acheron::world
{
    struct FurStrand            // == FurStrand (Fur.hlsli)
    {
        u32 triangle{ 0 };
        u32 bary{ 0 };          // weights of the 2nd and 3rd corner, 16 bits each
        u32 shape{ 0 };         // direction along tangent and bitangent (10 bits each, signed), length (12 bits of 0.2 m)
        u32 look{ 0 };          // sqrt of the colour (3 x 8 bits), chance (8 bits)
        u32 clump{ 0 };         // way from the root to the middle of its tuft along tangent and bitangent (2 x 12 bits, +-20 mm), chance of the tuft (8 bits)
    };
    static_assert(sizeof(FurStrand) == 20);
    inline constexpr f32 kFurMaxLength = 0.2f, kFurClumpRange = 0.02f;
    inline constexpr u32 kFurChunk = 64;  // strands that lie side by side; any first n of a chunk are spread over it

    // What grows at one place of the surface.
    struct FurPoint
    {
        f32 density{ 1.0f };             // 0..1
        f32 length{ 0.03f };             // m
        Vec3 direction{ 0, -1, 0 };      // where the hair lies; its part along the normal is how far it stands up
        Vec3 color{ 0.25f, 0.14f, 0.06f };  // linear
    };
    using FurStyle = std::function<FurPoint(const Vec3& position, const Vec3& normal, f32 chance)>;  // called from several threads

    // About `count` strands over the mesh (a whole number of chunks), the same every time.
    [[nodiscard]] std::vector<FurStrand> growFur(std::span<const content::Vertex> vertices, std::span<const u32> indices, u32 count, const FurStyle& style);
    // T13.8: the fur of a vertex as FurCoat.hlsli reads it: colour and density (4 x 8 bits), direction and length as in FurStrand::shape.
    struct FurCoatVertex { u32 look{ 0 }, shape{ 0 }; };
    [[nodiscard]] std::vector<FurCoatVertex> furCoat(std::span<const content::Vertex> vertices, const FurStyle& style);
    // Skin that carries the strands of growFur, m^2 (each part counts by its density).
    [[nodiscard]] f32 furArea(std::span<const content::Vertex> vertices, std::span<const u32> indices, std::span<const FurCoatVertex> coat);
    // T13.4: which three guides (the first strand of a chunk is one) carry each strand, and how much. Two u32 per strand:
    // three numbers of 16 bits, then the weights of the 2nd and 3rd with 8 bits. Weights fade to nothing where the set changes.
    [[nodiscard]] std::vector<u32> linkFur(std::span<const content::Vertex> vertices, std::span<const u32> indices, std::span<const FurStrand> strands);
    // T13.4: the body as capsules in the rest pose, one per joint that moves enough of it. `inside`: share of its skin nearer to the axis than the radius.
    struct BodyCapsule { u32 joint{ 0 }; Vec3 a{}, b{}; f32 radius{ 0.0f }; };
    [[nodiscard]] std::vector<BodyCapsule> bodyCapsules(std::span<const content::Vertex> vertices, std::span<const content::SkinWeight> weights, f32 inside = 0.3f);
    // The style of a builtin creature, or short fur that hangs down for any other mesh.
    [[nodiscard]] FurStyle furStyleOf(const content::MeshAsset& mesh);
    // Self-test. Empty = fine.
    [[nodiscard]] std::string checkFur();
}

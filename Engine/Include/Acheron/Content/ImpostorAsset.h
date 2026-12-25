#pragma once
// =====================================================================================
// T10.6 octahedral impostors - the baked asset (.achimp).
//
// An impostor stands in for one (mesh, material) pair far away. It holds the object seen from
// frames x frames directions, laid out on a (hemi-)octahedral map (R. Brucks, "Octahedral
// Impostors", 2018), as three block-compressed atlases with their own mip chain:
//   0  BC3 sRGB  base colour, roughness
//   1  BC5       mesh-space normal, octahedral
//   2  BC5       depth along the frame's direction (0.5 = sphere centre), coverage
// Every frame is an orthographic view of the mesh's bounding sphere, so uv and depth are in units
// of the sphere. Baked by Render/ImpostorSystem, kept in the derived data cache, stored in the pak.
// =====================================================================================

#include <Acheron/Core/JobSystem.h>
#include <Acheron/Gfx/GfxTypes.h>
#include <Acheron/Math/Math.h>
#include <filesystem>
#include <string>
#include <vector>

namespace acheron::world { class Scene; }

namespace acheron::content
{
    class AssetDatabase;
    struct MeshAsset;
    struct MaterialAsset;

    inline constexpr u32 kImpostorMagic      = 0x504D4941;  // 'AIMP'
    inline constexpr u32 kImpostorVersion    = 2;           // bump to rebake everything
    inline constexpr u32 kImpostorFrames     = 12;          // views per axis
    inline constexpr u32 kImpostorTile       = 128;         // texels per view
    inline constexpr u32 kImpostorMips       = 6;           // down to 4 x 4 texels per view (one block)
    inline constexpr u32 kImpostorTextures   = 3;
    inline constexpr u32 kImpostorFullSphere = 1u;          // ImpostorHeader::flags: views from below too (props), else the upper hemisphere

    struct ImpostorHeader
    {
        u32 magic{ kImpostorMagic };
        u32 version{ kImpostorVersion };
        u64 meshId{ 0 }, materialId{ 0 };
        u64 sourceHash{ 0 };
        u32 frames{ kImpostorFrames };
        u32 tile{ kImpostorTile };
        u32 mips{ kImpostorMips };
        u32 flags{ 0 };
        Vec4 sphere{ 0, 0, 0, 1 };   // mesh space
        Vec3 boxMin{}, boxMax{};     // mesh space
        f32 metallic{ 0.0f };        // average over the visible surface
        u32 pad{ 0 };
        struct Mip { u64 offset{ 0 }; u32 size{ 0 }; u32 rowPitch{ 0 }; } levels[kImpostorTextures][kImpostorMips]{};
    };

    struct ImpostorAsset
    {
        ImpostorHeader header{};
        gfx::TextureHandle textures[kImpostorTextures]{};
        u32 srv[kImpostorTextures]{ kInvalidIndex, kInvalidIndex, kInvalidIndex };
        std::string file;  // .achimp it came from (cooking copies it into the pak); empty when it came from a pak
        u64 gpuBytes{ 0 };
        std::string path;  // "impostor://<mesh>_<material>"
    };

    [[nodiscard]] u64 impostorKey(u64 meshId, u64 materialId);
    [[nodiscard]] std::string impostorPath(u64 meshId, u64 materialId);

    // The (mesh, material) pairs whose components ask for an impostor. Props are seen from below too (fullSphere), foliage is not.
    struct ImpostorPart { const MeshAsset* mesh; const MaterialAsset* material; };
    struct ImpostorRequest
    {
        const MeshAsset* mesh;
        const MaterialAsset* material;
        bool fullSphere;
        std::vector<ImpostorPart> more{};  // T16.8: the other parts of the same plant; the picture has all of them, under the first pair's name
        u64 pictures{ 0 };                  // T16.8: contents of the textures of all parts
    };
    [[nodiscard]] Vec4 sphereAround(const Vec4& a, const Vec4& b);
    [[nodiscard]] u64 impostorSourceHash(const ImpostorRequest& r);
    [[nodiscard]] std::vector<ImpostorRequest> wantedImpostors(const world::Scene& scene, AssetDatabase& assets);

    // Content hash of everything the bake reads (geometry, material, format version).
    [[nodiscard]] u64 impostorSourceHash(const MeshAsset& mesh, const MaterialAsset& material, bool fullSphere);
    // DerivedDataCache/Impostors/<key>_<source hash>.achimp
    [[nodiscard]] std::filesystem::path impostorCachePath(u64 meshId, u64 materialId, u64 sourceHash);

    // Raw atlas at full resolution, row major, frames * tile texels wide. Texels without coverage are ignored.
    struct ImpostorBakeImage
    {
        std::vector<Vec4> color;    // rgb linear base colour, a roughness
        std::vector<Vec4> surface;  // xyz mesh-space normal, w depth 0..1
        std::vector<f32> coverage;
    };

    // Fills empty texels from their neighbours, builds coverage-preserving mips, compresses. Returns the .achimp bytes.
    [[nodiscard]] std::vector<u8> cookImpostor(ImpostorHeader header, const ImpostorBakeImage& image, JobSystem* jobs);
    bool parseImpostorHeader(const u8* bytes, usize size, ImpostorHeader& header);
    bool writeFileAtomic(const std::filesystem::path& file, const std::vector<u8>& bytes);
    bool readWholeFile(const std::filesystem::path& file, std::vector<u8>& bytes);

    // Self-test of the CPU side: mip coverage, fill, header round trip. Empty string = passed.
    [[nodiscard]] std::string checkImpostorCook();
}

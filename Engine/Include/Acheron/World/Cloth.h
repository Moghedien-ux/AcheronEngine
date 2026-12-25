#pragma once
// =====================================================================================
// T13.5 / T23.2 cloth: what the simulation (Shaders/World/Cloth.hlsl) needs to know about a mesh,
// made once on the CPU. Vertices at one place (or paired thick front/back shells) are one particle,
// so a sheet with a front and a back side moves as one. Large meshes automatically simulate a coarse
// proxy and deform visible vertices with barycentric bindings.
// Docs/Graphics/Phase13.md, Docs/Gameplay/Phase23.md.
// =====================================================================================
#include <Acheron/Content/AssetDatabase.h>
#include <span>
#include <string>
#include <vector>

namespace acheron { class JobSystem; }
namespace acheron::world
{
    inline constexpr u32 kClothMaxParticles          = 2048;   // they live in the shared memory of one thread group
    inline constexpr u32 kClothMaxColors             = 32;
    inline constexpr u32 kClothProxyTriggerParticles = 1024;   // meshes <= 1024 particles simulate directly (no proxy sag)

    struct ClothParticle       // == ClothParticle (Cloth.hlsl)
    {
        u32 vertex{ 0 };       // one of its vertices: gives the place the pose wants
        f32 freedom{ 0.0f };   // 0 = stays with the pose, 1 = hangs freely
        u32 tether{ ~0u };     // the pinned particle it hangs from, ~0 = none
        f32 tetherLength{ 0.0f };
        u32 fanStart{ 0 }, fanCount{ 0 };   // its triangles in `fan`
        f32 stiffness{ 1.0f };              // T23.2: 0..1 per-particle stiffness scale
        f32 bodyDistance{ -1.0f };          // T23.2: m per-particle body margin; < 0 = component default
    };
    static_assert(sizeof(ClothParticle) == 32);

    struct ClothLink           // == ClothLink (Cloth.hlsl)
    {
        u32 ends{ 0 };         // two particles of 16 bits
        f32 rest{ 0.0f };      // negative length marks a bending link
        f32 stiffMul{ 1.0f };  // T23.2: precomputed compliance multiplier from endpoint stiffness
        f32 bendExtra{ 0.0f }; // T23.2: precomputed extra bending compliance (divided by h^2 on GPU)
    };
    static_assert(sizeof(ClothLink) == 16);

    // T23.2: barycentric binding of one visible vertex to a coarse proxy triangle (Cloth.hlsl).
    struct ClothProxyBind
    {
        u32 p0p1{ 0 };         // p0 (16 bits) | (p1 << 16)
        u32 p2Flags{ 0 };      // p2 (16 bits) | (backSide << 16) | (hasRestOffset << 17)
        f32 b0{ 1.0f };        // barycentric weight of p0
        f32 b1{ 0.0f };        // barycentric weight of p1 (b2 = 1 - b0 - b1)
        f32 normalOffset{ 0.0f };  // signed rest-space offset along proxy normal (m)
        f32 weight{ 1.0f };    // 0 = exact skinned pose (pinned / cut seam), 1 = proxy deformed
    };
    static_assert(sizeof(ClothProxyBind) == 24);

    struct ClothBuildOptions
    {
        std::span<const f32> stiffness;     // optional per-vertex 0..1
        std::span<const f32> bodyDistance;  // optional per-vertex m (< 0 = component default)
        bool allowProxy{ true };            // simplify meshes exceeding maxParticles to a coarse proxy
        u32 maxParticles{ kClothMaxParticles }; // proxy particle budget when simplifying (<= kClothMaxParticles)
        bool forceProxy{ false };           // always build proxy bindings (e.g. for thick shells or tests)
    };

    struct ClothCage
    {
        std::vector<ClothParticle> particles;
        std::vector<u32> particleOf;          // by vertex; bit 31 = back side, bit 30 = thick shell rest offset
        std::vector<ClothProxyBind> proxyBinds; // non-empty when coarse proxy or thick-shell binding is active
        std::vector<ClothLink> links;         // by colour: no two of one colour share a particle
        std::vector<u32> colorStart;          // colours + 1 entries
        std::vector<u32> fan;                 // the other two corners of a triangle, 16 bits each
        f32 reach{ 0.0f };                    // longest tether: how far anything can get from where it hangs
        bool twoSided{ false };
        bool thickShell{ false };             // front and back already separated in rest pose
        bool isProxy{ false };                // simplified coarse proxy mesh
        std::string problem;                  // why there is none
    };
    // `freedom` has one value per vertex. `indices`: full detail only.
    [[nodiscard]] ClothCage makeCloth(std::span<const content::Vertex> vertices, std::span<const u32> indices, std::span<const f32> freedom,
                                      const ClothBuildOptions& options = {});

    // Without paint: the upper `pinned` share of the mesh's height stays with the pose, everything below hangs.
    [[nodiscard]] std::vector<f32> clothDefaultFreedom(std::span<const content::Vertex> vertices, f32 pinned);
    // Paint is stored with the component as one letter per vertex (64 steps).
    [[nodiscard]] std::string packClothPaint(std::span<const f32> freedom);
    [[nodiscard]] std::vector<f32> unpackClothPaint(const std::string& paint, usize vertices);   // empty = does not fit the mesh

    // For the brush of the editor: vertices as the pose has them, the nearest hit of a ray, and one stroke towards `value`.
    [[nodiscard]] std::vector<Vec3> clothPose(const content::MeshAsset& mesh, std::span<const Mat4> palette, const Mat4& world, JobSystem* jobs = nullptr);
    [[nodiscard]] bool raycastCloth(std::span<const Vec3> pose, std::span<const u32> indices, const Vec3& from, const Vec3& direction, Vec3& hit, JobSystem* jobs = nullptr, u32* triangle = nullptr);
    void brushCloth(std::span<const Vec3> pose, std::span<f32> freedom, const Vec3& at, f32 radius, f32 value, f32 amount);

    // A flat sheet with both sides and a rim, hanging from its upper edge in the xy plane. For flags and curtains.
    [[nodiscard]] content::MeshData makeClothSheet(f32 width, f32 height, u32 columns, u32 rows);
    inline constexpr const char* kClothSheetMesh = "builtin://mesh/cloth_sheet";
    inline constexpr const char* kClothMaterial  = "builtin://material/Cloth Red";
    inline constexpr const char* kLinenMaterial  = "builtin://material/Cloth Linen";

    // Self-test: colours, tethers, sides, paint. Empty = fine.
    [[nodiscard]] std::string checkCloth();
}

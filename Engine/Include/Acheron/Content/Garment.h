#pragma once
// =====================================================================================
// T23.2: Clothing tool — turn part (or all) of any skinned mesh into GPU cloth
// without modifying the source asset.
//
// A GarmentRecipe (Content/Garments/<name>.achgarment) stores selection rules
// (whole mesh, material, bones + descendants, rig bone group, or brush by position),
// position-keyed cloth paint (freedom, stiffness, body distance), layer, proxy and
// far-LOD fallback settings so re-importing the model with a different vertex order
// reproduces the exact same garment and paint.
//
// Brush painting reuses content::WeightSurface and content::brushWeights from Rig.h.
// Docs/Gameplay/Phase23.md.
// =====================================================================================

#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Content/Rig.h>
#include <Acheron/Core/Json.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Components.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::world { class Scene; }

namespace acheron::content
{
    inline constexpr const char* kGarmentFolder = "Content/Garments/";

    enum class GarmentSelectionMode : i32
    {
        WholeMesh = 0,
        Material,
        Bones,
        BoneGroup,
        Brush
    };

    enum class GarmentFallbackMode : i32
    {
        DynamicBones = 0,
        PlainAnimation
    };

    enum class GarmentPaintChannel : i32
    {
        Freedom = 0,
        Stiffness,
        BodyDistance,
        Select
    };

    struct GarmentPaintPoint
    {
        Vec3 position{};
        f32 freedom{ 0.0f };        // 0 = pinned, 1 = free
        f32 stiffness{ 1.0f };      // 0..1
        f32 bodyDistance{ 0.02f };  // m
    };

    struct GarmentRecipe
    {
        std::string path, name;
        std::string sourceMesh;     // path of source MeshAsset (never mutated)
        std::string skeleton;       // path of SkeletonAsset

        // Selection rules
        GarmentSelectionMode selectionMode{ GarmentSelectionMode::WholeMesh };
        std::vector<std::string> materials;     // material names or paths (Material mode)
        std::vector<std::string> bones;         // root bone names (Bones mode)
        bool includeDescendants{ true };
        std::string boneGroup;                  // RigAsset::groups name (BoneGroup mode)
        f32 boneWeightThreshold{ 0.35f };
        std::vector<Vec3> brushPlaces;          // selected places by rest position (Brush mode)

        // Position-keyed paint overrides (survives re-import with different vertex order)
        std::vector<GarmentPaintPoint> paint;

        // Simulation, layering, proxy & far-LOD settings (single source of truth in World/Components.h)
        i32 layer{ 0 };                         // 0 = inner (shirt), 1 = mid (coat), 2 = outer (cape)
        f32 layerGap{ world::kClothDefaultLayerGap };
        f32 lodDistance{ world::kClothDefaultLodDistance };
        f32 lodTransition{ world::kClothDefaultLodTransition };
        GarmentFallbackMode fallback{ GarmentFallbackMode::DynamicBones };
        bool useProxy{ true };
        u32 proxyMaxParticles{ world::kClothDefaultProxyMaxParticles };

        f32 maxDistance{ world::kClothDefaultMaxDistance };
        f32 stretchStiffness{ world::kClothDefaultStretchStiffness };
        f32 bendStiffness{ world::kClothDefaultBendStiffness };
        // Clothes are thrown about by the legs below them, a flag is not: they start with more damping and weight than a bare ClothComponent.
        f32 damping{ 5.0f };
        f32 airDrag{ 1.8f };
        f32 windStrength{ 0.45f };
        f32 gravity{ 1.5f };
        f32 thickness{ world::kClothDefaultThickness };
        f32 margin{ world::kClothDefaultMargin };
        f32 friction{ 0.15f };
        f32 backstop{ world::kClothDefaultBackstop };
        i32 steps{ world::kClothDefaultSteps };

        u64 revision{ 0 };
    };

    // ---- Serialization (Content/Garments/<name>.achgarment) ----
    [[nodiscard]] JsonValue writeGarment(const GarmentRecipe& recipe);
    [[nodiscard]] std::optional<GarmentRecipe> readGarment(const JsonValue& json, std::string* error = nullptr);
    u64 loadGarmentFile(AssetDatabase& assets, const std::string& path);
    bool saveGarmentFile(AssetDatabase& assets, const std::string& path);

    // ---- Selection & Seamless Mesh Split ----
    // Evaluates selection rules onto vertices and triangles (LOD 0).
    // `entityMaterialName` is used when selectionMode == Material on single-material entities.
    void selectGarmentTriangles(const MeshAsset& mesh, const SkeletonAsset* skeleton, const RigAsset* rig,
                                const GarmentRecipe& recipe, std::string_view entityMaterialName,
                                std::vector<u8>& outVertSelected, std::vector<u8>& outTriSelected);

    struct SplitGarmentResult
    {
        bool split{ false };                // true = partial split (both clothMesh and remainderMesh non-empty)
        MeshData clothMesh;                 // selected garment triangles (exact normals/weights along cut)
        MeshData remainderMesh;             // unselected body triangles (exact normals/weights along cut)
        std::vector<u8> cutBoundary;        // per vertex of clothMesh: 1 = on cut seam (must be pinned!)
        std::vector<u32> sourceVertexOf;    // per vertex of clothMesh -> source mesh vertex index
    };
    [[nodiscard]] SplitGarmentResult splitGarmentMesh(const MeshAsset& mesh, std::span<const u8> triSelected);

    // ---- First Paint from Bone Weights + Position-Keyed Recipe Paint ----
    // Auto-detects likely garment root bones (non-trunk chains, e.g. Coat*, Skirt*, Cape*, etc.).
    [[nodiscard]] std::vector<std::string> detectGarmentBones(const SkeletonAsset& skeleton, const MeshAsset& mesh);

    // Computes initial freedom, stiffness, and bodyDistance from bone weights + cut boundary,
    // then overlays any saved position-keyed overrides from `recipe.paint`.
    void computeGarmentPaint(const MeshData& clothMesh, const SkeletonAsset* skeleton, const RigAsset* rig,
                             const GarmentRecipe& recipe, std::span<const u8> cutBoundary,
                             std::vector<f32>& outFreedom, std::vector<f32>& outStiffness, std::vector<f32>& outBodyDistance);

    // Captures ONLY per-vertex paint places that differ from the baseline initial paint (tolerance 1/128),
    // deduplicated by rest position, so untouched places continue following bone weights across re-imports.
    void captureGarmentPaint(GarmentRecipe& recipe, std::span<const Vertex> vertices,
                             std::span<const f32> freedom, std::span<const f32> stiffness, std::span<const f32> bodyDistance,
                             std::span<const f32> baseFreedom = {}, std::span<const f32> baseStiffness = {}, std::span<const f32> baseBodyDistance = {});

    // ---- Brush Painting (reuses content::WeightSurface & content::brushWeights from Rig.h!) ----
    bool brushGarmentChannel(const WeightSurface& surface, std::span<const Vec3> restPose, const Vec3& at,
                             f32 radius, f32 value, f32 strength, bool smooth, bool mirrored,
                             std::span<f32> channel, f32 minVal = 0.0f, f32 maxVal = 1.0f);

    // ---- Distance paint encoding (0..0.15 m <-> 0..1 packed string) ----
    inline constexpr f32 kMaxPaintedBodyDistance = 0.15f;
    [[nodiscard]] std::string packBodyDistancePaint(std::span<const f32> meters);
    [[nodiscard]] std::vector<f32> unpackBodyDistancePaint(const std::string& paint, usize vertices);

    // ---- Applying / Reverting a Garment Recipe on an Entity ----
    struct AppliedGarment
    {
        ecs::EntityId clothEntity{ ecs::kNullEntity };
        u64 clothMeshId{ 0 };
        u64 remainderMeshId{ 0 };
        bool split{ false };
        std::string error;
    };
    // Turns all or part of `entity` into GPU cloth according to `recipe` without mutating the source MeshAsset.
    // Configures DynamicBonesComponent fallback automatically if the garment has bone chains and fallback == DynamicBones.
    // `reuseClothEntity` lets syncSceneGarments preserve a renamed or pre-existing split cloth child entity.
    [[nodiscard]] AppliedGarment applyGarmentToEntity(world::Scene& scene, AssetDatabase& assets,
                                                      ecs::EntityId entity, const GarmentRecipe& recipe,
                                                      ecs::EntityId reuseClothEntity = ecs::kNullEntity);
    // Removes cloth & derived split mesh from `entity`, restoring the original skinned mesh cleanly.
    void revertGarmentOnEntity(world::Scene& scene, ecs::EntityId entity);
    // Restores derived split-body display (`shown`) or reapplies recipes after scene/pak load.
    // `within`: only that entity and what hangs on it, e.g. something that was just spawned.
    void syncSceneGarments(world::Scene& scene, AssetDatabase& assets, ecs::EntityId within = ecs::kNullEntity);

    // Converts a Hero Coat entity (from anim::attachHeroCoat) into GPU cloth with a recipe + DynamicBones fallback.
    enum class GarmentFabric : u8 { Silk, Cotton, Coat, Leather };
    void applyFabric(GarmentRecipe& recipe, GarmentFabric fabric);                            // only how it moves, not what is cloth
    void applyGarmentPhysics(world::ClothComponent& cloth, const GarmentRecipe& recipe);      // the simulation settings of the recipe
    [[nodiscard]] AppliedGarment convertHeroCoatToCloth(world::Scene& scene, AssetDatabase& assets, ecs::EntityId coatEntity,
                                                        i32 layer = 0, f32 lodDistance = 25.0f);

    // Builds a synthetic combined Body+Skirt skinned mesh (single mesh with trunk + skirt bones) for testing seam-free splitting.
    [[nodiscard]] MeshData makeCombinedTunicTestMesh(const SkeletonAsset& skeleton, u32 cols = 24, u32 rows = 20);

    // ---- CPU Self-Tests & Ablations (selection, seamless cut, re-import vertex shuffle, damaged files, brush reuse) ----
    [[nodiscard]] std::string checkGarment(AssetDatabase& assets, std::string& report);
}

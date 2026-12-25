#pragma once
// =====================================================================================
// T22.5 — glTF Animation Import & Humanoid Retargeting:
//   * Canonical humanoid skeleton roles (hips, spine 1..4, neck, head, clavicles, arms,
//     legs, toes, fingers — left & right)
//   * Versioned .achbonemap JSON asset (Content/Rigs/*.achbonemap)
//   * Automatic bone map suggestion from names (Mixamo, numbered, Blender/Rigify, VRM,
//     Acheron, plain English, prefixes) AND skeleton geometry/symmetry (unnamed bones),
//     reporting per-bone confidence and missing parts
//   * Common-space rest-relative retargeting (T-pose & A-pose sources, variable spine
//     counts, leg-length hip & root-motion scaling, two-bone foot IK with height+speed
//     contact detection & ground clamping, optional hand-to-hand distance preservation)
//   * Foot-sliding & ground-penetration metrics (before & after correction)
//   * Synthetic glTF test & demo builders + comprehensive self-test
// Docs/Gameplay/Phase22.md (section T22.5).
// =====================================================================================

#include <Acheron/Anim/AnimRuntime.h>
#include <Acheron/Anim/AnimSystem.h>
#include <Acheron/Content/AssetDatabase.h>
#include <Acheron/Math/Math.h>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::anim
{
    enum class HumanoidBone : u8
    {
        // Core torso & head
        Hips = 0,
        Spine1,
        Spine2,
        Spine3,
        Spine4,
        Neck,
        Head,
        // Left arm
        LeftClavicle,
        LeftUpperArm,
        LeftForearm,
        LeftHand,
        // Right arm
        RightClavicle,
        RightUpperArm,
        RightForearm,
        RightHand,
        // Left leg
        LeftThigh,
        LeftShin,
        LeftFoot,
        LeftToe,
        // Right leg
        RightThigh,
        RightShin,
        RightFoot,
        RightToe,
        // Left fingers (5 x 3)
        LeftThumb1,  LeftThumb2,  LeftThumb3,
        LeftIndex1,  LeftIndex2,  LeftIndex3,
        LeftMiddle1, LeftMiddle2, LeftMiddle3,
        LeftRing1,   LeftRing2,   LeftRing3,
        LeftLittle1, LeftLittle2, LeftLittle3,
        // Right fingers (5 x 3)
        RightThumb1,  RightThumb2,  RightThumb3,
        RightIndex1,  RightIndex2,  RightIndex3,
        RightMiddle1, RightMiddle2, RightMiddle3,
        RightRing1,   RightRing2,   RightRing3,
        RightLittle1, RightLittle2, RightLittle3,
        Count
    };

    inline constexpr usize kHumanoidBoneCount = static_cast<usize>(HumanoidBone::Count);
    inline constexpr u32 kBoneMapVersion = 1u;

    [[nodiscard]] const char* humanoidBoneName(HumanoidBone b) noexcept;
    [[nodiscard]] bool parseHumanoidBoneName(std::string_view s, HumanoidBone& out) noexcept;
    [[nodiscard]] bool isCoreHumanoidBone(HumanoidBone b) noexcept;
    [[nodiscard]] bool isFingerBone(HumanoidBone b) noexcept;

    enum class BoneMapMethod : u8
    {
        None = 0,
        Name,
        Shape,
        NameAndShape,
        Manual
    };
    [[nodiscard]] const char* boneMapMethodName(BoneMapMethod m) noexcept;

    struct BoneMapEntry
    {
        std::string boneName;
        i32 boneIndex{ -1 };
        f32 confidence{ 0.0f };
        BoneMapMethod method{ BoneMapMethod::None };

        [[nodiscard]] bool valid() const noexcept { return boneIndex >= 0 && !boneName.empty(); }
    };

    struct BoneMap
    {
        u32 version{ kBoneMapVersion };
        std::string skeletonPath;
        std::string skeletonName;
        Vec3 facing{ 0.0f, 0.0f, 1.0f };  // character forward direction in skeleton model space
        Vec3 up{ 0.0f, 1.0f, 0.0f };      // character up direction in skeleton model space
        std::array<BoneMapEntry, kHumanoidBoneCount> entries{};
        std::vector<HumanoidBone> missingCore;

        [[nodiscard]] BoneMapEntry& at(HumanoidBone b) noexcept { return entries[static_cast<usize>(b)]; }
        [[nodiscard]] const BoneMapEntry& at(HumanoidBone b) const noexcept { return entries[static_cast<usize>(b)]; }
        [[nodiscard]] i32 boneIndex(HumanoidBone b) const noexcept { return entries[static_cast<usize>(b)].boneIndex; }
        [[nodiscard]] u32 mappedCount() const noexcept;
        [[nodiscard]] f32 averageConfidence() const noexcept;

        void setManual(HumanoidBone b, const content::SkeletonAsset& skel, i32 boneIdx);
        void clearBone(HumanoidBone b) noexcept;
        void resolveIndices(const content::SkeletonAsset& skel);
        void refreshMissing();

        [[nodiscard]] std::string toJson() const;
        [[nodiscard]] static bool fromJson(std::string_view text, BoneMap& out, std::string* error = nullptr);
        [[nodiscard]] bool saveFile(const std::string& diskPath) const;
        [[nodiscard]] static bool loadFile(const std::string& diskPath, BoneMap& out, std::string* error = nullptr);
    };

    // Automatically suggests a BoneMap from bone names + skeleton hierarchy/geometry.
    [[nodiscard]] BoneMap suggestBoneMap(const content::SkeletonAsset& skel);

    // ---- Retargeting options, metrics & report --------------------------------------
    struct RetargetOptions
    {
        bool footIk{ true };
        bool lockPlantedFeet{ true };
        bool clampFeetToGround{ true };
        bool preserveHandDistance{ false };
        bool compressOutput{ true };
        f32 compressionToleranceMeters{ 0.002f };
        f32 footContactHeightRatio{ 0.025f };  // fraction of leg length above floor ankle height
        f32 footContactSpeedRatio{ 0.15f };    // fraction of leg length / sec for planted foot detection
        f32 targetFrameRate{ 0.0f };           // 0 = inherit source clip frame rate
        std::string outputClipName;            // empty = "<srcClip> (retargeted)"
    };

    struct FootSlideMetrics
    {
        f32 meanSlideMetersPerStep{ 0.0f };
        f32 maxSlideMetersPerStep{ 0.0f };
        f32 maxPenetrationMeters{ 0.0f };
        u32 plantedStepCount{ 0 };
    };

    struct RetargetReport
    {
        bool ok{ false };
        std::string error;
        f32 sourceLegLength{ 0.0f };
        f32 targetLegLength{ 0.0f };
        f32 scaleRatio{ 1.0f };
        u32 mappedBonePairs{ 0 };
        f32 sourceAverageConfidence{ 0.0f };
        f32 targetAverageConfidence{ 0.0f };
        std::vector<HumanoidBone> sourceMissing;
        std::vector<HumanoidBone> targetMissing;
        FootSlideMetrics beforeCorrection{};
        FootSlideMetrics afterCorrection{};
        f32 groundSpeed{ 0.0f };          // m/s the ground has to move for a clip that walks in place; 0 = the clip moves itself or stands
        ClipCompressionReport compression{};
        f32 handDistanceErrorBefore{ 0.0f };
        f32 handDistanceErrorAfter{ 0.0f };
    };

    // Measures foot sliding (m/step) and ground penetration (m) for a clip on a skeleton. A clip that walks in place is measured on
    // ground that moves with it.
    [[nodiscard]] FootSlideMetrics measureFootSliding(const content::SkeletonAsset& skel,
                                                      const BoneMap& map,
                                                      const content::AnimClipAsset& clip,
                                                      f32 heightRatio = 0.025f,
                                                      f32 speedRatio = 0.15f);

    // Retargets `srcClip` from `srcSkel`/`srcMap` onto `dstSkel`/`dstMap`.
    // Output is an ordinary AnimClipAsset (optionally compressed) for `dstSkel`.
    bool retargetClip(const content::SkeletonAsset& srcSkel,
                      const BoneMap& srcMap,
                      const content::AnimClipAsset& srcClip,
                      const content::SkeletonAsset& dstSkel,
                      const BoneMap& dstMap,
                      const RetargetOptions& options,
                      content::AnimClipAsset& outClip,
                      RetargetReport* outReport = nullptr);

    // Creates a unique non-overwriting .achanim path inside `dir`.
    [[nodiscard]] std::string makeUniqueClipFilePath(const std::string& dir, const std::string& baseName);

    // Finds the best-matching skeleton in `assets` for a clip (by bone names / indices).
    [[nodiscard]] u64 findBestSkeletonForClip(const content::AssetDatabase& assets, const content::AnimClipAsset& clip);

    // Writes a synthetic glTF 2.0 humanoid walk clip (Mixamo naming, T-pose, 1.5x height, Z-up,
    // cm scale parent, 2 spine bones, planted feet) for demos and CLI tests.
    [[nodiscard]] bool writeDemoRetargetSourceGltf(const std::string& gltfPath);

    // Full T22.5 self-test suite. Empty string = PASSED.
    [[nodiscard]] std::string checkImportAndRetarget(content::AssetDatabase& assets);
}

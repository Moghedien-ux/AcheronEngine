#pragma once

// T23.3: what people add to a skeleton in the editor: places for things to hang on (sockets), bodies for hits and cloth, named groups of
// bones, and corrected skin weights. One text file per skeleton, Content/Rigs/<name>.achrig. The skeleton and its meshes stay as they are;
// everything here refers to bones by name and to vertices by place, so it survives another export of the model.

#include <Acheron/Content/Phase3Assets.h>
#include <Acheron/Core/Json.h>
#include <Acheron/Math/Math.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace acheron::world { struct BodyCapsule; }

namespace acheron::content
{
    struct Vertex;
    struct MeshData;
    struct MeshAsset;
    class AssetDatabase;

    inline constexpr const char* kRigFolder = "Content/Rigs/";

    struct RigSocket
    {
        std::string name, bone;
        Vec3 position{}, rotation{};  // in the space of the bone, m and degrees
    };

    struct RigBody  // a capsule in the space of its bone; it replaces the automatic one
    {
        std::string bone;
        Vec3 from{}, to{};
        f32 radius{ 0.0f };           // 0 = this bone has none
    };

    struct RigGroup
    {
        std::string name;
        std::vector<std::string> bones;
    };

    struct RigChain  // T22.3: a handle that bends the bones above it together (a tail, an ear)
    {
        std::string bone;
        u32 length{ 2 };
    };

    struct RigJoint  // T23.4: how far a bone turns against the one above it when the body falls, instead of what its clips say
    {
        std::string bone;
        Vec3 range{ -1, -1, -1 };     // degrees to both sides: the way it turns most, the second, the least; below 0 = automatic
    };

    struct RigWeights
    {
        struct Point
        {
            Vec3 position{};
            u16 bone[4]{};            // into `bones`
            u16 weight[4]{};          // 65535 = 1
        };
        std::string mesh;             // path
        std::vector<std::string> bones;
        std::vector<Point> points;    // the places whose weights are not those of the model
    };

    struct RigAsset
    {
        std::string path, name, skeleton;  // the skeleton's path
        std::vector<RigSocket> sockets;
        std::vector<RigBody> bodies;
        std::vector<RigGroup> groups;
        std::vector<RigChain> chains;
        std::vector<RigJoint> joints;
        std::vector<RigWeights> weights;
        u64 revision{ 0 };                 // another one after every change, over all rigs

        [[nodiscard]] const RigSocket* socket(std::string_view n) const noexcept;
        [[nodiscard]] const RigBody* body(std::string_view bone) const noexcept;
        [[nodiscard]] const RigGroup* group(std::string_view n) const noexcept;
    };

    [[nodiscard]] JsonValue writeRig(const RigAsset& rig, bool withWeights = true);
    [[nodiscard]] std::optional<RigAsset> readRig(const JsonValue& json, std::string* error = nullptr);
    u64 loadRigFile(AssetDatabase& assets, const std::string& path);  // path from the content root; the skeleton's id, 0 = no rig
    bool saveRigFile(AssetDatabase& assets, u64 skeleton);

    // Where something hangs: a socket, or the bone itself.
    struct RigPlace { i32 bone{ -1 }; Mat4 offset{ Mat4::identity() }; };
    [[nodiscard]] RigPlace findPlace(const SkeletonAsset& skeleton, const RigAsset* rig, std::string_view name);

    // The bodies of a mesh at rest, biggest first: from its skin weights, and by hand where the rig has some. Kept until something changes.
    [[nodiscard]] const std::vector<world::BodyCapsule>& bodiesOf(const AssetDatabase& assets, const MeshAsset& mesh, u64 skeleton, f32 inside);

    // ---- skin weights -----------------------------------------------------------------------------------------------
    // The vertices of a mesh by place: those at one place always move together, or the skin would tear along its seams.
    struct WeightSurface
    {
        std::vector<u32> placeOf;                 // by vertex
        std::vector<Vec3> place;
        std::vector<u32> vertex;                  // one vertex of each place
        std::vector<u32> firstNeighbour, neighbour;
        std::vector<u32> mirror;                  // the place on the other side (x -> -x), ~0u = none
    };
    [[nodiscard]] WeightSurface weightSurface(std::span<const Vertex> vertices, std::span<const u32> indices);
    // The bone on the other side by name (L and R, Left and Right) or, failing that, by place; bones in the middle are their own.
    [[nodiscard]] std::string otherSide(const std::string& name);  // with left and right exchanged; empty when it says neither
    [[nodiscard]] std::vector<i32> mirrorBones(const SkeletonAsset& skeleton);

    struct WeightBrush
    {
        i32 bone{ -1 };
        f32 radius{ 0.05f };                      // m
        f32 value{ 1.0f };                        // the weight it paints towards
        f32 strength{ 0.5f };
        bool smooth{ false };                     // towards the neighbours instead
        bool mirrored{ false };
        std::span<const SkinWeight> towards;      // by vertex: these instead of one bone's weight (copied ones, the model's own)
    };
    // `pose`: by vertex, in the space of `at`. The rest pose is best: in any other the skin moves away from under the brush as it is painted.
    // True if something changed.
    bool brushWeights(const WeightSurface& surface, const SkeletonAsset& skeleton, std::span<const i32> mirror, std::span<const Vec3> pose,
                      const Vec3& at, const WeightBrush& brush, std::span<SkinWeight> weights);
    // Weights of the nearest place on another skin, for clothes that should move like the body below them. Returns the places changed.
    // The outer part of `reach` keeps some of its own weights, so there is no tear where the copy ends.
    u32 copyWeights(std::span<const Vertex> fromVertices, std::span<const u32> fromIndices, std::span<const SkinWeight> from,
                    std::span<const Vertex> vertices, std::span<SkinWeight> weights, f32 reach);

    [[nodiscard]] RigWeights weightDifference(const std::string& mesh, const SkeletonAsset& skeleton, std::span<const Vertex> vertices,
                                              std::span<const SkinWeight> made, std::span<const SkinWeight> now);
    // Returns how many points found their place.
    u32 applyWeights(const RigWeights& points, const SkeletonAsset& skeleton, std::span<const Vertex> vertices, std::span<SkinWeight> weights);

    // ---- equipment that hides the body below it -----------------------------------------------------------------------
    struct Garment
    {
        std::span<const Vertex> vertices;
        std::span<const u32> indices;
        f32 depth{ 0.0f };                        // m below it that nobody sees; 0 = it covers nothing
        std::vector<bool> bones;                  // by joint: what they move is hidden anyway
    };
    // The mesh without the triangles that are hidden, with levels of detail when the body had some. Nothing when all of it stays.
    [[nodiscard]] std::optional<MeshData> withoutCovered(const MeshAsset& body, std::span<const Garment> garments);

    [[nodiscard]] std::string checkRig(AssetDatabase& assets, std::string& report);  // self-test; empty = fine
}

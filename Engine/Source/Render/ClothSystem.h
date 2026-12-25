#pragma once
// Internal to the world renderer: T13.5 / T23.2 cloth (Shaders/World/Cloth.hlsl). Skinning writes the pose of a cloth mesh into its
// dynamic vertices; this pass moves them on from there. Links, tethers, colours and coarse proxy bindings are made once per mesh and
// paint (Engine/Source/World/Cloth.cpp), the state of the particles and smooth LOD transitions are kept per entity.
#include "WorldViewConstants.h"
#include <Acheron/Gfx/GfxDevice.h>
#include <Acheron/Gfx/RenderGraph.h>
#include <Acheron/Render/WorldRenderer.h>
#include <Acheron/World/Cloth.h>
#include <Acheron/World/Components.h>
#include <Acheron/World/Fur.h>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace acheron::render::detail
{
    class ClothSystem : NonCopyable
    {
    public:
        static constexpr u32 kMaxCloths = 32;

        ClothSystem(gfx::GfxDevice& device, content::AssetDatabase& assets);
        ~ClothSystem();
        [[nodiscard]] bool ready() const;

        struct Source            // one instance of the view with a cloth component
        {
            const world::ClothComponent* cloth{ nullptr };
            const content::MeshAsset* mesh{ nullptr };
            Mat4 world{};
            u64 entity{ 0 };
            u64 character{ 0 };       // T23.2: character root entity id (for layer isolation)
            u32 firstVertex{ 0 };     // of the posed copy
            f32 clothBlend{ 1.0f };   // T23.2: 0..1 smooth LOD blend with skinned pose
        };
        struct Body              // a skinned mesh that cloth must stay out of
        {
            const world::SkinnedMeshComponent* skin{ nullptr };
            const content::MeshAsset* mesh{ nullptr };
            Mat4 world{};
            u64 entity{ 0 };
        };

        // T23.2: shared inner-layer range planner (used by addPass and tested directly for multi-character x multi-layer).
        struct InnerLayerInput
        {
            u64 character{ 0 };
            i32 layer{ 0 };
            u32 particles{ 0 };
        };
        struct InnerLayerRange
        {
            u32 innerStart{ 0 };
            u32 innerCount{ 0 };
            u32 gatherOffset{ 0 };
            bool gatherAfter{ false };
        };
        static u32 planInnerLayerRanges(std::span<const InnerLayerInput> inputs,
                                        std::vector<InnerLayerRange>& outRanges,
                                        std::unordered_map<u64, i32>& scratchMaxLayer,
                                        std::unordered_map<u64, u32>& scratchTotal,
                                        std::unordered_map<u64, u32>& scratchStart,
                                        std::unordered_map<u64, u32>& scratchCursor);

        // T23.2: evaluates camera-distance + budget LOD for every ClothComponent in the scene, updating smooth
        // cross-fade weights and DynamicBonesComponent::suppressedByCloth (without jumping).
        void evaluateLods(world::Scene& scene, const DVec3& cameraPos, f32 dt, u32 maxActiveCloths, bool clothOn);
        [[nodiscard]] f32 blendFor(u64 entityKey) const noexcept;

        // How far cloth of this mesh gets from its pose, in units of the mesh. 0 = it is not simulated.
        [[nodiscard]] f32 reach(const world::ClothComponent& cloth, const content::MeshAsset& mesh);
        void add(const Source& s) { m_sources.push_back(s); }
        void add(const Body& b) { m_bodies.push_back(b); }
        // Once a frame, after everything was added. Forgets the sources.
        void addPass(gfx::RenderGraph& graph, const WorldViewCB& cb, gfx::RGBuffer vertices, f32 time, f32 dt, const DVec3& renderOrigin, bool cut, const Vec2& windDir, f32 windSpeed);

        [[nodiscard]] const ClothStats& stats() const noexcept { return m_stats; }

        // T23.2: GPU readback self-test (ONLY called in --selftest, never during normal frames).
        // Tests 600 frames of hero gait/turn/crouch/fall, 30/60/144 fps, layered cloth, multi-char ranges,
        // Step1k vs Step2k parity, 5k & 50k proxy, LOD transition & back, pierce cache invalidation, and ablations.
        [[nodiscard]] std::string runGpuSelfTest(std::string& report);

    private:
        struct GpuClothCapsule { Vec3 a; f32 radius; Vec3 b; f32 pad0; Vec3 beforeA; f32 pad1; Vec3 beforeB; f32 pad2; };
        struct GpuClothJob
        {
            Mat4 world, inverse;
            Vec3 shift;   f32 dt;
            Vec3 wind;    f32 time;
            Vec3 gravity; f32 scale;
            u32 particles, vertices, colors, steps;
            u32 particleSrv, linkSrv, fanSrv, mapSrv;
            u32 stateUav, firstVertex, capsuleSrv, capsuleCount;
            f32 stretch, bend, damping, drag;
            f32 halfThickness, margin, maxDistance, backstop;
            f32 friction; u32 fresh; f32 clothBlend; f32 layerGap;
            u32 proxyBindSrv, innerUav, innerCount, flags;
            u32 innerStart; f32 catches; u32 pad1, pad2;
            u32 colorStart[36];
        };
        static_assert(sizeof(GpuClothJob) == 128 + 48 + 48 + 48 + 32 + 144);

        struct Cage              // by mesh and paint
        {
            gfx::BufferHandle particles, links, fan, map, proxyBinds;
            u32 particleCount{ 0 }, vertexCount{ 0 }, used{ 0 };
            std::vector<u32> colorStart;
            f32 reach{ 0.0f };
            bool twoSided{ false };
            bool isProxy{ false };
            // T23.2: per-cage piercing-capsule mask cache keyed by (bodyMesh.id, bodyMesh.revision, rig.revision, capCount).
            std::unordered_map<u64, u64> pierceCache;
        };
        struct CageBindings
        {
            u32 particleCount{ 0 }, vertexCount{ 0 };
            u32 particleSrv{ kInvalidIndex }, linkSrv{ kInvalidIndex }, fanSrv{ kInvalidIndex }, mapSrv{ kInvalidIndex }, proxyBindSrv{ kInvalidIndex };
            bool twoSided{ false };
            std::span<const u32> colorStart;
        };
        struct State             // by entity
        {
            gfx::BufferHandle particles;
            u64 cage{ 0 }, frame{ 0 };
            DVec3 origin{};
            std::vector<world::BodyCapsule> before;    // in the world, relative to `origin`
        };
        struct LodState          // T23.2: persistent smooth LOD crossfade state per entity
        {
            f32 blend{ 1.0f };
            f32 warmup{ 0.0f };
            bool wantCloth{ true };
            bool initialized{ false };
            u64 lastFrame{ 0 };
        };
        struct Item
        {
            gfx::BufferHandle state;
            u32 particles{ 0 }, vertices{ 0 };
            i32 layer{ 0 };
            u64 character{ 0 };
            u32 gatherOffset{ 0 };
            bool gatherAfter{ false };
        };
        struct LayerBatch { u32 first{ 0 }, count{ 0 }; };
        struct LodCandidate
        {
            ecs::EntityId entity;
            u64 key{ 0 };
            f32 dist{ 0.0f };
            const world::ClothComponent* cloth{ nullptr };
            world::DynamicBonesComponent* db{ nullptr };
        };

        static void stepLodState(LodState& ls, bool wantCloth, bool hasDyn, f32 stepDt, f32 trans, bool* outSuppressed) noexcept;
        static f32 smoothBlend(f32 b) noexcept;
        static void fillClothJob(GpuClothJob& j, const world::ClothComponent& cloth, const CageBindings& cage,
                                 const Mat4& world, const Vec3& shift, f32 dt, const Vec3& wind, f32 time,
                                 u32 firstVertex, u32 stateUav, u32 capsuleSrv, u32 capsuleCount,
                                 bool fresh, f32 clothBlend, u32 innerUav, u32 innerStart, u32 innerCount, u32 flags);
        void gatherBodyCapsules(const content::MeshAsset& clothMesh, const Mat4& clothWorld, u64 clothEntity,
                                f32 clothReach, std::unordered_map<u64, u64>& pierceCache,
                                std::span<const Body> bodies, std::vector<world::BodyCapsule>& outNow) const;

        u64 computeCageKey(const world::ClothComponent& cloth, const content::MeshAsset& mesh);
        Cage& cage(const world::ClothComponent& cloth, const content::MeshAsset& mesh, u64& key);
        void destroy(Cage& c);

        gfx::GfxDevice& m_device;
        content::AssetDatabase& m_assets;
        gfx::PipelineHandle m_step, m_step1k, m_gatherLayer, m_write;
        gfx::BufferHandle m_innerPoints;
        u32 m_innerPointsCap{ 0 };
        std::unordered_map<u64, Cage> m_cages;
        std::unordered_map<u64, State> m_states;
        std::unordered_map<u64, LodState> m_lods;
        std::vector<Source> m_sources;
        std::vector<Body> m_bodies;
        // Reusable per-frame scratch containers (zero per-frame heap allocations in evaluateLods / addPass).
        std::vector<LodCandidate> m_lodCandidates;
        std::vector<u64> m_resolvedKeys;
        std::vector<Cage*> m_resolvedCages;
        std::vector<u32> m_activeIndices;
        std::vector<InnerLayerInput> m_layerInputs;
        std::vector<InnerLayerRange> m_layerRanges;
        std::unordered_map<u64, i32> m_scratchMaxLayer;
        std::unordered_map<u64, u32> m_scratchTotal;
        std::unordered_map<u64, u32> m_scratchStart;
        std::unordered_map<u64, u32> m_scratchCursor;
        std::vector<world::BodyCapsule> m_nowCaps;
        std::vector<GpuClothCapsule> m_gpuCaps;
        std::vector<GpuClothJob> m_jobs;
        std::vector<Item> m_items;
        std::vector<LayerBatch> m_batches;
        std::vector<gfx::RGBuffer> m_imported;
        ClothStats m_stats{};
        u64 m_frame{ 0 };
        u64 m_lodFrame{ 0 };
        u64 m_paintHashes{ 0 };
    };
}
